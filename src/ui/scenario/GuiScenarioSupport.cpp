#include "GuiScenarioSupport.h"
#include "../WheelScroll.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "../imgui/DuskPanelWindow.h"
#endif
#include "../../foundation/Fs.h"
#include "../../foundation/Json.h"
#include "../../engine/audiofile/FileWriter.h"
#include "../../session/SessionSerializer.h"
#include "../../session/TakeComp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace duskstudio::scenario::gui
{
float notch (float n) { return n * wheel::profile().lineNotchDelta; }

namespace
{
using Milliseconds = std::chrono::duration<double, std::milli>;

// Runs `next` once the app has had `wait` to act in. One long frame or a panel being
// made can hold the message thread for all of a wait, and what the next step looks at
// has then had no turn, so a stretch without one counts kLongestTurn at most.
void afterTurns (ScenarioContext& ctx, Milliseconds wait, std::function<void()> next)
{
    static constexpr Milliseconds kTurn { 20.0 };
    static constexpr Milliseconds kLongestTurn { 50.0 };
    const auto asked = std::chrono::steady_clock::now();
    ctx.later ((int) std::ceil (std::min (wait, kTurn).count()), [&ctx, wait, asked, next = std::move (next)]() mutable
    {
        const auto left = wait - std::min<Milliseconds> (std::chrono::steady_clock::now() - asked, kLongestTurn);
        if (left.count() <= 0.0) next();
        else afterTurns (ctx, left, std::move (next));
    });
}
} // namespace

void runSteps (ScenarioContext& ctx, std::shared_ptr<std::vector<Step>> steps,
               std::function<void()> onDone)
{
    // The pending timer holds the runner and the runner holds itself weakly, so
    // it lives exactly as long as it has a step left.
    auto runFrom = std::make_shared<std::function<void (std::size_t)>>();
    std::weak_ptr<std::function<void (std::size_t)>> weakRunner = runFrom;

    *runFrom = [&ctx, steps, weakRunner, onDone] (std::size_t index)
    {
        if (ctx.isComplete()) return;

        if (index >= steps->size())
        {
            onDone();
            return;
        }

        auto runner = weakRunner.lock();
        using Clock = std::chrono::steady_clock;
        const auto runThenNext = [&ctx, steps, runner, index]
        {
            (*steps)[index].run();

            const auto next = index + 1;
            const int delay = next < steps->size() ? (*steps)[next].delayMs : 0;
            const auto deadline = Clock::now() + std::chrono::milliseconds (kSettleBoundMs);
            auto settle = std::make_shared<std::function<void()>>();
            std::weak_ptr<std::function<void()>> weakSettle = settle;
            *settle = [&ctx, runner, index, next, delay, deadline, weakSettle]
            {
                if (panelInputSeen())
                {
                    if (runner != nullptr)
                        afterTurns (ctx, Milliseconds (delay), [runner, next] { (*runner) (next); });
                    return;
                }
                if (Clock::now() >= deadline)
                {
                    ctx.expect (false, "a panel had not drawn the input step " + std::to_string (index)
                                           + " sent it after " + std::to_string (kSettleBoundMs) + " ms");
                    ctx.complete (ctx.verdict());
                    return;
                }
                if (auto again = weakSettle.lock())
                    ctx.later (kUntilPollMs, [again] { (*again)(); });
            };
            (*settle)();
        };

        const auto& step = (*steps)[index];
        if (! step.until)
        {
            runThenNext();
            return;
        }

        // Wall-clock bounds, as in ScenarioContext::waitUntil. A timeout goes
        // through expect so an earlier broken expectation stays the verdict.
        const auto started = Clock::now();
        const auto deadline = started + std::chrono::milliseconds (step.boundMs);
        const auto retryAt = started + std::chrono::milliseconds (kRetryAfterMs);
        auto retried = std::make_shared<bool> (false);
        auto poll = std::make_shared<std::function<void()>>();
        std::weak_ptr<std::function<void()>> weakPoll = poll;
        *poll = [&ctx, steps, index, deadline, retryAt, retried, runThenNext, weakPoll]
        {
            const auto& waiting = (*steps)[index];
            if (waiting.until())
            {
                runThenNext();
                return;
            }
            const auto now = Clock::now();
            if (now >= deadline)
            {
                ctx.expect (false, waiting.timeout.empty() ? "step " + std::to_string (index) + " timed out"
                                                           : waiting.timeout);
                ctx.complete (ctx.verdict());
                return;
            }
            if (waiting.retry && ! *retried && now >= retryAt)
            {
                *retried = true;
                const auto late = "step " + std::to_string (index) + " was still waiting after "
                                + std::to_string (kRetryAfterMs) + " ms and ran its retry";
                ctx.note (late);
                std::fprintf (stderr, "[Dusk Studio/scenario] %s\n", late.c_str());
                waiting.retry();
            }
            if (auto next = weakPoll.lock())
                ctx.later (kUntilPollMs, [next] { (*next)(); });
        };
        (*poll)();
    };

    afterTurns (ctx, Milliseconds (steps->empty() ? 0 : steps->front().delayMs), [runFrom] { (*runFrom) (0); });
}

std::optional<std::string> activePanelInputText (const std::string& panel)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (const auto* window = imgui::DuskPanelWindow::openForScenario (panel))
        return window->activeInputTextForScenario();
   #else
    (void) panel;
   #endif
    return std::nullopt;
}

