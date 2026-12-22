#include "../GuiScenarioSupport.h"
#include "../../../engine/sfz/SfzLibraryService.h"
#include "../../../session/SessionSerializer.h"
#include "../../../session/TakeComp.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
constexpr int kQuietMs = 1000;
constexpr int kHoldMs = 2000;
constexpr int kPollGapMs = 200;
constexpr int kDrawBoundMs = 10000;
constexpr int kFloorWindowMs = 1500;
constexpr int kFloorMs = 250;
// Dear ImGui's tooltip delay is 400 ms, and a panel that stopped drawing before it ran
// out would leave the tooltip to the safety frame.
constexpr int kDrawsOnForMs = 500;
constexpr float kClockAfterRestS = 0.05f;

using Clock = std::chrono::steady_clock;
using Panels = std::vector<std::string>;

// The panels' frames summed; empty while any of them is closed.
std::optional<std::uint64_t> framesOf (const GuiHost& host, const Panels& panels)
{
    std::uint64_t total = 0;
    for (const auto& tag : panels)
    {
        const auto frames = host.panelFrames (tag);
        if (! frames) return std::nullopt;
        total += *frames;
    }
    return total;
}

struct Quiet
{
    std::uint64_t seen = 0;
    Clock::time_point since {}, lastPoll {};
};

// True once the panels' frame count has held still for kQuietMs of polls no more
// than kPollGapMs apart. The panels draw on the message thread this polls from, so
// time that thread spent stalled shows nothing either way.
std::function<bool()> framesQuiet (GuiHost& host, Panels panels)
{
    auto quiet = std::make_shared<Quiet>();
    return [&host, panels, quiet]
    {
        const auto frames = framesOf (host, panels);
        const auto at = Clock::now();
        const bool stalled = at - quiet->lastPoll > std::chrono::milliseconds (kPollGapMs);
        quiet->lastPoll = at;
        if (! frames || *frames != quiet->seen || stalled)
        {
            quiet->seen = frames.value_or (0);
            quiet->since = at;
            return false;
        }
        return at - quiet->since >= std::chrono::milliseconds (kQuietMs);
    };
}

struct FrameWindow
{
    std::vector<std::uint64_t> frames;
    Clock::time_point at {};
};

// The phase analysis starts over, and PHASE redraws as it warms up again, after an
// interruption or after the page falls so far behind the audio that the analysis
// feed overflows. Only the mastering panels need uninterrupted audio for a
// no-change observation. `atStart` runs as each window opens.
std::function<bool()> idleWindow (GuiHost& host, ScenarioContext& ctx, Panels panels,
                                  std::shared_ptr<FrameWindow> start, int windowMs, bool safetyFrame,
                                  const AudioEngine* audio, std::function<void()> atStart = {})
{
    return [&host, &ctx, panels, start, windowMs, safetyFrame, audio, atStart, quiet = framesQuiet (host, panels),
            gated = std::optional<std::int64_t> {}, analysed = std::optional<std::uint64_t> {}]() mutable
    {
        const bool phaseOn = audio != nullptr && audio->getCurrentSampleRate() > 0.0
                          && ctx.session().mastering().phase.enabled.load();
        const auto* report = phaseOn ? host.masteringPhaseReport() : nullptr;
        if (audio != nullptr)
        {
            const auto count = audio->getGatedBlockCount();
            const bool interrupted = gated && count != *gated;
            const bool restarted = analysed && report != nullptr && (report->warming || report->frames < *analysed);
            if (interrupted || restarted)
            {
                if (start->at != Clock::time_point {})
                {
                    ctx.note (interrupted ? "audio was interrupted during the idle frame measurement; starting a new window"
                                          : "the phase analysis started over during the idle frame measurement; "
                                            "starting a new window");
                    if (safetyFrame) host.panelFramesOnDemand (true, false);
                }
                start->at = {};
                quiet = framesQuiet (host, panels);
            }
            gated = count;
            analysed = report != nullptr && ! report->warming ? std::optional<std::uint64_t> (report->frames) : std::nullopt;
        }
        // An expose restarts the panel's safety timer. Require an uninterrupted
        // interval under the same deadline, counting every frame in it.
        if (safetyFrame && start->at != Clock::time_point {})
        {
            for (const auto& tag : panels)
            {
                if (host.panelSystemRepaints (tag) == 0) continue;
                ctx.note (tag + " received a system repaint during the safety frame measurement ("
                          + host.panelFrameCauses (tag) + "), starting a new window");
                host.panelFramesOnDemand (true, false);
                start->at = {};
                quiet = framesQuiet (host, panels);
                break;
            }
        }
        if (start->at == Clock::time_point {})
        {
            if (phaseOn && (report == nullptr || report->warming)) return false;
            if (! quiet()) return false;
            if (safetyFrame) host.panelFramesOnDemand (true, true);
            start->frames.clear();
            for (const auto& tag : panels)
                start->frames.push_back (host.observePanelFrames (tag));
            start->at = Clock::now();
            if (atStart) atStart();
        }
        return Clock::now() - start->at >= std::chrono::milliseconds (windowMs);
    };
}

// With the safety frame off, panels at rest draw nothing at all for kHoldMs, from
// the moment `atStart` runs when it is given.
void pushStaysStill (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps,
                     const Panels& panels, const std::string& what, const AudioEngine* audio = nullptr,
                     std::function<void()> atStart = {})
{
    auto start = std::make_shared<FrameWindow>();
    steps.push_back ({ 0, [&host, &ctx, panels, start, what]
    {
        std::uint64_t drawn = 0;
        std::string by;
        for (std::size_t i = 0; i < panels.size(); ++i)
        {
            const auto frames = host.panelFrames (panels[i]);
            if (! ctx.expect (frames && *frames >= start->frames[i],
                              panels[i] + " closed or reset its frame count while it was watched")) return;
            const auto frameCount = *frames - start->frames[i];
            if (frameCount == 0) continue;
            drawn += frameCount;
            by += (by.empty() ? ": " : ", ") + panels[i] + " " + std::to_string (frameCount)
                  + " (" + host.panelFrameCauses (panels[i]) + ")";
        }
        ctx.expect (drawn == 0, what + " drew " + std::to_string (drawn) + " frames in "
                                    + std::to_string (kHoldMs) + " ms with nothing changing" + by);
    }, idleWindow (host, ctx, panels, start, kHoldMs, false, audio, std::move (atStart)),
    what + " never provided a full idle observation window", {}, kDrawBoundMs + kHoldMs });
}

enum class Cause { model, input };

struct Woken
{
    std::uint64_t base = 0, seen = 0;
    Clock::time_point at {}, lastFrame {}, lastPoll {};
};

