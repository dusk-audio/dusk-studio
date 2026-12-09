#include "../GuiScenarioSupport.h"
#include "../../../dsp/AuxLaneStrip.h"
#include "../../../engine/audiofile/FileWriter.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <type_traits>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
constexpr int kQuietMs   = 1000;
constexpr int kSettleMs  = 15000;
constexpr int kTailMs    = 25000;
constexpr int kIdleMs    = 3000;
constexpr int kPollGapMs = 200;
// A dozen meter ticks.
constexpr int kHiddenMs  = 400;

using Clock = std::chrono::steady_clock;

struct Quiet
{
    std::uint64_t seen = 0;
    Clock::time_point start {}, since {}, lastPoll {};
    bool judged = false;
};

// True once the counter has held still for kQuietMs of polls no more than
// kPollGapMs apart. The meters tick on the message thread this polls from, so
// time the thread spent stalled ran no meter ticks and proves nothing. When no
// two polls inside boundMs come that close, the case fails as too slow to
// judge rather than as a console that never came to rest.
std::function<bool()> quietFor (GuiHost& host, ScenarioContext& ctx, int boundMs, std::string what)
{
    auto quiet = std::make_shared<Quiet>();
    return [&host, &ctx, quiet, boundMs, what]
    {
        const auto count = host.meterRepaintRequests();
        const auto at = Clock::now();
        if (quiet->start == Clock::time_point {}) quiet->start = at;
        const bool stalled = quiet->lastPoll == Clock::time_point {}
                          || at - quiet->lastPoll > std::chrono::milliseconds (kPollGapMs);
        quiet->judged = quiet->judged || ! stalled;
        quiet->lastPoll = at;
        if (! quiet->judged && at - quiet->start >= std::chrono::milliseconds (boundMs - 1000))
        {
            ctx.expect (false, "the message thread never polled twice within "
                                   + std::to_string (kPollGapMs) + " ms, too slow to judge " + what);
            return true;
        }
        if (count != quiet->seen || stalled || quiet->since == Clock::time_point {})
        {
            quiet->seen = count;
            quiet->since = at;
            return false;
        }
        return at - quiet->since >= std::chrono::milliseconds (kQuietMs);
    };
}

// The meter as the display server holds it, which a repaint that was never
// asked for leaves stale; a component snapshot would paint it afresh.
void expectMeterAtRest (GuiHost& host, ScenarioContext& ctx, GuiHost::StripKind kind,
                        int index, const std::string& name)
{
    using Status = GuiHost::MeterRest::Status;
    const auto ppm = ctx.tempDir() / (name + ".ppm");
    const auto rest = host.meterRestPixels (kind, index, ppm);
    switch (rest.status)
    {
        case Status::noCapture:
            ctx.note (name + ": this platform cannot read the window back");
            return;
        case Status::notShown:
            ctx.expect (false, name + ": the meter is not showing, or only "
                                   + std::to_string (rest.height) + " px tall, so nothing was read");
            return;
        case Status::captureFailed:
            ctx.expect (false, name + ": the display server would not give the window back");
            return;
        case Status::read:
            break;
    }
    const auto summary = std::to_string (rest.lit) + " lit pixels on a "
                       + std::to_string (rest.height) + " px meter";
    ctx.note (name + ": " + summary);
    ctx.expect (rest.lit == 0, name + ": " + summary + " at rest");

    const auto* destination = std::getenv ("DUSKSTUDIO_SCENARIO_CAPTURE_DIR");
    if (destination == nullptr || *destination == '\0') return;
    const auto directory = std::filesystem::u8path (destination);
    std::error_code error;
    std::filesystem::create_directories (directory, error);
    std::filesystem::copy_file (ppm, directory / (name + ".ppm"),
                                std::filesystem::copy_options::overwrite_existing, error);
    std::ofstream (directory / (name + ".txt")) << summary << "\n";
}