void appendPanelTextCommit (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps,
                            const std::string& panel, const std::string& text)
{
    steps.push_back ({ 0, [&host, &ctx, panel, text]
    { ctx.expect (host.panelType (panel, text), "the " + panel + " took no typing"); },
                       [panel] { return activePanelInputText (panel).has_value(); },
                       "the " + panel + " field did not take focus" });
    steps.push_back ({ 0, [&host, &ctx, panel]
    { ctx.expect (host.panelInput (panel, "return"), "the " + panel + " took no Return"); },
                       [panel, text] { return activePanelInputText (panel) == text; },
                       "the " + panel + " field did not receive '" + text + "'" });
}

void keepFullscreenMode (GuiHost& host, ScenarioContext& ctx)
{
    const bool wasFullScreen = host.fullScreen();
    ctx.cleanupOnceSettled ([&host, wasFullScreen] { return host.fullScreen() == wasFullScreen; }, 3000,
                           "the window's full screen mode was not restored");
    ctx.cleanup ([&host, wasFullScreen]
    {
        if (host.fullScreen() != wasFullScreen) host.pressKey ("F11");
    });
}

bool goFullScreen (GuiHost& host)
{
    static std::chrono::steady_clock::time_point asked {};
    if (host.fullScreen()) return true;
    const auto now = std::chrono::steady_clock::now();
    if (now - asked >= std::chrono::seconds (2))
    {
        asked = now;
        host.pressKey ("F11");
    }
    return false;
}

std::optional<ScenarioResult> prepareFullConsole (GuiHost& host, ScenarioContext& ctx)
{
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");
    keepStage (host, ctx);
    const bool timeline = host.setTimelineShown (false);
    ctx.cleanup ([&host, size, timeline, tapeTrack = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip()]
    {
        host.restoreTrackFocus (tapeTrack, focused);
        host.setTimelineShown (timeline);
        host.resizeMainWindow (size[0], size[1]);
    });
    host.switchToStage (GuiHost::Stage::Mixing);
    // Only the external pointer driver needs full-screen alignment. A desktop
    // transition can outlast the first console frame on macOS.
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") != nullptr)
    {
        keepFullscreenMode (host, ctx);
        goFullScreen (host);
    }
    else if (! host.fullScreen() && ! host.resizeMainWindow (1600, 1120))
        return ScenarioResult::fail ("could not size the window for full strips");
    return std::nullopt;
}

bool fullConsoleDrawn (GuiHost& host)
{
    return (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr || goFullScreen (host))
        && host.timelineViewMatches (false) && ! host.stripCompact (0)
        && host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0;
}