// Panels at rest draw again once `change` has run, and the first frame after the
// rest moves Dear ImGui's clock by a frame, not by the rest. After input they keep
// drawing for long enough that a hover delay can run out. That watch times a frame
// by the poll that finds it, so a poll more than kPollGapMs after the last one,
// before the watch has seen enough, makes the input again and watches from there:
// an input `change` must be one that can be made twice.
void pushDrawsOn (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps,
                  const Panels& panels, const std::string& what, std::function<bool()> change,
                  Cause cause = Cause::model)
{
    auto woken = std::make_shared<Woken>();
    steps.push_back ({ 0, [] {}, framesQuiet (host, panels),
        "the panel never came to rest before " + what, {}, kDrawBoundMs });
    steps.push_back ({ 0, [&host, &ctx, panels, woken, what, change]
    {
        woken->base = woken->seen = framesOf (host, panels).value_or (0);
        for (const auto& tag : panels)
            host.panelClockAfterRest (tag);
        woken->at = woken->lastFrame = woken->lastPoll = Clock::now();
        ctx.expect (change(), what + " could not be made");
    } });
    steps.push_back ({ 0, [&host, &ctx, panels, what]
    {
        bool drawn = false;
        for (const auto& tag : panels)
        {
            const auto clock = host.panelClockAfterRest (tag);
            if (! clock) continue;
            drawn = true;
            ctx.expect (*clock <= kClockAfterRestS, what + ": the first frame " + tag + " drew after its rest moved its clock "
                                                       + std::to_string (*clock) + " s");
        }
        ctx.expect (drawn, what + " drew no frame after a rest");
    }, [&host, panels, woken]
    {
        const auto frames = framesOf (host, panels);
        return frames && *frames > woken->base;
    }, what + " drew no frame", {}, kDrawBoundMs });
    if (cause != Cause::input) return;
    steps.push_back ({ 0, [&ctx, woken, what]
    {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds> (woken->lastFrame - woken->at).count();
        ctx.expect (ms >= kDrawsOnForMs, what + ": the last frame came " + std::to_string (ms) + " ms after the input, under "
                                             + std::to_string (kDrawsOnForMs) + " ms");
    }, [&host, &ctx, panels, woken, what, change]
    {
        const auto now = Clock::now();
        const auto frames = framesOf (host, panels);
        const bool stalled = now - woken->lastPoll > std::chrono::milliseconds (kPollGapMs);
        woken->lastPoll = now;
        if (stalled && woken->lastFrame - woken->at < std::chrono::milliseconds (kDrawsOnForMs))
        {
            ctx.note (what + ": a poll came late, so the input was made again");
            woken->seen = frames.value_or (woken->seen);
            woken->at = woken->lastFrame = now;
            ctx.expect (change(), what + " could not be made again");
            return false;
        }
        if (frames && *frames != woken->seen)
        {
            woken->seen = *frames;
            woken->lastFrame = now;
        }
        return now - woken->at >= std::chrono::milliseconds (kDrawsOnForMs + 1000);
    }, what + " was not watched to its end", {}, kDrawBoundMs });
}

struct FloorWatch
{
    int intervalMs = kFloorMs;
    int windowMs = kFloorWindowMs;
    bool requirePeriodicCause = false;
};

// With the safety frame back on, each panel at rest draws at least once and never
// more often than its safety frame interval allows.
void pushFloor (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps,
                const Panels& panels, const std::string& what, const AudioEngine* audio = nullptr,
                FloorWatch watch = {})
{
    auto start = std::make_shared<FrameWindow>();
    steps.push_back ({ 0, [&host, &ctx, panels, start, watch]
    {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds> (Clock::now() - start->at).count();
        const auto most = static_cast<std::uint64_t> (ms / watch.intervalMs + 1);
        const auto in = " in " + std::to_string (ms) + " ms";
        for (std::size_t i = 0; i < panels.size(); ++i)
        {
            const auto frames = host.panelFrames (panels[i]);
            if (! ctx.expect (frames && *frames >= start->frames[i],
                              panels[i] + " closed or reset its frame count while it was watched")) continue;
            const auto drawn = *frames - start->frames[i];
            const auto causes = host.panelFrameCauses (panels[i]);
            ctx.expect (drawn >= 1, panels[i] + " drew no safety frame" + in);
            if (watch.requirePeriodicCause && drawn > 0)
                ctx.expect (causes.find ("the periodic frame") != std::string::npos,
                            panels[i] + " drew no periodic frame" + in + " (" + causes + ")");
            ctx.expect (drawn <= most, panels[i] + " drew " + std::to_string (drawn) + " frames" + in
                                           + " with nothing changing, more than the safety frame's "
                                           + std::to_string (most) + " (" + causes + ")");
        }
        host.panelFramesOnDemand (false, true);
    }, idleWindow (host, ctx, panels, start, watch.windowMs, true, audio),
    what + " never provided a full safety frame observation window", {}, kDrawBoundMs + watch.windowMs });
}

void pushOpened (GuiHost& host, std::vector<Step>& steps, const Panels& panels,
                 std::function<bool()> ready, const std::string& what)
{
    steps.push_back ({ 0, [] {}, [&host, panels, ready] { return ready() && framesOf (host, panels).has_value(); },
        what + " never opened", {}, kDrawBoundMs });
    steps.push_back ({ 0, [&host] { host.panelFramesOnDemand (true, false); } });
}

struct Capture
{
    int width = 0, height = 0;
    std::vector<unsigned char> rgb;

    const unsigned char* pixel (int x, int y) const
    {
        if (x < 0 || y < 0 || x >= width || y >= height) return nullptr;
        return &rgb[(static_cast<std::size_t> (y) * static_cast<std::size_t> (width) + static_cast<std::size_t> (x)) * 3u];
    }
};

std::optional<Capture> readCapture (const std::filesystem::path& ppm)
{
    std::ifstream in (ppm, std::ios::binary);
    std::string magic;
    Capture capture;
    int maxValue = 0;
    in >> magic >> capture.width >> capture.height >> maxValue;
    if (! in || magic != "P6" || capture.width <= 0 || capture.height <= 0 || maxValue != 255) return std::nullopt;
    in.get();
    capture.rgb.resize (static_cast<std::size_t> (capture.width) * static_cast<std::size_t> (capture.height) * 3u);
    if (! in.read (reinterpret_cast<char*> (capture.rgb.data()), static_cast<std::streamsize> (capture.rgb.size())))
        return std::nullopt;
    return capture;
}

// The middle of the pixels along `row` that `wanted` picks; empty when there are none.
std::optional<double> columnOf (const Capture& capture, int row, bool (*wanted) (const unsigned char*))
{
    double sum = 0.0;
    int count = 0;
    for (int x = 0; x < capture.width; ++x)
        if (const auto* pixel = capture.pixel (x, row); pixel != nullptr && wanted (pixel))
        {
            sum += x;
            ++count;
        }
    if (count == 0) return std::nullopt;
    return sum / count;
}

struct DrawnPlayhead
{
    double x = 0.0;
    int width = 0;
};

// The middle of the playhead's red line along the row through a capture's middle;
// empty when the capture cannot be read or shows no playhead.
std::optional<DrawnPlayhead> playheadIn (const std::filesystem::path& ppm)
{
    const auto capture = readCapture (ppm);
    if (! capture) return std::nullopt;
    const auto x = columnOf (*capture, capture->height / 2, [] (const unsigned char* pixel)
                             { return pixel[0] > 0xc0 && pixel[1] < 0x70 && pixel[2] < 0x70; });
    if (! x) return std::nullopt;
    return DrawnPlayhead { *x, capture->width };
}

// Where the mini timeline puts a sample: the song runs to the last thing on the
// timeline, a minute at least, and the playhead when that is further.
double miniTimelineFraction (ScenarioContext& ctx, std::int64_t sample)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto end = static_cast<std::int64_t> (engine.getTimelineSampleRate() * 60.0);
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        for (const auto& r : session.track (t).regions) end = std::max (end, r.timelineStart + r.lengthInSamples);
        for (const auto& m : session.track (t).midiRegions.current()) end = std::max (end, m.timelineStart + m.lengthInSamples);
    }
    for (const auto& marker : session.getMarkers()) end = std::max (end, marker.timelineSamples);
    end = std::max (end, sample);
    return static_cast<double> (sample) / static_cast<double> (end);
}