bool writeTone (ScenarioContext& ctx, double rate, std::int64_t frames, const std::filesystem::path& path)
{
    std::vector<float> samples ((size_t) frames);
    for (std::int64_t i = 0; i < frames; ++i)
        samples[(size_t) i] = 0.5f * static_cast<float> (std::sin (6.283185307179586 * 440.0 * static_cast<double> (i) / rate));
    dusk::audio::WriteSpec spec;
    spec.sampleRate = rate;
    spec.numChannels = 1;
    spec.bitsPerSample = 32;
    auto writer = dusk::audio::FileWriter::create (path, spec);
    const float* channels[] = { samples.data() };
    return ctx.expect (writer != nullptr && writer->write (channels, 1, frames) && writer->flush(),
                       "could not write the playback tone");
}

// The longest settle is a channel strip's peak hold falling from the top of
// the fader scale to its floor, about three seconds. The window is held at its
// smallest height with the timeline open, where a channel meter is short
// enough that a gate missing a draw threshold leaves its foot lit.
std::optional<ScenarioResult> runIdleMetersStayStill (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (0);
    const auto originalPosition = engine.getTransport().getPlayhead();
    const auto originalRegions = track.regions;
    keepStage (host, ctx);
    ctx.cleanup ([&engine, &track, originalPosition, originalRegions]
    {
        engine.stop();
        track.regions = originalRegions;
        engine.getPlaybackEngine().preparePlayback();
        engine.getTransport().setPlayhead (originalPosition);
    });
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& each = session.track (t);
        ctx.keep (each.recordArmed);
        ctx.keep (each.inputMonitor);
        each.recordArmed.store (false);
        each.inputMonitor.store (false);
    }
    ctx.keep (track.mode);
    ctx.keep (track.strip.faderDb);
    ctx.keep (track.strip.mute);
    ctx.keep (track.automationMode);
    ctx.keep (track.strip.auxSendDb[(size_t) kAuxLane]);
    ctx.keep (session.master().mute);
    track.automationMode.store ((int) AutomationMode::Off);
    session.master().mute.store (true);
    engine.stop();
    host.switchToStage (GuiHost::Stage::Recording);
    const auto size = host.mainWindowSize();
    if (size.size() >= 4)
    {
        ctx.cleanup ([&host, size] { host.resizeMainWindow (size[0], size[1]); });
        if (! host.resizeMainWindow (size[0], size[3]))
            ctx.note ("the window would not take its smallest height");
    }
    const bool timelineShown = host.setTimelineShown (true);
    ctx.cleanup ([&host, timelineShown] { host.setTimelineShown (timelineShown); });

    const auto rate = engine.getCurrentSampleRate();
    const auto frames = static_cast<std::int64_t> (rate * 5.0);
    const auto tone = ctx.tempDir() / "idle-meters-tone.wav";
    if (! writeTone (ctx, rate, frames, tone))
        return ctx.verdict();
    auto playTone = [&engine, &track, tone, frames]
    {
        AudioRegion region;
        using File = std::decay_t<decltype (region.file)>;
        region.file = File (tone.u8string().c_str());
        region.lengthInSamples = frames;
        region.numChannels = 1;
        track.regions = { region };
        track.mode.store ((int) Track::Mode::Mono);
        track.strip.faderDb.store (0.0f);
        track.strip.mute.store (false);
        engine.getTransport().setPlayhead (0);
        engine.play();
    };

    auto idleStart = std::make_shared<std::uint64_t> (0);
    auto auxLeg = std::make_shared<bool> (false);
    auto auxLoaded = std::make_shared<bool> (false);
    auto auxDrawn = std::make_shared<std::array<int, 2>> (std::array<int, 2> { -1, -1 });
    auto steps = std::make_shared<std::vector<Step>>();
    // The console's meters rest while it is hidden, and what follows must hold
    // for meters that started again.
    steps->push_back ({ 0, [&host] { host.switchToStage (GuiHost::Stage::Aux); } });
    steps->push_back ({ kHiddenMs, [&host, &ctx]
    {
        const int running = host.meterTimersRunning();
        ctx.expect (running == 0, std::to_string (running) + " meter timers still run with the console hidden");
        host.switchToStage (GuiHost::Stage::Recording);
    } });
    steps->push_back ({ 0, [&host, idleStart] { *idleStart = host.meterRepaintRequests(); },
        quietFor (host, ctx, kSettleMs, "whether the stopped console came to rest"),
        "the stopped console never stopped asking for repaints", {}, kSettleMs });
    steps->push_back ({ kIdleMs, [&host, &ctx, idleStart, playTone]
    {
        const auto asked = host.meterRepaintRequests() - *idleStart;
        ctx.expect (asked == 0, "the stopped console asked for " + std::to_string (asked)
                                    + " repaints in " + std::to_string (kIdleMs) + " ms");
        *idleStart = host.meterRepaintRequests();
        playTone();
    } });
    steps->push_back ({ 0, [] {},
        [&host, idleStart] { return host.meterRepaintRequests() > *idleStart; },
        "the meters asked for no repaint while a tone played", {}, kSettleMs });
    steps->push_back ({ 1000, [&engine, &host, &ctx]
    {
        using Status = GuiHost::MeterRest::Status;
        const auto moving = host.meterRestPixels (GuiHost::StripKind::Channel, 0, ctx.tempDir() / "playing-channel.ppm");
        if (moving.status != Status::noCapture)
            ctx.expect (moving.status == Status::read && moving.lit > 0,
                        "the displayed channel meter showed no level while a tone played");
        engine.stop();
    } });
    steps->push_back ({ 0, [&host, &ctx]
    {
        expectMeterAtRest (host, ctx, GuiHost::StripKind::Channel, 0, "rest-channel");
        host.switchToStage (GuiHost::Stage::Aux);
    }, quietFor (host, ctx, kSettleMs, "whether the channel meters came to rest after Stop"),
       "the channel meters never came to rest after Stop", {}, kSettleMs });
    steps->push_back ({ 300, [&host, &ctx, &session, &track, playTone, auxDrawn]
    {
        const int originalLane = host.activeAuxLane();
        if (originalLane >= 0 && originalLane != kAuxLane)
        {
            ctx.cleanup ([&host, originalLane] { host.clickAuxSelector (originalLane); });
            host.clickAuxSelector (kAuxLane);
        }
        auto* lane = host.auxLane (kAuxLane);
        if (! ctx.expect (lane != nullptr && host.activeAuxLane() == kAuxLane,
                          "the aux stage does not show the first lane"))
            return;
        auto& laneParams = session.auxLane (kAuxLane).params;
        ctx.keep (laneParams.mute);
        ctx.keep (laneParams.returnLevelDb);
        laneParams.mute.store (false);
        laneParams.returnLevelDb.store (0.0f);
        track.strip.auxSendDb[(size_t) kAuxLane].store (0.0f);
        *auxDrawn = { 0, 0 };
        playTone();
    } });
    // What the lane's frames drew while the tone ran through it, read back from the
    // views rather than from the levels they sample.
    steps->push_back ({ 0, [&host, &ctx, &engine, playTone, auxLeg, auxLoaded, auxDrawn]
    {
        engine.stop();
        auto* lane = host.auxLane (kAuxLane);
        if (lane == nullptr || (*auxDrawn)[0] < 0) return;

        const auto& laneStrip = engine.getAuxLaneStrip (kAuxLane);
        if (laneStrip.insertMode[(size_t) kAuxSlot].load() != AuxLaneStrip::kInsertEmpty
            || laneStrip.isBuiltinLoaded (kAuxSlot))
        {
            ctx.note ("the first aux slot is in use, so the reverb tail is not checked");
            return;
        }
        if (! lane->loadBuiltin (kAuxSlot, "dusk.builtin.reverb"))
        {
            ctx.expect (false, "the reverb would not load on the first aux lane");
            return;
        }
        *auxLoaded = true;
        ctx.cleanup ([&host, auxLoaded]
        {
            if (! *auxLoaded) return;
            if (auto* l = host.auxLane (kAuxLane)) l->unloadSlot (kAuxSlot);
        });
        *auxLeg = true;
        playTone();
    }, [&host, auxDrawn]
    {
        auto* lane = host.auxLane (kAuxLane);
        if (lane == nullptr || (*auxDrawn)[0] < 0)
        {
            *auxDrawn = { -1, -1 };
            return true;
        }
        const auto now = lane->metersDrawn (0);
        for (std::size_t i = 0; i < now.size(); ++i)
            (*auxDrawn)[i] = std::max ((*auxDrawn)[i], now[i]);
        return (*auxDrawn)[0] > 0 && (*auxDrawn)[1] > 0;
    }, "the aux strip meter or the first Sources row drew no level while a tone played through the lane" });
    steps->push_back ({ 1500, [&engine] { engine.stop(); } });
    auto auxQuiet = quietFor (host, ctx, kTailMs, "whether the aux meter came to rest after Stop");
    steps->push_back ({ 0, [&host, &ctx, auxLeg, auxLoaded]
    {
        if (! *auxLeg) return;
        expectMeterAtRest (host, ctx, GuiHost::StripKind::Aux, kAuxLane, "rest-aux");
        if (auto* lane = host.auxLane (kAuxLane)) lane->unloadSlot (kAuxSlot);
        *auxLoaded = false;
    }, [auxLeg, auxQuiet] { return ! *auxLeg || auxQuiet(); },
       "the aux meter never came to rest after Stop", {}, kTailMs });
    steps->push_back ({ 300, [] {} });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