bool topmostOrUnknown (GuiHost& host, const std::string& panel)
{
    if (host.nativeWaylandWindow()) return true;
    const int answer = host.panelTopmostAtCentre (panel);
    return answer == 1 || answer == -2;
}

void dismissAlert (GuiHost& host)
{
    if (! host.modalStackEmpty()) host.closeTopModal();
}

GuiHost::Stage guiStage (AudioEngine::Stage stage)
{
    switch (stage)
    {
        case AudioEngine::Stage::Mixing:    return GuiHost::Stage::Mixing;
        case AudioEngine::Stage::Aux:       return GuiHost::Stage::Aux;
        case AudioEngine::Stage::Mastering: return GuiHost::Stage::Mastering;
        case AudioEngine::Stage::Recording: break;
    }
    return GuiHost::Stage::Recording;
}

void keepStage (GuiHost& host, ScenarioContext& ctx)
{
    ctx.cleanup ([&host, stage = guiStage (ctx.engine().getStage())] { host.switchToStage (stage); });
}

void keepCarriedInsert (ScenarioContext& ctx, Track& track)
{
    ctx.cleanup ([&track, unit = track.builtinUnitId, unitState = track.builtinStateBase64,
                  descriptor = track.pluginDescriptor, legacy = track.pluginLegacyDescriptionXml,
                  pluginState = track.pluginStateBase64]
    {
        track.builtinUnitId = unit;
        track.builtinStateBase64 = unitState;
        track.pluginDescriptor = descriptor;
        track.pluginLegacyDescriptionXml = legacy;
        track.pluginStateBase64 = pluginState;
    });
}

void keepCarriedInsert (ScenarioContext& ctx, AuxLane& lane, int slot)
{
    const auto at = (std::size_t) slot;
    ctx.cleanup ([&lane, at, unit = lane.builtinUnitId[at], unitState = lane.builtinStateBase64[at],
                  descriptor = lane.pluginDescriptor[at], legacy = lane.pluginLegacyDescriptionXml[at],
                  pluginState = lane.pluginStateBase64[at]]
    {
        lane.builtinUnitId[at] = unit;
        lane.builtinStateBase64[at] = unitState;
        lane.pluginDescriptor[at] = descriptor;
        lane.pluginLegacyDescriptionXml[at] = legacy;
        lane.pluginStateBase64[at] = pluginState;
    });
}

void drainModals (GuiHost& host)
{
    for (int guard = 0; guard < 32 && ! host.modalStackEmpty(); ++guard) host.closeTopModal();
}

void reopenSavedSession (GuiHost& host, const std::filesystem::path& sessionJson)
{
    host.openSession (sessionJson);
    host.answerRecovery (GuiHost::Recovery::LoadSaved);
}

std::string fileBytes (const std::filesystem::path& path)
{
    return dusk::fs::loadFileAsString (path);
}

std::string commandChord (char letter)
{
   #if defined (__APPLE__)
    return std::string ("command + ") + letter;
   #else
    return std::string ("ctrl + ") + letter;
   #endif
}

void typeReplacing (GuiHost& host, const std::string& text)
{
    host.pressPeerKey (commandChord ('A'), 'a');
    for (const char ch : text)
        host.pressPeerKey (ch == ' ' ? "Space" : std::string (1, ch), ch);
}

void pushFileMenuSteps (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps,
                        const std::string& item)
{
    steps.push_back ({ 100, [&host, &ctx] { ctx.expect (host.clickFileMenu(), "the File menu is unavailable"); },
                       [&host] { return host.modalStackEmpty(); },
                       "a modal was still up when the File menu was wanted" });
    // The second click goes out only while no menu is up, so it lands on the
    // menu bar exactly where the first one did.
    steps.push_back ({ 0, [&host, &ctx, item]
                       { ctx.expect (host.clickContextMenuItem (item), "the File menu has no " + item); },
                       [&host] { return ! host.contextMenuItems().empty(); },
                       "the File menu did not open",
                       [&host] { host.clickFileMenu(); } });
}