// With frames on demand, what is on screen once the panel comes to rest is the
// last frame it drew: the playhead must be where the transport is, not where it was.
// With DUSKSTUDIO_SCENARIO_CAPTURE_DIR set the capture is also kept there as
// `capture`, for a reviewer to look at.
void pushPlayheadShown (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& what,
                        const std::string& capture)
{
    steps.push_back ({ 0, [] {}, framesQuiet (host, { "mini-timeline" }),
        "the mini timeline never came to rest " + what, {}, kDrawBoundMs });
    steps.push_back ({ 0, [&host, &ctx, what, capture]
    {
        const auto ppm = ctx.tempDir() / capture;
        if (const auto* destination = std::getenv ("DUSKSTUDIO_SCENARIO_CAPTURE_DIR");
            destination != nullptr && *destination != '\0')
        {
            const auto directory = std::filesystem::u8path (destination);
            std::error_code error;
            std::filesystem::create_directories (directory, error);
            host.capturePanel ("mini-timeline", directory / capture);
        }
        if (! host.capturePanel ("mini-timeline", ppm))
        {
            ctx.note ("this platform cannot read the mini timeline back, so the playhead " + what + " is not checked");
            return;
        }
        const auto drawn = playheadIn (ppm);
        if (! ctx.expect (drawn.has_value(), "the mini timeline read back " + what + " shows no playhead")) return;
        const double scale = host.uiScale();
        const double expected = 6.0 * scale + std::round (miniTimelineFraction (ctx, ctx.engine().getTransport().getPlayhead())
                                                          * std::max (1.0, drawn->width - 12.0 * scale));
        ctx.expect (std::abs (drawn->x - expected) <= 3.0 + scale,
                    "the mini timeline read back " + what + " has its playhead at x " + std::to_string (drawn->x)
                        + ", not at " + std::to_string (expected));
    } });
}

// The session comes back from a saved copy, in a folder of the case's own so the
// autosave cannot make the reload a recovery prompt.
std::optional<ScenarioResult> keepSession (GuiHost& host, ScenarioContext& ctx)
{
    auto& session = ctx.session();
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save the initial session");
    ctx.cleanup ([&host, &session, originalDir, restore]
    {
        drainModals (host);
        host.openSession (restore);
        applySessionDirectory (session, originalDir);
    });
    const auto folder = ctx.tempDir() / "session";
    std::error_code error;
    if (! std::filesystem::create_directories (folder, error) && error)
        return ScenarioResult::fail ("could not create the session folder");
    applySessionDirectory (session, folder);
    return std::nullopt;
}

std::optional<ScenarioResult> runMiniTimelineOnDemand (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& transport = engine.getTransport();
    if (! transport.isStopped()) return ScenarioResult::skip ("requires stopped transport");
    if (! host.modalStackEmpty()) return ScenarioResult::skip ("requires no open modal");
    if (auto failed = keepSession (host, ctx)) return failed;
    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Recording);
    const bool expanded = host.setTimelineShown (false);
    const auto size = host.mainWindowSize();
    ctx.cleanup ([&host, &transport, expanded, size, playhead = transport.getPlayhead()]
    {
        host.panelFramesOnDemand (false, true);
        if (size.size() >= 2) host.resizeMainWindow (size[0], size[1]);
        transport.setPlayhead (playhead);
        host.setTimelineShown (expanded);
    });

    const double rate = engine.getTimelineSampleRate();
    const auto seconds = [rate] (double s) { return static_cast<std::int64_t> (rate * s); };
    const auto ramp = ctx.tempDir() / "session" / "ramp.wav";
    if (! ctx.expect (writeRampFixture (ramp, rate, seconds (1.0)), "could not write the region's audio"))
        return ctx.verdict();
    auto fixture = loadMonoFixtureRegion (ctx, ramp, seconds (1.0));
    if (! fixture) return ctx.verdict();
    fixture->timelineStart = seconds (120.0);
    session.getMarkers().clear();

    const Panels mini { "mini-timeline" };
    auto steps = std::make_shared<std::vector<Step>>();
    pushOpened (host, *steps, mini, [] { return true; }, "the mini timeline");
    pushStaysStill (host, ctx, *steps, mini, "the idle mini timeline");
    pushPlayheadShown (host, ctx, *steps, "at rest", "mini-timeline-rest.ppm");
    pushDrawsOn (host, ctx, *steps, mini, "moving the playhead", [&transport, seconds]
    {
        transport.setPlayhead (seconds (20.0));
        return true;
    });
    pushPlayheadShown (host, ctx, *steps, "after the playhead moved", "mini-timeline-playhead.ppm");
    pushDrawsOn (host, ctx, *steps, mini, "adding a marker", [&session, seconds]
    {
        session.addMarker (seconds (10.0));
        return true;
    });
    pushDrawsOn (host, ctx, *steps, mini, "adding a region past the end", [&session, region = *fixture]
    {
        session.track (0).regions.push_back (region);
        return true;
    });
    pushPlayheadShown (host, ctx, *steps, "after a region lengthened the song", "mini-timeline-region.ppm");
    pushDrawsOn (host, ctx, *steps, mini, "moving the pointer over it",
                 [&host] { return host.panelInput ("mini-timeline", "hover"); }, Cause::input);
    pushDrawsOn (host, ctx, *steps, mini, "a click on it",
                 [&host, seconds] { return host.clickMiniSample (seconds (30.0)); }, Cause::input);
    // The framework takes the modifiers from every pointer event, and the pointer that
    // leaves the panel takes their release with it.
    pushDrawsOn (host, ctx, *steps, mini, "moving the pointer over it with Shift held",
                 [&host] { return host.panelInput ("mini-timeline", "shift + hover"); }, Cause::input);
    pushStaysStill (host, ctx, *steps, mini, "the mini timeline after a pointer that held Shift");
    pushDrawsOn (host, ctx, *steps, mini, "a key at it",
                 [&host] { return host.pressMiniKey ("left shift"); }, Cause::input);
    // From the size it finds, so a second resize changes the size again.
    pushDrawsOn (host, ctx, *steps, mini, "resizing the window", [&host]
    {
        const auto current = host.mainWindowSize();
        if (current.size() < 4) return false;
        const int narrower = current[0] - 60;
        return host.resizeMainWindow (narrower >= current[2] ? narrower : current[0] + 60, current[1]);
    }, Cause::input);
    pushStaysStill (host, ctx, *steps, mini, "the mini timeline after the changes");
    pushFloor (host, ctx, *steps, mini, "the idle mini timeline");
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