// A hidden lane or strip skips its refresh, so what changed while it was hidden
// has to be present when the view shows. Wait until it reports a readout
// before comparing the displayed value.
std::optional<ScenarioResult> runHiddenViewsShowCurrentState (GuiHost& host, ScenarioContext& ctx)
{
    if (! host.modalStackEmpty()) return ScenarioResult::skip ("requires no open modal");
    auto& track = ctx.session().track (0);
    auto& send = track.strip.auxSendDb[(size_t) kAuxLane];
    auto& liveSend = track.strip.liveAuxSendDb[(size_t) kAuxLane];
    keepStage (host, ctx);
    ctx.keep (track.strip.hpfEnabled);
    ctx.keep (track.strip.hpfFreq);
    ctx.keep (send);
    ctx.keep (liveSend);
    track.strip.hpfEnabled.store (false);
    send.store (-20.0f);
    liveSend.store (-20.0f);

    host.switchToStage (GuiHost::Stage::Aux);
    const int originalLane = host.activeAuxLane();
    if (originalLane >= 0 && originalLane != kAuxLane)
    {
        ctx.cleanup ([&host, originalLane] { host.clickAuxSelector (originalLane); });
        host.clickAuxSelector (kAuxLane);
    }
    if (host.activeAuxLane() != kAuxLane || host.auxLane (kAuxLane) == nullptr)
        return ScenarioResult::fail ("the aux stage does not show the first lane");

    static constexpr std::array<const char*, 2> kAuxPanels { "aux-1-return", "aux-1-sources" };
    auto auxFrames = std::make_shared<std::array<std::optional<std::uint64_t>, kAuxPanels.size()>>();
    auto consoleRepaints = std::make_shared<std::uint64_t> (0);
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        host.switchToStage (GuiHost::Stage::Mixing);
        const bool timeline = host.setTimelineShown (false);
        const int originalPage = host.consoleBank();
        ctx.cleanup ([&host, timeline, originalPage]
        {
            if (originalPage >= 0 && originalPage != host.consoleBank())
                host.pressKey (std::to_string (originalPage + 1), static_cast<char> ('1' + originalPage));
            host.setTimelineShown (timeline);
        });
        if (originalPage != 0)
            ctx.expect (host.pressKey ("1", '1'), "the console did not take the first page digit");
    }, [&host]
    {
        return std::all_of (kAuxPanels.begin(), kAuxPanels.end(), [&host] (const char* panel)
        {
            return host.panelShown (panel) == 1 && host.panelFrames (panel).value_or (0) > 0;
        });
    }, "the first aux lane's Return and Sources panels did not both draw", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&host, &send, &liveSend, auxFrames]
    {
        for (std::size_t i = 0; i < kAuxPanels.size(); ++i)
            (*auxFrames)[i] = host.panelFrames (kAuxPanels[i]);
        send.store (-7.5f);
        liveSend.store (-7.5f);
    }, [&host]
    {
        const auto closing = host.nativePanelsClosing();
        return host.consolePageMatches (0)
            && std::all_of (kAuxPanels.begin(), kAuxPanels.end(), [&host, &closing] (const char* panel)
            {
                return host.panelShown (panel) != 1 && std::find (closing.begin(), closing.end(), panel) == closing.end();
            });
    }, "the aux panels did not hide or the console did not draw its first page", {}, kSettleBoundMs });
    steps->push_back ({ kHiddenMs, [&host, &ctx, auxFrames]
    {
        for (std::size_t i = 0; i < kAuxPanels.size(); ++i)
        {
            const char* panel = kAuxPanels[i];
            ctx.expect (host.panelShown (panel) != 1 && host.panelFrames (panel) == (*auxFrames)[i],
                        std::string (panel) + " appeared or drew a frame while hidden");
        }
        host.switchToStage (GuiHost::Stage::Aux);
        auto* lane = host.auxLane (kAuxLane);
        ctx.expect (lane != nullptr && lane->captureSources (true), "the first aux Sources panel is not showing");
        ctx.cleanup ([&host] { if (auto* l = host.auxLane (kAuxLane)) l->captureSources (false); });
    } });
    steps->push_back ({ 0, [&host, &ctx]
    {
        auto* lane = host.auxLane (kAuxLane);
        const auto rows = lane != nullptr ? lane->sourceRows() : std::vector<std::string>();
        const auto row = std::find_if (rows.begin(), rows.end(),
                                       [] (const std::string& drawn) { return drawn.rfind ("1\t", 0) == 0; });
        if (ctx.expect (row != rows.end(), "the lane's first frame after it showed drew no first Sources row"))
            ctx.expect (row->find ("\t-7.5 dB\t") != std::string::npos,
                        "the lane's first frame after it showed drew the first Sources row as \"" + *row
                            + "\", not at the -7.5 dB it was set to while hidden");
    }, [&host]
    {
        auto* lane = host.auxLane (kAuxLane);
        return lane == nullptr || ! lane->sourceRows().empty();
    }, "the lane's Sources panel drew no frame after it showed" });
    steps->push_back ({ kHiddenMs, [&host, &track, consoleRepaints]
    {
        *consoleRepaints = host.meterRepaintRequests();
        track.strip.hpfFreq.store (120.0f);
        track.strip.hpfEnabled.store (true);
    } });
    steps->push_back ({ kHiddenMs, [&host, &ctx, consoleRepaints]
    {
        const auto more = host.meterRepaintRequests() - *consoleRepaints;
        ctx.expect (more == 0, "the channel strips asked for " + std::to_string (more) + " repaints while hidden");
        host.switchToStage (GuiHost::Stage::Mixing);
    } });
    steps->push_back ({ 0, [&host, &ctx]
    {
        const auto text = host.stripFilterText (0, true).value_or ("");
        ctx.expect (text == "120", "the strip's high-pass read '" + text + "' after it was set to 120 while hidden");
    }, [&host] { return host.stripFilterText (0, true).has_value(); },
        "the strip did not draw its high-pass after showing the console", {}, kSettleBoundMs });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