void pushSaveAsSteps (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps,
                      const std::filesystem::path& target, std::function<void()> beforeSave)
{
    const auto browserUp = [&host] { return host.modalText().rfind ("Save session as...", 0) == 0; };
    pushFileMenuSteps (host, ctx, steps, "Save as...");
    steps.push_back ({ 0, [&host, &ctx, target, beforeSave]
    {
        if (! ctx.expect (host.focusFileName(), "the Save As browser has no name field")) return;
        typeReplacing (host, target.string());
        if (beforeSave) beforeSave();
        ctx.expect (host.clickModalButton ("Save"), "the Save As browser has no Save button");
    },
    [&host, browserUp] { return browserUp() && ! host.fileBrowserFolder().empty(); },
    "File > Save as... did not show the Save As folder",
    [&host]
    {
        if (! host.contextMenuItems().empty()) host.clickContextMenuItem ("Save as...");
    } });
    // No second press: the Save button acts in the press itself, and one that
    // went out after a failed name entry would save under the default name.
    steps.push_back ({ 0, [] {}, [browserUp] { return ! browserUp(); },
                       "the Save As browser did not take the name it was given" });
}

void pushCancelledMixdownCloseSteps (GuiHost& host, std::vector<Step>& steps, bool closeOptional)
{
    steps.push_back ({ 0, [] {}, [&host] { return ! host.mixdownRunning(); }, "the mixdown did not cancel" });
    steps.push_back ({ 0, [] {},
                       [&host, closeOptional]
                       { return (closeOptional && host.modalStackEmpty()) || host.clickModalButton ("Close"); },
                       "the cancelled mixdown did not offer Close" });
    steps.push_back ({ 0, [] {}, [&host] { return host.modalStackEmpty(); },
                       "the cancelled mixdown left its modal open" });
}

std::string keyCodeDescription (char glyph)
{
    constexpr char digits[] = "0123456789abcdef";
    return std::string ("#") + digits[(glyph >> 4) & 0xf] + digits[glyph & 0xf];
}

char controlCharacter (char letter) { return (char) (letter - 'a' + 1); }

StripHandle* readyStrip (GuiHost& host, ScenarioContext& ctx)
{
    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Mixing);
    auto* strip = host.strip (kStripIndex);
    if (strip == nullptr) return nullptr;
    strip->closeEditor();
    strip->unloadNativePlugins();
    strip->refreshInsertButton();
    return strip;
}

bool panelReadable (GuiHost& host)
{
   #if defined (__linux__)
    return ! host.nativeWaylandWindow();
   #else
    (void) host;
    return false;
   #endif
}

const unsigned char* Capture::pixel (int x, int y) const
{
    if (x < 0 || y < 0 || x >= width || y >= height) return nullptr;
    return &rgb[(static_cast<std::size_t> (y) * static_cast<std::size_t> (width) + static_cast<std::size_t> (x)) * 3u];
}

double Capture::meanLuma (int x, int y, int w, int h) const
{
    double sum = 0.0;
    int count = 0;
    for (int row = y; row < y + h; ++row)
        for (int column = x; column < x + w; ++column)
            if (const auto* at = pixel (column, row))
            {
                sum += 0.299 * at[0] + 0.587 * at[1] + 0.114 * at[2];
                ++count;
            }
    return count > 0 ? sum / count : -1.0;
}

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

void keepCapture (const std::filesystem::path& ppm)
{
    const auto* destination = std::getenv ("DUSKSTUDIO_SCENARIO_CAPTURE_DIR");
    if (destination == nullptr || *destination == '\0') return;
    const auto directory = std::filesystem::u8path (destination);
    std::error_code error;
    std::filesystem::create_directories (directory, error);
    std::filesystem::copy_file (ppm, directory / ppm.filename(), std::filesystem::copy_options::overwrite_existing, error);
}