std::optional<ScenarioResult> runMasteringPanelsOnDemand (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& mastering = ctx.session().mastering();
    if (! engine.getTransport().isStopped()) return ScenarioResult::skip ("requires stopped transport");
    if (! host.modalStackEmpty()) return ScenarioResult::skip ("requires no open modal");
    if (host.masteringPanelsOpen() < 0) return ScenarioResult::skip ("this build has no native mastering panels");
    keepStage (host, ctx);
    ctx.cleanup ([&host] { host.panelFramesOnDemand (false, true); });
    ctx.keep (mastering.eqBandGainDb[2]);
    ctx.keep (mastering.limiterCeilingDb);
    ctx.keep (mastering.phase.bands);
    const auto lowThreshold = compBandParam (0, CompBandField::Threshold);
    ctx.keep (mastering.comp.atom (lowThreshold));
    host.switchToStage (GuiHost::Stage::Mastering);

    const Panels all { "mastering-eq", "mastering-comp", "mastering-limiter", "mastering-phase" };
    auto steps = std::make_shared<std::vector<Step>>();
    pushOpened (host, *steps, all, [&host] { return host.masteringPanelsOpen() == host.masteringPanelsExpected(); }, "the mastering panels");
    pushStaysStill (host, ctx, *steps, all, "the idle mastering panels", &engine);
    // The window losing the keyboard closes the panels' lists, and with none open
    // that leaves nothing to redraw.
    pushStaysStill (host, ctx, *steps, all, "the mastering panels told to close lists none had open", &engine,
                    [&host, &ctx]
                    {
                        ctx.expect (host.closeMasteringPanelLists(),
                                    "the mastering page could not close its panels' lists");
                    });
    pushDrawsOn (host, ctx, *steps, { "mastering-eq" }, "an EQ band's gain changing", [&mastering]
    {
        mastering.eqBandGainDb[2].store (mastering.eqBandGainDb[2].load() + 3.0f);
        return true;
    });
    pushDrawsOn (host, ctx, *steps, { "mastering-comp" }, "a band threshold changing", [&mastering, lowThreshold]
    {
        mastering.comp.set (lowThreshold, mastering.comp.get (lowThreshold) > -30.0f ? -40.0f : -20.0f);
        return true;
    });
    pushDrawsOn (host, ctx, *steps, { "mastering-limiter" }, "the limiter ceiling changing", [&mastering]
    {
        mastering.limiterCeilingDb.store (mastering.limiterCeilingDb.load() - 0.5f);
        return true;
    });
    pushDrawsOn (host, ctx, *steps, { "mastering-phase" }, "the phase band count changing", [&mastering]
    {
        mastering.phase.bands.store (mastering.phase.bands.load() == 16 ? 24 : 16);
        return true;
    });
    for (const auto& tag : all)
        pushDrawsOn (host, ctx, *steps, { tag }, "moving the pointer over " + tag,
                     [&host, tag] { return host.panelInput (tag, "hover"); }, Cause::input);
    pushStaysStill (host, ctx, *steps, all, "the mastering panels after the changes", &engine);
    pushFloor (host, ctx, *steps, all, "the idle mastering panels", &engine);
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

std::optional<ScenarioResult> runVirtualKeyboardOnDemand (GuiHost& host, ScenarioContext& ctx)
{
    if (! ctx.engine().getTransport().isStopped()) return ScenarioResult::skip ("requires stopped transport");
    if (! host.modalStackEmpty() || host.virtualKeyboardOpen())
        return ScenarioResult::skip ("requires no open modal");
    ctx.cleanup ([&host]
    {
        host.panelFramesOnDemand (false, true);
        host.closeVirtualKeyboard();
    });
    if (! host.clickVirtualKeyboardButton()) return ScenarioResult::fail ("the keyboard button could not be pressed");

    const Panels keyboard { "virtual-keyboard" };
    auto steps = std::make_shared<std::vector<Step>>();
    pushOpened (host, *steps, keyboard, [&host] { return host.virtualKeyboardOpen(); }, "the virtual keyboard");
    pushStaysStill (host, ctx, *steps, keyboard, "the idle virtual keyboard");
    pushDrawsOn (host, ctx, *steps, keyboard, "moving the pointer over it",
                 [&host] { return host.panelInput ("virtual-keyboard", "hover"); }, Cause::input);
    pushDrawsOn (host, ctx, *steps, keyboard, "a key at it",
                 [&host] { return host.panelInput ("virtual-keyboard", "left shift"); }, Cause::input);
    pushStaysStill (host, ctx, *steps, keyboard, "the virtual keyboard after the input");
    pushFloor (host, ctx, *steps, keyboard, "the idle virtual keyboard");
    // The window takes two pump ticks to go, and the next case must not find it.
    steps->push_back ({ 0, [&host] { host.closeVirtualKeyboard(); } });
    steps->push_back ({ 0, [] {}, [&host] { return ! host.virtualKeyboardOpen(); },
        "the virtual keyboard did not close", {}, kDrawBoundMs });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

std::optional<ScenarioResult> runPianoRollOnDemand (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& transport = engine.getTransport();
    if (! transport.isStopped()) return ScenarioResult::skip ("requires stopped transport");
    if (! host.modalStackEmpty()) return ScenarioResult::skip ("requires no open modal");
    if (auto failed = keepSession (host, ctx)) return failed;
    ctx.cleanup ([&host, &transport, playhead = transport.getPlayhead()]
    {
        host.panelFramesOnDemand (false, true);
        host.closePiano();
        transport.setPlayhead (playhead);
    });
    MidiRegion region;
    region.lengthInTicks = 7680;
    region.lengthInSamples = session.ticksToSamples (region.lengthInTicks, engine.getCurrentSampleRate());
    region.notes = { { 1, 60, 100, 1200, 480 }, { 1, 64, 90, 2400, 480 } };
    session.track (0).mode.store ((int) Track::Mode::Midi);
    session.track (0).midiRegions.publish (
        std::make_unique<std::vector<MidiRegion>> (std::initializer_list<MidiRegion> { region }));
    transport.setPlayhead (0);
    if (! host.openPiano (0, 0)) return ScenarioResult::fail ("piano roll did not open");

    const Panels roll { "piano-roll" };
    const auto middle = region.lengthInSamples / 2;
    auto steps = std::make_shared<std::vector<Step>>();
    pushOpened (host, *steps, roll, [&host] { return host.pianoRollOpen(); }, "the piano roll");
    pushStaysStill (host, ctx, *steps, roll, "the idle piano roll");
    pushDrawsOn (host, ctx, *steps, roll, "moving the playhead into the region", [&transport, middle]
    {
        transport.setPlayhead (middle);
        return true;
    });
    pushDrawsOn (host, ctx, *steps, roll, "moving the pointer over it",
                 [&host] { return host.panelInput ("piano-roll", "hover"); }, Cause::input);
    // The shell hands the piano roll every key its child does not hold, which on
    // Windows is all of them, and select all changes nothing the view's stamp reads.
    pushDrawsOn (host, ctx, *steps, roll, "select all passed on by the shell",
                 [&host] { return host.pressPeerKey (commandChord ('a'), controlCharacter ('a')); }, Cause::input);
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.pianoSelection().size() == 2, "select all did not select the region's two notes"); } });
    pushStaysStill (host, ctx, *steps, roll, "the piano roll after the changes");
    pushFloor (host, ctx, *steps, roll, "the idle piano roll");
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

std::optional<ScenarioResult> runStartupOnDemand (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native startup window");
   #else
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires no open dialog");
    if (! host.openStartupDialog ({ ctx.tempDir() / "First", ctx.tempDir() / "Second" }, false))
        return ScenarioResult::fail ("the startup dialog did not open");
    ctx.cleanup ([&host] { host.closeStartupDialog(); host.panelFramesOnDemand (false, true); });
    const Panels startup { "startup" };
    auto steps = std::make_shared<std::vector<Step>>();
    pushOpened (host, *steps, startup, [&host] { return host.startupDialogOpen(); }, "the startup dialog");
    pushStaysStill (host, ctx, *steps, startup, "the recent sessions list");
    pushDrawsOn (host, ctx, *steps, startup, "moving the pointer over the startup dialog",
                 [&host] { return host.panelInput ("startup", "hover"); }, Cause::input);
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickStartupControl ("row:1"), "the second recent session did not take a click"); } });
    steps->push_back ({ 0, [] {}, [&host] { return host.startupSelectedRow() == 1; },
                        "the second recent session was not selected" });
    const auto beforeUpdate = std::make_shared<std::uint64_t> (0);
    pushDrawsOn (host, ctx, *steps, startup, "a newer release becoming available", [&host, beforeUpdate]
    {
        *beforeUpdate = host.panelFrames ("startup").value_or (0);
        return host.showStartupUpdate ("v9.0.0");
    });
    steps->push_back ({ 0, [] {}, [&host, beforeUpdate]
    { return host.panelFrames ("startup").value_or (0) >= *beforeUpdate + 3; },
    "the update banner did not keep flashing with the safety frame off", {}, kDrawBoundMs });
    pushStaysStill (host, ctx, *steps, startup, "the startup dialog after the banner stopped flashing");
    steps->push_back ({ 0, [&host, &ctx, beforeUpdate]
    {
        const auto drawn = host.panelFrames ("startup").value_or (0) - *beforeUpdate;
        ctx.expect (drawn <= 12, "the update banner took " + std::to_string (drawn) + " frames for ten blinks");
    } });
    pushFloor (host, ctx, *steps, startup, "the idle startup dialog");
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