// The gain-reduction and VU meters and the mini timeline only draw, so their
// timers stop while a console page or the whole console is hidden, and start
// again, with what changed meanwhile, the moment it shows.
std::optional<ScenarioResult> runHiddenMeterTimersRest (GuiHost& host, ScenarioContext& ctx)
{
    if (! host.modalStackEmpty()) return ScenarioResult::skip ("requires no open modal");
    auto& strip = ctx.session().track (0).strip;
    keepStage (host, ctx);
    ctx.keep (strip.hpfEnabled);
    ctx.keep (strip.hpfFreq);
    strip.hpfEnabled.store (false);
    host.switchToStage (GuiHost::Stage::Mixing);
    const bool timeline = host.setTimelineShown (false);
    ctx.cleanup ([&host, timeline] { host.setTimelineShown (timeline); });
    const int originalPage = host.consoleBank();
    const auto size = host.mainWindowSize();
    if (size.size() >= 4)
    {
        ctx.cleanup ([&host, size] { host.resizeMainWindow (size[0], size[1]); });
        if (! host.resizeMainWindow (size[2], size[1]))
            ctx.note ("the window would not take its smallest width");
    }
    ctx.cleanup ([&host, originalPage]
    {
        if (originalPage >= 0 && originalPage < host.consolePageCount())
            host.pressKey (std::to_string (originalPage + 1), (char) ('1' + originalPage));
    });

    auto paged = std::make_shared<bool> (false);
    const auto showPage = [&host, &ctx] (int page)
    {
        const char digit = static_cast<char> ('1' + page);
        ctx.expect (host.pressKey (std::string (1, digit), digit), "the console did not take its page digit");
    };
    const auto expectTimer = [&host, &ctx] (bool running, const std::string& what)
    {
        const auto state = host.stripMeterTimerRunning (0);
        ctx.expect (state.has_value() && *state == running,
                    ! state ? "the first channel strip is missing"
                            : "the first channel strip's gain-reduction meter " + what);
    };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ kHiddenMs, [&host, &ctx, paged, showPage]
    {
        *paged = host.consolePageCount() > 1;
        if (! *paged)
            ctx.note ("the console shows every strip at its narrowest width, so no page is hidden");
        else
            showPage (0);
    } });
    steps->push_back ({ kHiddenMs, [paged, showPage, expectTimer]
    {
        expectTimer (true, "is stopped while its page shows");
        if (*paged) showPage (1);
    }, [&host] { return host.consolePageMatches (0); },
        "the console did not draw its first page", {}, kSettleBoundMs });
    steps->push_back ({ kHiddenMs, [&strip, paged, showPage, expectTimer]
    {
        if (! *paged) return;
        expectTimer (false, "still runs while its page is hidden");
        strip.hpfFreq.store (120.0f);
        strip.hpfEnabled.store (true);
        showPage (0);
    }, [&host, paged] { return ! *paged || host.consolePageMatches (1); },
        "the console did not draw its second page", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&host, &ctx, paged, expectTimer]
    {
        if (*paged)
        {
            expectTimer (true, "did not start again when its page showed");
            const auto text = host.stripFilterText (0, true).value_or ("");
            ctx.expect (text == "120", "the strip's high-pass read '" + text + "' after it was set to 120 off-page");
        }
        host.switchToStage (GuiHost::Stage::Aux);
    }, [&host, paged]
    {
        return ! *paged || (host.consolePageMatches (0) && host.stripFilterText (0, true).has_value());
    }, "the first page did not draw the strip's high-pass when it returned", {}, kSettleBoundMs });
    steps->push_back ({ kHiddenMs, [&host, &ctx, &strip, expectTimer]
    {
        const int running = host.meterTimersRunning();
        ctx.expect (running == 0, std::to_string (running) + " meter timers still run with the console hidden");
        strip.hpfFreq.store (240.0f);
        strip.hpfEnabled.store (true);
        host.switchToStage (GuiHost::Stage::Mixing);
        ctx.expect (host.meterTimersRunning() > 0, "no meter timer started again when the console showed");
        expectTimer (true, "did not start again when the console showed");
    } });
    steps->push_back ({ 0, [&host, &ctx]
    {
        const auto text = host.stripFilterText (0, true).value_or ("");
        ctx.expect (text == "240", "the strip's high-pass read '" + text + "' after it was set to 240 while hidden");
    }, [&host] { return host.stripFilterText (0, true).has_value(); },
        "the strip did not draw its high-pass after showing the console", {}, kSettleBoundMs });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar hiddenViews { Scenario {
    "gui.hidden_meters_show_current_state", { "gui", "meter" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runHiddenViewsShowCurrentState (host, ctx); }
} };