void expectNamesReadable (GuiHost& host, ScenarioContext& ctx, const std::string& panel,
                          int characters, const std::string& capture)
{
    const auto names = host.panelNameGlyphs (panel);
    if (! ctx.expect (names[0] >= 0, "the " + panel + " panel is not open")) return;
    ctx.expect (names[0] >= characters, "the " + panel + " panel drew " + std::to_string (names[0])
                                            + " characters of names, not the " + std::to_string (characters) + " it shows");
    ctx.expect (names[1] == 0, "the " + panel + " panel drew " + std::to_string (names[1]) + " of "
                                   + std::to_string (names[0]) + " name characters without a glyph");

   #if defined (__linux__)
    const auto* destination = std::getenv ("DUSKSTUDIO_SCENARIO_CAPTURE_DIR");
    if (destination == nullptr || *destination == '\0') return;
    const auto directory = std::filesystem::u8path (destination);
    std::error_code error;
    std::filesystem::create_directories (directory, error);
    if (! ctx.expect (! error, "could not create the scenario capture directory: " + error.message())) return;
    ctx.expect (host.capturePanel (panel, directory / capture), "could not capture the " + panel + " panel");
   #else
    (void) capture;
   #endif
}

std::optional<ScenarioResult> beginTakeCase (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save session");
    ctx.cleanup ([&host, &engine, &session, originalDir, restore]
    {
        drainModals (host);
        host.closeAudioEditor();
        engine.clearTakeAudition();
        host.openSession (restore);
        applySessionDirectory (session, originalDir);
    });
    auto& track = session.track (0);
    track.frozen.store (false);
    track.regions.clear();
    track.takes.clear();
    engine.getUndoManager().clearUndoHistory();
    return std::nullopt;
}

std::optional<TakeId> addLevelTake (ScenarioContext& ctx, Track& track, const std::string& name,
                                    std::int64_t start, std::int64_t length, float level)
{
    AudioTake take;
    take.id = ctx.session().allocateTakeId();
    const auto path = ctx.tempDir() / ("take-" + std::to_string (take.id) + ".wav");
    dusk::audio::WriteSpec spec;
    spec.sampleRate = 48000;
    spec.numChannels = 1;
    auto writer = dusk::audio::FileWriter::create (path, spec);
    const std::vector<float> signal ((std::size_t) length, level);
    const float* channels[] = { signal.data() };
    if (! writer || ! writer->write (channels, 1, length) || ! writer->flush())
        return std::nullopt;
    take.name = name;
    take.file = decltype (take.file) (path.string());
    take.timelineStart = start;
    take.lengthInSamples = length;
    track.takes.push_back (take);
    return take.id;
}

std::optional<std::vector<TakeId>> addLevelTakes (ScenarioContext& ctx, Track& track, int count)
{
    std::vector<TakeId> ids;
    for (int pass = 0; pass < count; ++pass)
    {
        const auto id = addLevelTake (ctx, track, "Take " + std::to_string (pass + 1), 0, kTakeCaseLength,
                                      0.2f + 0.2f * (float) pass);
        if (! id) return std::nullopt;
        ids.push_back (*id);
    }
    return ids;
}

std::string takeControl (const char* kind, TakeId take)
{
    return std::string ("take-") + kind + ":" + std::to_string (take);
}

bool sameRegions (const std::vector<AudioRegion>& a, const std::vector<AudioRegion>& b)
{
    return std::equal (a.begin(), a.end(), b.begin(), b.end(), [] (const AudioRegion& x, const AudioRegion& y)
    {
        return x.takeId == y.takeId && x.timelineStart == y.timelineStart
            && x.lengthInSamples == y.lengthInSamples && x.sourceOffset == y.sourceOffset;
    });
}

std::string undoDescription (AudioEngine& engine)
{
    auto& undo = engine.getUndoManager();
    return undo.getUndoDescription();
}

std::optional<TakeId> landTake (ScenarioContext& ctx, Track& track, std::int64_t start, std::int64_t length,
                                bool announced)
{
    auto& engine = ctx.engine();
    if (announced && engine.onBeforeRecordCommit)
        engine.onBeforeRecordCommit (1u);
    const auto id = addLevelTake (ctx, track, "Take 2", start, length, kShortTakeLevel);
    if (id)
        promoteTakeRange (ctx.session(), track, track.takes.back(), start, start + length);
    return id;
}