std::optional<ScenarioResult> runBuiltinOnDemand (GuiHost& host, ScenarioContext& ctx, bool inlineAux)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    (void) inlineAux;
    return ScenarioResult::skip ("requires the native built-in panels");
   #else
    auto& engine = ctx.engine();
    if (! host.canEmbedPluginEditors() || ! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and an embeddable window with no modal");

    static constexpr const char* kUnit = "dusk.builtin.utility";
    builtin::NativeBuiltinSlot* loadedSlot = nullptr;
    std::function<void()> closePanel;
    auto steps = std::make_shared<std::vector<Step>>();
    keepStage (host, ctx);
    ctx.cleanup (host.preserveKeyboardFocus());
    ctx.cleanup ([&host] { host.panelFramesOnDemand (false, true); });
    if (inlineAux)
    {
        auto& aux = engine.getAuxLaneStrip (kAuxLane);
        if (aux.insertMode[kAuxSlot].load() != AuxLaneStrip::kInsertEmpty
            || aux.getPluginSlot (kAuxSlot).holdsPlugin() || aux.isBuiltinLoaded (kAuxSlot)
            || aux.isNativeClapLoaded (kAuxSlot) || aux.isNativeLv2Loaded (kAuxSlot)
            || aux.isNativeVst3Loaded (kAuxSlot) || aux.isNativeAuLoaded (kAuxSlot)
            || aux.nativeInsertRestoreFailed (kAuxSlot))
            return ScenarioResult::skip ("requires an empty first aux insert");
        host.switchToStage (GuiHost::Stage::Aux);
        auto* lane = host.auxLane (kAuxLane);
        if (lane == nullptr) return ScenarioResult::fail ("the first aux lane is missing");
        keepCarriedInsert (ctx, ctx.session().auxLane (kAuxLane), kAuxSlot);
        ctx.cleanup ([&host, &engine, &aux, lane, mode = aux.insertMode[kAuxSlot].load()]
        {
            drainModals (host);
            engine.suspendProcessing();
            aux.unloadBuiltin (kAuxSlot);
            aux.insertMode[kAuxSlot].store (mode);
            engine.resumeProcessing();
            lane->refreshSlot (kAuxSlot);
            lane->rebuildSlots();
        });
        if (! lane->loadBuiltin (kAuxSlot, kUnit))
            return ScenarioResult::fail ("Utility could not load in the aux lane");
        loadedSlot = &aux.getBuiltinSlot (kAuxSlot);
    }
    else
    {
        host.switchToStage (GuiHost::Stage::Mixing);
        bool hasVisibleTrack = false;
        int trackIndex = 0;
        for (; trackIndex < Session::kNumTracks; ++trackIndex)
        {
            if (! host.stripMeterTimerRunning (trackIndex).value_or (false)) continue;
            hasVisibleTrack = true;
            const auto& candidate = engine.getChannelStrip (trackIndex);
            if (candidate.insertMode.load() != ChannelStrip::kInsertHardware
                && ! candidate.getPluginSlot().holdsPlugin() && ! candidate.isBuiltinLoaded()
                && ! candidate.isNativeClapLoaded() && ! candidate.isNativeLv2Loaded()
                && ! candidate.isNativeVst3Loaded() && ! candidate.isNativeAuLoaded()
                && ! candidate.isNativeMultisampleLoaded() && ! candidate.nativeInsertRestoreFailed())
                break;
        }
        if (! hasVisibleTrack)
            return ScenarioResult::fail ("the console has no visible channel strips");
        if (trackIndex == Session::kNumTracks)
            return ScenarioResult::skip ("requires an empty insert on a visible track");
        auto& strip = engine.getChannelStrip (trackIndex);
        auto* track = host.strip (trackIndex);
        if (track == nullptr) return ScenarioResult::fail ("the selected track strip is missing");
        ctx.cleanup ([&host, selected = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip()]
        {
            host.restoreTrackFocus (selected, focused);
        });
        keepCarriedInsert (ctx, ctx.session().track (trackIndex));
        ctx.cleanup ([&host, &engine, &strip, track, trackIndex, mode = strip.insertMode.load()]
        {
            drainModals (host);
            host.closeBuiltin (trackIndex);
            engine.suspendProcessing();
            strip.unloadBuiltin();
            strip.insertMode.store (mode);
            engine.resumeProcessing();
            track->refreshInsertButton();
        });
        track->loadBuiltin (kUnit);
        if (! strip.isBuiltinLoaded()) return ScenarioResult::fail ("Utility could not load on the selected track");
        const auto previousFrame = host.panelFrames ("console");
        steps->push_back ({ 0, [&host, &ctx, trackIndex]
        { ctx.expect (host.clickInsert (trackIndex, false), "the selected track's Utility insert took no click"); },
            [&host, trackIndex, previousFrame]
            {
                const auto shown = host.panelShown ("console");
                const auto frame = host.panelFrames ("console");
                return shown < 0 || (shown == 1 && frame.value_or (0) >= 2 && frame != previousFrame
                    && ! host.consoleControlPoint ("track." + std::to_string (trackIndex) + ".insert").empty());
            }, "the selected track's insert did not draw", {}, kDrawBoundMs });
        loadedSlot = &strip.getBuiltinSlot();
        closePanel = [&host, trackIndex] { host.closeBuiltin (trackIndex); };
    }

    const std::string tag = inlineAux ? "aux-builtin" : "builtin-editor";
    const Panels panels { tag };
    auto& slot = *loadedSlot;
    pushOpened (host, *steps, panels, [] { return true; }, "Utility's parameter panel");
    pushStaysStill (host, ctx, *steps, panels, "the idle Utility panel");
    for (int index = 0; index < slot.paramCount(); ++index)
    {
        const auto* info = slot.paramInfo (index);
        if (info == nullptr || info->hidden) continue;
        const float next = info->minValue;
        const float other = info->maxValue;
        pushDrawsOn (host, ctx, *steps, panels, std::string ("changing Utility's ") + info->name,
                     [&slot, index, next, other]
        {
            const float current = slot.getParamValue (index);
            slot.setParamValue (index, std::abs (current - next) < 0.001f ? other : next);
            return std::abs (slot.getParamValue (index) - current) > 0.001f;
        });
    }
    pushDrawsOn (host, ctx, *steps, panels, "moving the pointer over Utility",
                 [&host, tag] { return host.panelInput (tag, "hover"); }, Cause::input);
    pushStaysStill (host, ctx, *steps, panels, "the Utility panel after the changes");
    pushFloor (host, ctx, *steps, panels, "the idle Utility panel");
    if (closePanel)
    {
        // As the console asks on every tick once a unit has left its slot, until the
        // panel is gone.
        steps->push_back ({ 0, closePanel });
        steps->push_back ({ 0, [] {}, [&host, closePanel]
        {
            closePanel();
            return host.nativePanelsClosing().empty();
        }, "Utility's panel never closed while it was asked to again and again", {}, 2000 });
    }
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// DuskPanelWindow's plate margin, in design pixels, around the body the editor's
// points are measured from.
constexpr double kPlateMargin = 6.0;
constexpr int kRollMs = 1500;

// A point audioEditorPoint gives, in the editor window's own pixels.
std::optional<std::array<int, 2>> editorPixel (GuiHost& host, const std::string& kind, std::int64_t sample)
{
    const auto point = host.audioEditorPoint (kind, sample);
    if (point.size() != 2) return std::nullopt;
    const double scale = host.uiScale();
    return std::array<int, 2> { static_cast<int> (std::lround ((kPlateMargin + point[0]) * scale)),
                                static_cast<int> (std::lround ((kPlateMargin + point[1]) * scale)) };
}

bool isEditorPlayhead (const unsigned char* pixel)
{
    return pixel[0] >= 0xf0 && pixel[1] >= 0xd8 && pixel[1] <= 0xf4 && pixel[2] >= 0xb0 && pixel[2] <= 0xd0;
}

// The waveform's blue, bright on the focused region and dimmed on another.
bool isEditorWaveform (const unsigned char* pixel)
{
    return pixel[2] >= 0x70 && pixel[2] >= pixel[0] + 0x30 && pixel[2] >= pixel[1];
}

// With DUSKSTUDIO_SCENARIO_CAPTURE_DIR set a capture is also kept there, for a reviewer.
void keepCapture (const std::filesystem::path& ppm)
{
    const auto* destination = std::getenv ("DUSKSTUDIO_SCENARIO_CAPTURE_DIR");
    if (destination == nullptr || *destination == '\0') return;
    const auto directory = std::filesystem::u8path (destination);
    std::error_code error;
    std::filesystem::create_directories (directory, error);
    std::filesystem::copy_file (ppm, directory / ppm.filename(), std::filesystem::copy_options::overwrite_existing, error);
}

// What the audio editor shows once it comes to rest is its last frame: the capture's
// playhead line must stand where the transport is.
void pushEditorPlayheadShown (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& what)
{
    steps.push_back ({ 0, [] {}, framesQuiet (host, { "audio-editor" }),
        "the audio editor never came to rest " + what, {}, kDrawBoundMs });
    steps.push_back ({ 0, [&host, &ctx, what]
    {
        const auto ppm = ctx.tempDir() / "audio-editor-playhead.ppm";
        if (! host.capturePanel ("audio-editor", ppm))
        {
            ctx.note ("this platform cannot read the audio editor back, so the playhead " + what + " is not checked");
            return;
        }
        keepCapture (ppm);
        const auto capture = readCapture (ppm);
        const auto expected = editorPixel (host, "wave", ctx.engine().getTransport().getPlayhead());
        if (! ctx.expect (capture && expected, "the audio editor read back " + what + " could not be placed")) return;
        const auto drawn = columnOf (*capture, (*expected)[1], isEditorPlayhead);
        if (! ctx.expect (drawn.has_value(), "the audio editor read back " + what + " shows no playhead")) return;
        ctx.expect (std::abs (*drawn - (*expected)[0]) <= 3.0 + host.uiScale(),
                    "the audio editor read back " + what + " has its playhead at x " + std::to_string (*drawn)
                        + ", not at " + std::to_string ((*expected)[0]));
    } });
}

std::optional<ScenarioResult> runAudioEditorOnDemand (GuiHost& host, ScenarioContext& ctx)
{
    if (auto early = beginTakeCase (host, ctx)) return early;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& transport = engine.getTransport();
    auto& track = session.track (0);
    const auto ids = addLevelTakes (ctx, track, 2);
    if (! ids) return ScenarioResult::fail ("could not write the take fixture");
    promoteTakeRange (session, track, track.takes[0], 0, kTakeCaseLength);
    ctx.keep (session.tempoBpm);
    ctx.cleanup ([&host, &session, &transport, mode = session.editMode, playhead = transport.getPlayhead(),
                  loop = transport.isLoopEnabled(), loopStart = transport.getLoopStart(), loopEnd = transport.getLoopEnd(),
                  size = host.mainWindowSize()]
    {
        host.panelFramesOnDemand (false, true);
        if (size.size() >= 2) host.resizeMainWindow (size[0], size[1]);
        transport.setState (Transport::State::Stopped);
        transport.setPlayhead (playhead);
        transport.setLoopRange (loopStart, loopEnd);
        transport.setLoopEnabled (loop);
        session.editMode = mode;
    });
    transport.setPlayhead (0);
    if (! host.openAudioEditor (0, 0)) return ScenarioResult::fail ("the audio editor did not open");

    const Panels editor { "audio-editor" };
    auto steps = std::make_shared<std::vector<Step>>();
    pushOpened (host, *steps, editor, [&host] { return host.audioEditorTakeLanes().size() == 2; }, "the audio editor");
    pushStaysStill (host, ctx, *steps, editor, "the idle audio editor");
    pushDrawsOn (host, ctx, *steps, editor, "moving the playhead", [&transport]
    {
        transport.setPlayhead (transport.getPlayhead() == kTakeCaseLength * 3 / 4 ? kTakeCaseLength / 8
                                                                               : kTakeCaseLength * 3 / 4);
        return true;
    });
    pushEditorPlayheadShown (host, ctx, *steps, "after the playhead moved");

    // A file the editor has not read yet: its waveform arrives from the worker after
    // the frame the new regions drew, and only the waveform's own change can draw it.
    pushDrawsOn (host, ctx, *steps, editor, "a new take landing on the track", [&ctx, &session, &track]
    {
        if (! addLevelTake (ctx, track, "New", 0, kTakeCaseLength, 0.9f)) return false;
        promoteTakeRange (session, track, track.takes.back(), 0, kTakeCaseLength);
        return true;
    });
    steps->push_back ({ 0, [] {}, framesQuiet (host, editor),
        "the audio editor never came to rest after the new take", {}, kDrawBoundMs });
    steps->push_back ({ 0, [&host, &ctx]
    {
        const auto ppm = ctx.tempDir() / "audio-editor-waveform.ppm";
        if (! host.capturePanel ("audio-editor", ppm))
        {
            ctx.note ("this platform cannot read the audio editor back, so the loaded waveform is not checked");
            return;
        }
        keepCapture (ppm);
        // A steady level draws as a line at that level, so the waveform's column is
        // searched from the take stripe down to the lanes' lower quarter.
        const auto capture = readCapture (ppm);
        const auto top = editorPixel (host, "stripe", kTakeCaseLength * 3 / 8);
        const auto bottom = editorPixel (host, "wave", kTakeCaseLength * 3 / 8);
        if (! ctx.expect (capture && top && bottom, "the audio editor read back after the new take could not be placed"))
            return;
        bool shown = false;
        for (int y = (*top)[1] + 4; y <= (*bottom)[1] && ! shown; ++y)
            for (int dx = -2; dx <= 2 && ! shown; ++dx)
                if (const auto* pixel = capture->pixel ((*bottom)[0] + dx, y))
                    shown = isEditorWaveform (pixel);
        ctx.expect (shown, "the new take's waveform was not drawn once it had loaded");
    } });

    auto rolled = std::make_shared<std::uint64_t> (0);
    pushDrawsOn (host, ctx, *steps, editor, "the transport rolling", [&host, &transport, rolled]
    {
        transport.setPlayhead (0);
        *rolled = host.panelFrames ("audio-editor").value_or (0);
        transport.setState (Transport::State::Playing);
        return true;
    });
    steps->push_back ({ 1000, [&host, &ctx, &transport, rolled]
    {
        const auto drawn = host.panelFrames ("audio-editor").value_or (0) - *rolled;
        transport.setState (Transport::State::Stopped);
        ctx.expect (transport.getPlayhead() > 0, "the transport did not roll");
        ctx.expect (drawn >= 10, "the rolling playhead, moving hundreds of pixels a second, drew only "
                                     + std::to_string (drawn) + " frames in a second");
    } });
    pushEditorPlayheadShown (host, ctx, *steps, "after the transport stopped");

    // Zoomed all the way out the playhead crosses less than a pixel in kRollMs, so the
    // rolling transport draws for that pixel at most rather than on every tick.
    steps->push_back ({ 0, [&host] { host.clickAudioEditorButton ("Zoom fit"); } });
    steps->push_back ({ 0, [&host, &transport]
    {
        transport.setPlayhead (0);
        for (int i = 0; i < 80; ++i) host.pressPeerKey ("-", '-');
    }, framesQuiet (host, editor), "the audio editor never came to rest before zooming out", {}, kDrawBoundMs });
    steps->push_back ({ 0, [] {}, [&host]
    {
        const auto view = host.audioEditorView();
        return ! view.empty() && view[0] <= 1.1e-5;
    }, "the audio editor did not zoom all the way out", {}, kDrawBoundMs });
    steps->push_back ({ 0, [&host, &ctx, &transport, rolled]
    {
        const auto at = host.audioEditorPoint ("wave", 0);
        ctx.expect (! at.empty() && at[0] >= 0, "zoomed out, the playhead at the start is not in view");
        *rolled = host.panelFrames ("audio-editor").value_or (0);
        transport.setState (Transport::State::Playing);
    }, framesQuiet (host, editor), "the audio editor never came to rest zoomed out", {}, kDrawBoundMs });
    steps->push_back ({ kRollMs, [&host, &ctx, &transport, rolled]
    {
        const auto drawn = host.panelFrames ("audio-editor").value_or (0) - *rolled;
        transport.setState (Transport::State::Stopped);
        ctx.expect (transport.getPlayhead() > 0, "the transport did not roll zoomed out");
        ctx.expect (drawn <= 3, "zoomed all the way out, the rolling playhead drew " + std::to_string (drawn)
                                    + " frames in " + std::to_string (kRollMs) + " ms ("
                                    + host.panelFrameCauses ("audio-editor") + ")");
    } });
    pushDrawsOn (host, ctx, *steps, editor, "a click on Zoom fit",
                 [&host] { return host.clickAudioEditorButton ("Zoom fit"); }, Cause::input);

    pushDrawsOn (host, ctx, *steps, editor, "the region's gain changing", [&track]
    {
        if (track.regions.empty()) return false;
        track.regions.front().gainDb = track.regions.front().gainDb > 0.0f ? -3.0f : 3.0f;
        return true;
    });
    pushDrawsOn (host, ctx, *steps, editor, "a take being renamed", [&track]
    {
        track.takes.front().name = track.takes.front().name == "First" ? "Second" : "First";
        return true;
    });
    pushDrawsOn (host, ctx, *steps, editor, "a take being soloed", [&engine, &session, take = ids->back()]
    {
        if (session.takeAudition.takeId == take) engine.clearTakeAudition();
        else engine.setTakeAudition (0, take);
        return true;
    });
    pushDrawsOn (host, ctx, *steps, editor, "the loop range changing", [&transport]
    {
        transport.setLoopRange (kTakeCaseLength / 4, transport.getLoopEnd() == kTakeCaseLength / 2
                                                         ? kTakeCaseLength * 3 / 4 : kTakeCaseLength / 2);
        transport.setLoopEnabled (true);
        return true;
    });
    pushDrawsOn (host, ctx, *steps, editor, "the edit tool changing", [&session]
    {
        session.editMode = session.editMode == EditMode::Range ? EditMode::Grab : EditMode::Range;
        return true;
    });
    pushDrawsOn (host, ctx, *steps, editor, "the tempo changing", [&session]
    {
        session.tempoBpm.store (session.tempoBpm.load() >= 150.0f ? 100.0f : 160.0f);
        return true;
    });
    pushDrawsOn (host, ctx, *steps, editor, "the track freezing", [&track]
    {
        track.frozen.store (! track.frozen.load());
        return true;
    });
    steps->push_back ({ 0, [&track] { track.frozen.store (false); } });
    pushDrawsOn (host, ctx, *steps, editor, "the shell revealing a take",
                 [&host, take = ids->front()] { return host.revealAudioEditorTake (take); });
    pushDrawsOn (host, ctx, *steps, editor, "moving the pointer over it",
                 [&host] { return host.panelInput ("audio-editor", "hover"); }, Cause::input);
    pushDrawsOn (host, ctx, *steps, editor, "a click on the waveform",
                 [&host] { return host.clickAudioEditorSample (kTakeCaseLength / 3); }, Cause::input);
    pushDrawsOn (host, ctx, *steps, editor, "a key passed on by the shell",
                 [&host] { return host.pressPeerKey ("=", '='); }, Cause::input);
    pushDrawsOn (host, ctx, *steps, editor, "resizing the window", [&host]
    {
        const auto current = host.mainWindowSize();
        if (current.size() < 4) return false;
        const int narrower = current[0] - 60;
        return host.resizeMainWindow (narrower >= current[2] ? narrower : current[0] + 60, current[1]);
    }, Cause::input);
    pushStaysStill (host, ctx, *steps, editor, "the audio editor after the changes");
    pushFloor (host, ctx, *steps, editor, "the idle audio editor");
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

std::optional<ScenarioResult> runAudioSettingsOnDemand (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native settings panel");
   #else
    if (! host.modalStackEmpty() || host.audioSettingsOpen())
        return ScenarioResult::skip ("requires no open modal");
    ctx.cleanup ([&host] { host.closeAudioSettings(); host.panelFramesOnDemand (false, true); });
    if (! host.openAudioSettings()) return ScenarioResult::fail ("the settings panel did not open");
    auto& library = ctx.engine().getSfzLibrary();

    const Panels settings { "audio-settings" };
    auto steps = std::make_shared<std::vector<Step>>();
    pushOpened (host, *steps, settings, [&host] { return host.audioSettingsOpen(); }, "the settings panel");
    pushStaysStill (host, ctx, *steps, settings, "the idle settings panel");
    pushDrawsOn (host, ctx, *steps, settings, "moving the pointer over it",
                 [&host] { return host.panelInput ("audio-settings", "hover"); }, Cause::input);
    pushDrawsOn (host, ctx, *steps, settings, "a click on the SFZ Library tab",
                 [&host] { return host.clickAudioSettingsControl ("tab-sfz-library"); }, Cause::input);
    steps->push_back ({ 0, [] {}, [&library] { return ! library.snapshot().busy; },
        "the SFZ library never finished its work", {}, kDrawBoundMs });
    pushStaysStill (host, ctx, *steps, settings, "the idle SFZ Library page");
    pushDrawsOn (host, ctx, *steps, settings, "the SFZ library reading its installed packs",
                 [&library] { return library.requestInstalled(); });
    steps->push_back ({ 0, [] {}, [&library] { return ! library.snapshot().busy; },
        "the SFZ library never finished reading its installed packs", {}, kDrawBoundMs });
    pushStaysStill (host, ctx, *steps, settings, "the settings panel after the changes");
    pushFloor (host, ctx, *steps, settings, "the idle settings panel");
    steps->push_back ({ 0, [&host] { host.closeAudioSettings(); } });
    steps->push_back ({ 0, [] {}, [&host] { return ! host.audioSettingsOpen(); },
        "the settings panel did not close", {}, kDrawBoundMs });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

std::optional<ScenarioResult> runSfzLibraryOnDemand (GuiHost& host, ScenarioContext& ctx)
{
   #if ! (DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_MULTISAMPLE)
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native SFZ Manager");
   #else
    if (! ctx.engine().getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Mixing);
    ctx.cleanup ([&host] { host.closeSfzLibrary (kStripIndex); host.panelFramesOnDemand (false, true); });
    if (! host.openSfzLibrary (kStripIndex)) return ScenarioResult::fail ("the SFZ Manager did not open");
    auto& library = ctx.engine().getSfzLibrary();

    const Panels manager { "sfz-library" };
    auto steps = std::make_shared<std::vector<Step>>();
    pushOpened (host, *steps, manager, [&host] { return host.sfzLibraryOpen (kStripIndex); }, "the SFZ Manager");
    steps->push_back ({ 0, [] {}, [&library] { return ! library.snapshot().busy; },
        "the SFZ library never finished its work", {}, kDrawBoundMs });
    pushStaysStill (host, ctx, *steps, manager, "the idle SFZ Manager");
    pushDrawsOn (host, ctx, *steps, manager, "moving the pointer over it",
                 [&host] { return host.panelInput ("sfz-library", "hover"); }, Cause::input);
    pushDrawsOn (host, ctx, *steps, manager, "the pointer moving onto the Installed tab",
                 [&host] { return host.sfzLibraryPointer (kStripIndex, "installed-tab", 0.5f, false); },
                 Cause::input);
    pushDrawsOn (host, ctx, *steps, manager, "the SFZ library reading its installed packs",
                 [&library] { return library.requestInstalled(); });
    steps->push_back ({ 0, [] {}, [&library] { return ! library.snapshot().busy; },
        "the SFZ library never finished reading its installed packs", {}, kDrawBoundMs });
    pushStaysStill (host, ctx, *steps, manager, "the SFZ Manager after the changes");
    pushFloor (host, ctx, *steps, manager, "the idle SFZ Manager");
    steps->push_back ({ 0, [&host] { host.closeSfzLibrary (kStripIndex); } });
    steps->push_back ({ 0, [] {}, [&host] { return ! host.sfzLibraryOpen (kStripIndex); },
        "the SFZ Manager did not close", {}, kDrawBoundMs });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// The native console at rest, the transport stopped: it draws its safety frame
// and nothing else, and that frame comes no more than once every two seconds, which is
// what holds the idle wake-up ceiling. A value, a name, a meter or the pointer
// draws it at once.
std::optional<ScenarioResult> runNativeConsoleOnDemand (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    auto& track = ctx.session().track (0);
    if (! transport.isStopped() || ! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a stopped transport and no modal");

    keepStage (host, ctx);
    ctx.keep (track.mode);
    ctx.keep (track.automationMode);
    ctx.keep (track.strip.faderDb);
    ctx.keep (track.strip.mute);
    track.automationMode.store ((int) AutomationMode::Off);
    track.strip.mute.store (false);
    ctx.cleanup ([&host, &engine, &transport, &track, regions = track.regions, name = track.name,
                  playhead = transport.getPlayhead()]
    {
        engine.stop();
        track.regions = regions;
        track.name = name;
        engine.getPlaybackEngine().preparePlayback();
        transport.setPlayhead (playhead);
        host.panelFramesOnDemand (false, true);
    });
    const double rate = engine.getTimelineSampleRate();
    const auto length = static_cast<std::int64_t> (rate * 2.0);
    const auto ramp = ctx.tempDir() / "console-ramp.wav";
    if (! ctx.expect (writeRampFixture (ramp, rate, length), "could not write the track's audio"))
        return ctx.verdict();
    const auto fixture = loadMonoFixtureRegion (ctx, ramp, length);
    if (! fixture) return ctx.verdict();
    host.switchToStage (GuiHost::Stage::Mixing);

    const Panels console { "console" };
    auto steps = std::make_shared<std::vector<Step>>();
    pushOpened (host, *steps, console, [&host] { return host.panelShown ("console") == 1; }, "the native console");
    pushStaysStill (host, ctx, *steps, console, "the idle native console");
    pushDrawsOn (host, ctx, *steps, console, "track 1's fader moving", [&track]
    {
        track.strip.faderDb.store (track.strip.faderDb.load() < -3.0f ? 0.0f : -6.0f);
        return true;
    });
    pushDrawsOn (host, ctx, *steps, console, "track 1 being renamed", [&track]
    {
        track.name = track.name == "Bench" ? "Bench 2" : "Bench";
        return true;
    });
    pushDrawsOn (host, ctx, *steps, console, "a signal reaching track 1's meter",
                 [&engine, &transport, &track, region = *fixture]
    {
        track.regions = { region };
        track.mode.store ((int) Track::Mode::Mono);
        transport.setPlayhead (0);
        engine.play();
        return true;
    });
    steps->push_back ({ 500, [&engine] { engine.stop(); } });
    pushDrawsOn (host, ctx, *steps, console, "moving the pointer over the console",
                 [&host] { return host.panelInput ("console", "hover"); }, Cause::input);
    pushStaysStill (host, ctx, *steps, console, "the native console after the changes");
    // A 1 s floor draws at least four times in this window however the first frame lands.
    static constexpr FloorWatch kConsoleFloor { 2000, 4500, true };
    pushFloor (host, ctx, *steps, console, "the idle native console", nullptr, kConsoleFloor);
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar audioEditor { Scenario {
    "gui.idle_audio_editor_draws_on_demand", { "gui", "panel", "editor", "renderer-budget" }, Needs::Engine | Needs::Gui,
    {}, {}, 180000, runAudioEditorOnDemand
} };

const ScenarioRegistrar audioSettings { Scenario {
    "gui.idle_audio_settings_draws_on_demand", { "gui", "panel", "settings" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000, runAudioSettingsOnDemand
} };

const ScenarioRegistrar sfzLibrary { Scenario {
    "gui.idle_sfz_library_draws_on_demand", { "gui", "panel", "sfz" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000, runSfzLibraryOnDemand
} };

const ScenarioRegistrar builtinUnit { Scenario {
    "gui.idle_builtin_unit_draws_on_demand", { "gui", "panel", "strip" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000, [] (GuiHost& host, ScenarioContext& ctx) { return runBuiltinOnDemand (host, ctx, false); }
} };

const ScenarioRegistrar builtinLane { Scenario {
    "gui.idle_builtin_lane_draws_on_demand", { "gui", "panel", "aux" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000, [] (GuiHost& host, ScenarioContext& ctx) { return runBuiltinOnDemand (host, ctx, true); }
} };

const ScenarioRegistrar startupDialog { Scenario {
    "gui.idle_startup_draws_on_demand", { "gui", "panel", "startup" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000, runStartupOnDemand
} };

const ScenarioRegistrar miniTimeline { Scenario {
    "gui.idle_mini_timeline_draws_on_demand", { "gui", "panel" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMiniTimelineOnDemand (host, ctx); }
} };

const ScenarioRegistrar masteringPanels { Scenario {
    "gui.idle_mastering_panels_draw_on_demand", { "gui", "panel", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringPanelsOnDemand (host, ctx); }
} };

const ScenarioRegistrar virtualKeyboard { Scenario {
    "gui.idle_virtual_keyboard_draws_on_demand", { "gui", "panel" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runVirtualKeyboardOnDemand (host, ctx); }
} };

const ScenarioRegistrar pianoRoll { Scenario {
    "gui.idle_piano_roll_draws_on_demand", { "gui", "panel", "piano" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runPianoRollOnDemand (host, ctx); }
} };

const ScenarioRegistrar nativeConsole { Scenario {
    "gui.idle_native_console_draws_on_demand", { "gui", "panel", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 90000, runNativeConsoleOnDemand
} };
} // namespace
} // namespace duskstudio::scenario::gui