const ScenarioRegistrar hiddenMeterTimers { Scenario {
    "gui.hidden_meter_timers_rest", { "gui", "meter" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runHiddenMeterTimersRest (host, ctx); }
} };

// The tape strip, the mini timeline that stands in for it, the MASTERING page
// with its overview, and the transport bar refresh for what they draw. Each
// rests while it is hidden, and shows the present state as soon as it is back.
std::optional<ScenarioResult> runHiddenViewRefreshRests (GuiHost& host, ScenarioContext& ctx)
{
    static constexpr int kCatchUpMs = 100;
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    const bool expanded = host.timelineViewMatches (true);
    const auto playhead = transport.getPlayhead();
    keepStage (host, ctx);
    ctx.cleanup ([&host, &transport, expanded, playhead]
    {
        host.setTimelineShown (expanded);
        transport.setPlayhead (playhead);
    });
    const auto expectRefresh = [&host, &ctx] (const char* view, bool running, const std::string& when)
    {
        ctx.expect (host.viewRefreshRunning (view) == running,
                    std::string ("the ") + view + " refresh " + (running ? "does not run " : "still runs ") + when);
    };
    auto clock = std::make_shared<std::string>();
    auto paints = std::make_shared<int> (0);
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &transport]
    {
        host.switchToStage (GuiHost::Stage::Recording);
        host.setTimelineShown (true);
        transport.setPlayhead (0);
    } });
    steps->push_back ({ kHiddenMs, [&host, expectRefresh]
    {
        expectRefresh ("tape", true, "while the timeline shows");
        expectRefresh ("mini-timeline", false, "while the timeline shows in its place");
        expectRefresh ("mastering", false, "while another stage shows");
        expectRefresh ("waveform", false, "while another stage shows");
        host.setTimelineShown (false);
    } });
    steps->push_back ({ kHiddenMs, [&host, expectRefresh, paints]
    {
        expectRefresh ("tape", false, "while the timeline is collapsed");
        expectRefresh ("mini-timeline", true, "while it stands in for the collapsed timeline");
        *paints = host.tapePaints();
        host.setTimelineShown (true);
    } });
    steps->push_back ({ kHiddenMs, [&host, &ctx, expectRefresh, paints, clock]
    {
        expectRefresh ("tape", true, "once the timeline shows again");
        expectRefresh ("mini-timeline", false, "once the timeline shows again");
        ctx.expect (host.tapePaints() > *paints, "the tape strip drew nothing when the timeline showed again");
        *clock = host.clockText();
        host.switchToStage (GuiHost::Stage::Aux);
    } });
    steps->push_back ({ kHiddenMs, [&engine, &transport]
    {
        transport.setPlayhead (static_cast<std::int64_t> (90.0 * engine.getTimelineSampleRate()));
    } });
    steps->push_back ({ kHiddenMs, [&host, &ctx, expectRefresh, clock]
    {
        expectRefresh ("tape", false, "while the AUX stage shows");
        expectRefresh ("mini-timeline", false, "while the AUX stage shows");
        ctx.expect (host.clockText() == *clock,
                    "the hidden transport bar's clock went from \"" + *clock + "\" to \"" + host.clockText() + "\"");
        host.switchToStage (GuiHost::Stage::Recording);
    } });
    steps->push_back ({ kCatchUpMs, [&host, &ctx, clock]
    {
        ctx.expect (host.clockText() != *clock,
                    "the transport bar still shows \"" + *clock + "\" after it came back, though the playhead moved "
                    "while it was hidden");
        host.switchToStage (GuiHost::Stage::Mastering);
    } });
    steps->push_back ({ kHiddenMs, [&host, expectRefresh]
    {
        expectRefresh ("mastering", true, "while the MASTERING stage shows");
        expectRefresh ("waveform", true, "while the MASTERING stage shows");
        expectRefresh ("tape", false, "while the MASTERING stage shows");
        host.switchToStage (GuiHost::Stage::Recording);
    } });
    steps->push_back ({ kHiddenMs, [expectRefresh]
    {
        expectRefresh ("mastering", false, "after the MASTERING stage was left");
        expectRefresh ("waveform", false, "after the MASTERING stage was left");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar hiddenViewRefresh { Scenario {
    "gui.hidden_view_refresh_rests", { "gui", "idle" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runHiddenViewRefreshRests (host, ctx); }
} };

const ScenarioRegistrar idleMeters { Scenario {
    "gui.idle_meters_stay_still", { "gui", "meter" }, Needs::Engine | Needs::Gui,
    {}, {}, 90000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runIdleMetersStayStill (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