bool nearly (float a, float b) { return std::abs (a - b) < 1.0e-4f; }

float savedFaderOf (const std::filesystem::path& sessionJson)
{
    Session probe;
    if (! SessionSerializer::load (probe, sessionJson)) return 1000.0f;
    return probe.track (0).strip.faderDb.load (std::memory_order_relaxed);
}

bool expectBrowserInHome (GuiHost& host, ScenarioContext& ctx, const std::string& what)
{
    const auto isInside = [] (const std::filesystem::path& folder, const std::filesystem::path& root)
    {
        const auto relative = folder.lexically_relative (root);
        return ! root.empty() && ! relative.empty() && *relative.begin() != "..";
    };
   #if defined (_WIN32)
    const wchar_t* variable = ::_wgetenv (L"USERPROFILE");
    const auto home = std::filesystem::path (variable != nullptr ? variable : L"").lexically_normal();
   #else
    const char* variable = std::getenv ("HOME");
    const auto home = std::filesystem::u8path (variable != nullptr ? variable : "").lexically_normal();
   #endif
    const auto folder = host.fileBrowserFolder().lexically_normal();
    // A redirected Documents folder (another drive on Windows) is the user's
    // real one, and the browsers that start there are right to.
    const auto documents = dusk::fs::userDocumentsDir().lexically_normal();
    const bool inside = ! folder.empty()
                        && (isInside (folder, home)
                            || (! isInside (documents, home) && isInside (folder, documents)));
    return ctx.expect (inside, what + " opened at '" + folder.u8string() + "', outside HOME " + home.u8string());
}

bool writeRampFixture (const std::filesystem::path& path, double sampleRate, std::int64_t frames)
{
    auto writer = dusk::audio::FileWriter::create (path, { sampleRate, 1, 24 });
    if (writer == nullptr) return false;
    std::vector<float> ramp (static_cast<std::size_t> (frames));
    for (std::size_t i = 0; i < ramp.size(); ++i)
        ramp[i] = -0.5f + static_cast<float> (i) / static_cast<float> (ramp.size());
    const float* channels[] { ramp.data() };
    return writer->write (channels, 1, frames) && writer->flush();
}

std::optional<AudioRegion> loadMonoFixtureRegion (ScenarioContext& ctx,
                                                  const std::filesystem::path& audio,
                                                  std::int64_t frames)
{
    using dusk::json::Json;
    const Json region { { "file", audio.u8string() }, { "length", frames }, { "num_channels", 1 } };
    const Json track { { "regions", Json::array ({ region }) } };
    const Json fixture { { "tracks", Json::array ({ track }) } };
    const auto path = ctx.tempDir() / "audio-region.json";
    if (! ctx.expect (dusk::fs::writeStringToFile (path, fixture.dump()), "could not write the audio region fixture"))
        return std::nullopt;

    auto session = std::make_unique<Session>();
    auto& regions = session->track (0).regions;
    if (! ctx.expect (SessionSerializer::load (*session, path) && regions.size() == 1
                      && regions.front().lengthInSamples == frames && regions.front().filePath() == audio,
                      "could not load the audio region fixture")) return std::nullopt;
    return std::move (regions.front());
}

std::optional<ScenarioResult> seedTapeRegion (GuiHost& host, ScenarioContext& ctx, AudioRegion& region)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& transport = engine.getTransport();
    if (! transport.isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save the initial session");
    const bool expanded = host.timelineViewMatches (true);
    ctx.cleanup (host.preserveKeyboardFocus());
    ctx.cleanup ([&host, &ctx, &session, &transport, originalDir, restore, expanded, view = host.tapeView(),
                  loopStart = transport.getLoopStart(), loopEnd = transport.getLoopEnd(),
                  looping = transport.isLoopEnabled(), playhead = transport.getPlayhead()]
    {
        drainModals (host);
        host.openSession (restore);
        applySessionDirectory (session, originalDir);
        transport.setLoopRange (loopStart, loopEnd);
        transport.setLoopEnabled (looping);
        transport.locate (playhead);
        ctx.engine().getUndoManager().clearUndoHistory();
        if (! host.timelineViewMatches (expanded)) host.pressKey ("T", 't');
        host.restoreTapeView (view);
    });
    // Its own folder: autosave writes there, and an autosave newer than
    // restore.json would turn the cleanup's reload into a recovery prompt.
    const auto folder = ctx.tempDir() / "session";
    std::error_code error;
    if (! std::filesystem::create_directories (folder, error) && error)
        return ScenarioResult::fail ("could not create the session folder");
    applySessionDirectory (session, folder);
    session.snapToGrid = false;
    session.getMarkers().clear();
    auto& track = session.track (0);
    track.mode.store ((int) Track::Mode::Mono);
    track.frozen.store (false);
    const double rate = engine.getCurrentSampleRate();
    const auto beat = static_cast<std::int64_t> (std::llround (rate / 2.0));
    region = {};
    region.timelineStart = beat * 4;
    region.sourceOffset = beat;
    region.lengthInSamples = beat * 4;
    const auto source = folder / "Ramp.wav";
    if (! writeRampFixture (source, rate, region.lengthInSamples * 2))
        return ScenarioResult::fail ("could not write the region fixture");
    region.file = decltype (region.file) (source.u8string().c_str());
    track.regions = { region };
    engine.getUndoManager().clearUndoHistory();
    if (! expanded) host.pressKey ("T", 't');
    host.pressKey ("0", '0');
    return std::nullopt;
}

bool writeBytes (const std::filesystem::path& path, std::size_t size, char fill)
{
    std::ofstream out (path, std::ios::binary);
    const std::string bytes (size, fill);
    out.write (bytes.data(), (std::streamsize) bytes.size());
    return static_cast<bool> (out);
}

std::string joinedLines (const std::vector<std::string>& lines)
{
    std::string text;
    for (const auto& line : lines) text += (text.empty() ? "" : " | ") + line;
    return text;
}
} // namespace duskstudio::scenario::gui

namespace duskstudio::scenario::gui
{
int openHandlesInProcess (const std::filesystem::path& file)
{
    int handles = 0;
   #if defined (__linux__)
    std::error_code ec;
    const auto target = std::filesystem::weakly_canonical (file, ec);
    if (ec) return 0;
    for (const auto& entry : std::filesystem::directory_iterator ("/proc/self/fd", ec))
    {
        std::error_code linkEc;
        if (std::filesystem::read_symlink (entry.path(), linkEc) == target && ! linkEc)
            ++handles;
    }
   #else
    (void) file;
   #endif
    return handles;
}

void requestRealInput (const std::string& kind, const std::vector<int>& at, const std::string& what)
{
    if (at.size() >= 2)
        std::fprintf (stderr, "[real-input] %s %d %d %s\n", kind.c_str(), at[0], at[1], what.c_str());
    else
        std::fprintf (stderr, "[real-input] %s %s\n", kind.c_str(), what.c_str());
    std::fflush (stderr);
}

void pushRealPointerAlignment (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps,
                               std::function<std::vector<int>()> aimAt, int boundMs)
{
    using Clock = std::chrono::steady_clock;
    struct Landing
    {
        std::vector<int> before, probe, after;
        Clock::time_point since;
        bool shifted = false;
    };
    auto aim = std::make_shared<std::vector<int>>();
    auto landing = std::make_shared<Landing>();
    auto attempt = std::make_shared<int> (0);
    // The window says it is full screen as soon as it asks the window manager, and
    // under load the new geometry can land after that, moving everything aimed at.
    struct Held
    {
        std::vector<int> bounds, aim;
        Clock::time_point since;
    };
    auto held = std::make_shared<Held>();
    steps.push_back ({ 0, [] {}, [&host, aimAt, held]
    {
        static constexpr auto kStill = std::chrono::milliseconds (1000);
        const auto bounds = host.mainWindowBounds();
        const auto at = aimAt();
        const auto now = Clock::now();
        if (bounds.size() < 4 || at.size() < 2) return false;
        if (bounds != held->bounds || at != held->aim)
        {
            *held = { bounds, at, now };
            return false;
        }
        return now - held->since >= kStill;
    }, "the window never held still to aim at", {}, boundMs });
    const auto probe = [&host, &ctx, aimAt, aim, landing, attempt]
    {
        const auto bounds = host.mainWindowBounds();
        *aim = aimAt();
        *landing = {};
        if (! ctx.expect (bounds.size() >= 4 && aim->size() >= 2, "the window or the place to aim at has no place"))
            return;
        landing->before = host.pointerInMainWindow();
        landing->probe = *aim;
        // A previous case can leave the pointer exactly where this one aims, and an attempt
        // where the next would land, so each one after the first aims beside the last.
        if (*attempt > 0 || landing->probe == landing->before)
            landing->probe[0] += ((*aim)[0] < bounds[2] / 2 ? 8 : -8) * (1 + *attempt % 2);
        ++*attempt;
        std::fprintf (stderr, "[real-input] window %d %d %d %d\n[real-input] move %d %d\n", bounds[0], bounds[1],
                      bounds[2], bounds[3], landing->probe[0], landing->probe[1]);
        std::fflush (stderr);
    };
    const auto landed = [&host, landing]
    {
        const auto seen = host.pointerInMainWindow();
        const auto now = Clock::now();
        if (landing->probe.empty() || seen.size() < 2 || (landing->after.empty() && seen == landing->before)) return false;
        if (seen != landing->after)
        {
            landing->after = seen;
            landing->since = now;
            return false;
        }
        return now - landing->since >= std::chrono::milliseconds (300);
    };
    const auto shift = [aim, landing]
    {
        std::fprintf (stderr, "[real-input] shift %d %d\n[real-input] move %d %d\n", landing->after[0] - landing->probe[0],
                      landing->after[1] - landing->probe[1], (*aim)[0], (*aim)[1]);
        std::fflush (stderr);
        landing->shifted = true;
        landing->since = Clock::now();
    };
    steps.push_back ({ 300, probe });
    steps.push_back ({ 0, shift, landed, "the driver's first move never reached the window", {}, boundMs });
    // The driver's pointer glides, and a compositor that stalls under load can hold it
    // on the way for longer than a landing is watched. A shift measured there misses the
    // aim for good, so the line-up starts over.
    steps.push_back ({ 300, [] {}, [&host, aim, landing, probe, landed, shift]
    {
        static constexpr auto kArrival = std::chrono::milliseconds (3000);
        if (! landing->shifted)
        {
            if (landed()) shift();
            return false;
        }
        const auto seen = host.pointerInMainWindow();
        if (seen.size() >= 2 && std::abs (seen[0] - (*aim)[0]) <= 1 && std::abs (seen[1] - (*aim)[1]) <= 1)
            return true;
        if (Clock::now() - landing->since >= kArrival) probe();
        return false;
    }, "the driver's pointer could not be lined up with the window", {}, boundMs });
}

static bool panelTakesText()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return imgui::DuskPanelWindow::takesTextForScenario();
   #else
    return true;
   #endif
}

void pushRealInput (ScenarioContext& ctx, std::vector<Step>& steps, const std::string& kind,
                    std::function<std::vector<int>()> where, const std::string& what,
                    std::function<bool()> done, int boundMs)
{
    const auto ask = [&ctx, kind, where, what]
    {
        const auto at = where ? where() : std::vector<int> {};
        if (ctx.expect (! where || at.size() >= 2, "nothing to aim at to " + what))
            requestRealInput (kind, at, what);
    };
    Step input { 300, ask };
    if (kind == "type")
    {
        input.until = panelTakesText;
        input.timeout = "no field took the keyboard to type " + what;
        input.boundMs = boundMs;
    }
    steps.push_back (std::move (input));
    // Dear ImGui times a double-click by its frames, so one slow frame between the two
    // presses makes them two clicks.
    steps.push_back ({ 0, [] {}, std::move (done), "the real input to " + what + " did not take",
                       kind == "dclick" ? std::function<void()> (ask) : nullptr, boundMs });
}
} // namespace duskstudio::scenario::gui
