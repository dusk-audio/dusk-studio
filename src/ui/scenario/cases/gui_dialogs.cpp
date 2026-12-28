#include "../GuiScenarioSupport.h"
#include "../../HardwareInsertModel.h"
#include "../../../dsp/AuxLaneStrip.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../engine/builtin/BuiltinRegistry.h"
#include "../../../foundation/Fs.h"
#include "../../../session/FreezeFiles.h"
#include "../../../session/SessionSerializer.h"
#include "../../PluginPickerModel.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
// The strip dialogs worked with real pointer and keyboard input, which reaches their
// native views the way the user's does rather than straight into the widget. The
// input settings: the I/O button opens them, a press on Mode opens its list and a
// press on Stereo picks it, the dialog growing an Input R row; Input R's list picks
// None; Tab, Return, Down and Return pick MIDI from the keyboard and the activity lamp
// shows; a press in the dialog outside its rows closes an open list and leaves the
// dialog up, and a press on the row whose list is open closes that list for good;
// Escape closes the dialog. Runs only with a driver sending the input, which
// DUSKSTUDIO_REAL_INPUT_DRIVER names: "x11" or "wayland".
std::optional<ScenarioResult> runDialogRealPicks (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    auto& transport = ctx.engine().getTransport();
    if (! host.modalStackEmpty() || transport.isPlaying() || transport.isRecording())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    auto* strip = host.strip (0);
    if (strip == nullptr) return ScenarioResult::fail ("the first strip is unavailable");
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");

    auto& track = ctx.session().track (0);
    ctx.keep (track.inputSource);
    ctx.keep (track.inputSourceR);
    ctx.keep (track.midiChannel);
    ctx.cleanup (host.preserveKeyboardFocus());
    keepStage (host, ctx);
    ctx.cleanup ([&host, strip, size, mode = track.mode.load()]
    {
        drainModals (host);
        strip->restoreTrackMode (mode);
        if (host.fullScreen()) host.pressKey ("F11");
        host.resizeMainWindow (size[0], size[1]);
    });
    if (track.frozen.load()) return ScenarioResult::skip ("requires an unfrozen first track");
    strip->restoreTrackMode ((int) Track::Mode::Mono);
    track.inputSource.store (-2);
    track.inputSourceR.store (-2);
    host.switchToStage (GuiHost::Stage::Recording);
    goFullScreen (host);

    static constexpr int kBoundMs = 30000;
    auto steps = std::make_shared<std::vector<Step>>();
    const auto input = [&ctx, steps] (std::string kind, std::function<std::vector<int>()> where,
                                      std::string what, std::function<bool()> done)
    { pushRealInput (ctx, *steps, kind, std::move (where), what, std::move (done), kBoundMs); };
    const auto send = [steps] (std::string kind, std::string what)
    { steps->push_back ({ 300, [kind, what] { requestRealInput (kind, {}, what); } }); };
    const auto io = [&host] (std::string control) { return [&host, control] { return host.ioControlPoint (0, control); }; };
    const auto row = [&host] (std::string text) { return [&host, text] { return host.contextMenuItemPoint (text); }; };
    const auto dialogUp = [&host, strip] { return strip->inputSettingsOpen() && ! host.ioControlPoint (0, "mode").empty(); };
    const auto listUp = [&host] (std::string first)
    {
        return [&host, first]
        {
            const auto items = host.contextMenuItems();
            return host.contextMenuNative() && host.modalCount() == 2 && ! items.empty() && items.front() == first;
        };
    };
    const auto listClosed = [&host, dialogUp] { return host.modalCount() == 1 && dialogUp(); };

    steps->push_back ({ 0, [] {}, [&host] { return goFullScreen (host) && ! host.ioControlPoint (0, "button").empty(); },
                        "the window did not go full screen with the I/O button on screen", {}, kBoundMs });
    // Under native Wayland the shell window never sees the pointer over the console's
    // child, where the I/O button is, so the driver lines up on the transport row.
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);

    input ("click", io ("button"), "press the I/O button", dialogUp);
    input ("click", io ("mode"), "open the Mode list", listUp ("Mono"));
    input ("click", row ("Stereo"), "pick Stereo", [&track, &host, listClosed]
    {
        return track.mode.load() == (int) Track::Mode::Stereo && listClosed() && ! host.ioControlPoint (0, "input_r").empty();
    });
    input ("click", io ("input_r"), "open the Input R list", listUp ("In 2 (follow)"));
    input ("click", row ("None"), "pick None for Input R",
           [&track, listClosed] { return track.inputSourceR.load() == -1 && listClosed(); });

    send ("key", "Tab");
    input ("key", {}, "Return", listUp ("Mono"));
    for (const auto* key : { "Down", "Down", "Down" })
        send ("key", key);
    input ("key", {}, "Return", [&track, strip, listClosed]
    {
        return track.mode.load() == (int) Track::Mode::Midi && listClosed() && strip->midiActivityVisible();
    });

    input ("click", io ("channel"), "open the Channel list", listUp ("Omni"));
    input ("click", io ("title"), "press the dialog's title", listClosed);
    steps->push_back ({ 300, [&ctx, &track]
    {
        ctx.expect (track.midiChannel.load() == 0,
                    "closing the Channel list changed the channel to " + std::to_string (track.midiChannel.load()));
    } });
    input ("click", io ("channel"), "open the Channel list again", listUp ("Omni"));
    input ("click", io ("channel"), "press the Channel row under its open list", listClosed);
    steps->push_back ({ 500, [&ctx, &host, &track]
    {
        ctx.expect (host.modalCount() == 1, "a press on the Channel row opened its list again");
        ctx.expect (track.midiChannel.load() == 0, "a press on the Channel row changed the channel");
    } });
    input ("key", {}, "Escape", [&host] { return host.modalStackEmpty(); });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI
void keepHardwareMode (ScenarioContext& ctx, HardwareInsertParams& insert, std::atomic<int>& mode)
{
    ctx.keep (mode);
    ctx.keep (insert.enabled);
    // The autosave before cleanup also copies the live mode into the session.
    ctx.cleanup ([&insert, selection = insert.savedSelection] { insert.savedSelection = selection; });
}
#endif

// A hardware insert's panel, worked with real pointer and keyboard input as a strip's
// dialog and inline in an aux lane. On the strip, a mono track: a drag sets the output
// volume, the Output box's list picks the first pair, Mono turns the patch into single
// channels, the Input box's list picks the first input, a press on the title closes an
// open list and a press on the box whose list is open closes it for good, Ping sends
// its chirp, a drag sets the dry/wet, and Done keeps it all; opened again, Stereo and
// then Cancel leaves the patch as it was, and Escape closes it. In aux lane 1, the
// inline panel's Output list picks the first pair. Runs only with a driver sending the
// input, which DUSKSTUDIO_REAL_INPUT_DRIVER names: "x11" or "wayland".
std::optional<ScenarioResult> runHardwareInsertRealPicks (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    auto& transport = ctx.engine().getTransport();
    if (! host.modalStackEmpty() || transport.isPlaying() || transport.isRecording())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    const auto channels = hwinsert::channelsOf (ctx.engine().getDeviceManager());
    if (channels.outputs.size() < 2 || channels.inputs.size() < 2)
        return ScenarioResult::skip ("requires at least two input and output channels");
    auto* strip = host.strip (0);
    if (strip == nullptr) return ScenarioResult::fail ("the first strip is unavailable");
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");

    auto& track = ctx.session().track (0);
    if (track.frozen.load()) return ScenarioResult::skip ("requires an unfrozen first track");
    auto& insert = track.hardwareInsert;
    auto& laneInsert = ctx.session().auxLane (0).hardwareInserts[0];
    keepHardwareMode (ctx, insert, ctx.engine().getChannelStrip (0).insertMode);
    keepHardwareMode (ctx, laneInsert, ctx.engine().getAuxLaneStrip (0).insertMode[0]);
    for (auto* params : { &insert, &laneInsert })
    {
        ctx.keep (params->outputGainDb);
        ctx.keep (params->inputGainDb);
        ctx.keep (params->dryWet);
        ctx.keep (params->pingResult);
        ctx.keep (params->pingPending);
    }
    keepStage (host, ctx);
    ctx.cleanup ([&host, strip, size, mode = track.mode.load(), &insert, &laneInsert,
                  routing = insert.routing.current(), laneRouting = laneInsert.routing.current()]
    {
        drainModals (host);
        if (auto* lane = host.auxLane (0)) lane->unloadSlot (0);
        insert.routing.publish (std::make_unique<HardwareInsertRouting> (routing));
        laneInsert.routing.publish (std::make_unique<HardwareInsertRouting> (laneRouting));
        strip->restoreTrackMode (mode);
        if (host.fullScreen()) host.pressKey ("F11");
        host.resizeMainWindow (size[0], size[1]);
    });
    strip->restoreTrackMode ((int) Track::Mode::Mono);
    for (auto* params : { &insert, &laneInsert })
    {
        params->routing.publish (std::make_unique<HardwareInsertRouting>());
        params->outputGainDb.store (0.0f);
        params->inputGainDb.store (0.0f);
        params->dryWet.store (1.0f);
    }
    host.switchToStage (GuiHost::Stage::Recording);
    goFullScreen (host);

    static constexpr int kBoundMs = 30000;
    auto steps = std::make_shared<std::vector<Step>>();
    const auto input = [&ctx, steps] (std::string kind, std::function<std::vector<int>()> where,
                                      std::string what, std::function<bool()> done)
    { pushRealInput (ctx, *steps, kind, std::move (where), what, std::move (done), kBoundMs); };
    const auto hw = [&host] (std::string control) { return [&host, control] { return host.hardwareInsertPoint (0, control); }; };
    const auto row = [&host] (std::string text) { return [&host, text] { return host.contextMenuItemPoint (text); }; };
    const auto panelUp = [&host, strip] { return strip->hardwareInsertOpen() && ! host.hardwareInsertPoint (0, "title").empty(); };
    const auto act = [steps] (std::function<void()> run, std::function<bool()> until, std::string timeout)
    {
        steps->push_back ({ 300, std::move (run) });
        steps->push_back ({ 0, [] {}, std::move (until), std::move (timeout), {}, kBoundMs });
    };
    const auto listUp = [&host] (int modals)
    {
        return [&host, modals]
        {
            const auto items = host.contextMenuItems();
            return host.contextMenuNative() && host.modalCount() == modals && ! items.empty() && items.front() == "(none)";
        };
    };
    const auto listClosed = [&host, panelUp] { return host.modalCount() == 1 && panelUp(); };
    const auto pair = hwinsert::choices (channels.outputs, false)[1].text;
    const auto single = hwinsert::choices (channels.inputs, true)[1].text;

    steps->push_back ({ 0, [] {}, [&host] { return goFullScreen (host); }, "the window did not go full screen", {}, kBoundMs });
    // Under native Wayland the shell window never sees the pointer over the panel's own
    // surface, so the driver lines up on the transport row before the panel opens.
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);
    act ([&ctx, strip] { ctx.expect (strip->openHardwareInsert(), "the hardware insert panel did not open"); },
         panelUp, "the hardware insert panel did not come up");

    input ("down", hw ("output-volume@0.5"), "press the Output Volume slider", [] { return true; });
    input ("up", hw ("output-volume@0.75"), "drag the Output Volume slider right",
           [&insert] { return insert.outputGainDb.load() > 0.5f && insert.outputGainDb.load() < 6.0f; });
    input ("click", hw ("output"), "open the Output list", listUp (2));
    input ("click", row (pair), "pick the first output pair", [&insert, listClosed]
    {
        const auto r = insert.routing.current();
        return r.outputChL == 0 && r.outputChR == 1 && listClosed();
    });
    input ("click", hw ("mono"), "pick Mono", [&insert]
    {
        const auto r = insert.routing.current();
        return r.format == hwinsert::kMono && r.outputChL == 0 && r.outputChR == -1;
    });
    input ("click", hw ("input"), "open the Input list", listUp (2));
    input ("click", row (single), "pick the first input", [&insert, listClosed]
    {
        const auto r = insert.routing.current();
        return r.inputChL == 0 && r.inputChR == -1 && listClosed();
    });
    input ("click", hw ("input"), "open the Input list again", listUp (2));
    input ("click", hw ("title"), "press the panel's title", listClosed);
    input ("click", hw ("input"), "open the Input list once more", listUp (2));
    input ("click", hw ("input"), "press the Input box under its open list", listClosed);
    steps->push_back ({ 500, [&ctx, &host, &insert]
    {
        ctx.expect (host.modalCount() == 1, "a press on the Input box opened its list again");
        ctx.expect (insert.routing.current().inputChL == 0, "closing the Input list changed the input");
        insert.pingResult.store (-99);
    } });
    input ("click", hw ("ping"), "press Ping", [&insert] { return insert.pingResult.load() != -99; });
    input ("down", hw ("dry-wet@0.5"), "press the Dry/Wet slider", [] { return true; });
    input ("up", hw ("dry-wet@0.0"), "drag the Dry/Wet slider to the left end",
           [&insert] { return insert.dryWet.load() < 0.05f; });
    input ("click", hw ("done"), "press Done", [&host, strip] { return host.modalStackEmpty() && ! strip->hardwareInsertOpen(); });
    act ([&ctx, &insert, strip]
    {
        const auto r = insert.routing.current();
        ctx.expect (r.format == hwinsert::kMono && r.outputChL == 0 && r.inputChL == 0,
                    "Done did not keep the patch");
        ctx.expect (insert.outputGainDb.load() > 0.5f, "Done did not keep the output volume");
        ctx.expect (strip->openHardwareInsert(), "the hardware insert panel did not open again");
    }, panelUp, "the hardware insert panel did not come up again");
    input ("click", hw ("stereo"), "pick Stereo", [&insert] { return insert.routing.current().format == hwinsert::kStereo; });
    input ("click", hw ("cancel"), "press Cancel", [&host, &insert]
    {
        const auto r = insert.routing.current();
        return host.modalStackEmpty() && r.format == hwinsert::kMono && r.outputChL == 0;
    });
    act ([&ctx, strip] { ctx.expect (strip->openHardwareInsert(), "the hardware insert panel did not open a third time"); },
         panelUp, "the hardware insert panel did not come up a third time");
    input ("down", hw ("input-volume@0.5"), "press the Input Volume slider", [] { return true; });
    input ("up", hw ("input-volume@0.8"), "drag the Input Volume slider right",
           [&insert] { return insert.inputGainDb.load() > 0.5f; });
    input ("key", {}, "Escape", [&host, &insert, strip]
    {
        return host.modalStackEmpty() && ! strip->hardwareInsertOpen() && std::abs (insert.inputGainDb.load()) < 1.0e-6f;
    });

    // After a click the first Tab rings the clicked control, and each one after moves on.
    const auto focusOn = [&host] (std::string control)
    {
        return [&host, control]
        {
            const auto at = host.hardwareInsertPoint (0, "focus");
            return ! at.empty() && at == host.hardwareInsertPoint (0, control);
        };
    };
    const auto tabTo = [&] (std::vector<std::string> stops)
    {
        for (const auto& stop : stops)
            input ("key", {}, "Tab", focusOn (stop));
    };
    act ([&ctx, strip] { ctx.expect (strip->openHardwareInsert(), "the hardware insert panel did not open a fourth time"); },
         panelUp, "the hardware insert panel did not come up a fourth time");
    input ("click", hw ("stereo"), "pick Stereo again", [&insert] { return insert.routing.current().format == hwinsert::kStereo; });
    tabTo ({ "stereo", "mid-side", "mono", "cancel" });
    input ("key", {}, "Return", [&host, &insert]
    {
        return host.modalStackEmpty() && insert.routing.current().format == hwinsert::kMono;
    });
    act ([&ctx, strip] { ctx.expect (strip->openHardwareInsert(), "the hardware insert panel did not open a fifth time"); },
         panelUp, "the hardware insert panel did not come up a fifth time");
    input ("click", hw ("mid-side"), "pick Mid/Side", [&insert] { return insert.routing.current().format == hwinsert::kMidSide; });
    tabTo ({ "mid-side", "mono", "cancel", "done" });
    input ("key", {}, "space", [&host, &insert]
    {
        return host.modalStackEmpty() && insert.routing.current().format == hwinsert::kMidSide;
    });

    const auto aux = [&host] (std::string control)
    {
        return [&host, control]
        {
            auto* lane = host.auxLane (0);
            return lane != nullptr ? lane->hardwareInsertPoint (0, control) : std::vector<int> {};
        };
    };
    act ([&host] { host.switchToStage (GuiHost::Stage::Aux); },
         [&host] { return host.auxLane (0) != nullptr; }, "aux lane 1 did not come up");
    act ([&host] { if (auto* lane = host.auxLane (0)) lane->openHardwareInsert (0); },
         [aux] { return ! aux ("output")().empty(); }, "aux lane 1's hardware insert panel did not come up");
    input ("click", aux ("output"), "open the aux panel's Output list", listUp (1));
    input ("click", row (pair), "pick the first output pair for the aux insert", [&host, &laneInsert]
    {
        const auto r = laneInsert.routing.current();
        return r.outputChL == 0 && r.outputChR == 1 && host.modalStackEmpty();
    });
    act ([&host] { if (auto* lane = host.auxLane (0)) lane->unloadSlot (0); },
         [aux] { return aux ("output")().empty(); }, "aux lane 1's hardware insert panel did not go");
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI
constexpr int kFreezeBoundMs = 30000;
constexpr const char* kStoppingAlert = "Freeze\nThe cancelled freeze is still stopping. Try again in a moment.";
constexpr const char* kRollingAlert = "Transport is rolling\nStop playback or recording before freezing or unfreezing a track.";

std::filesystem::path freezeFolder (ScenarioContext& ctx)
{
    return currentSessionDirectory (ctx.session()) / "audio" / freezefiles::kFolder;
}

// Whether a freeze of track 1 has left a render in the session.
bool freezeFileLeft (ScenarioContext& ctx)
{
    std::error_code error;
    for (std::filesystem::directory_iterator it (freezeFolder (ctx), error), end; ! error && it != end; it.increment (error))
        if (freezefiles::isRenderOf (it->path().filename().u8string(), 0)) return true;
    return false;
}

// A freeze whose panel the drain closes over its render still owns the engine and the
// track's freeze file until its worker stops, and can still commit, so what the case
// changed goes back only once that has let go. The cleanups registered before this
// call run after it.
void drainThenAwaitStoppedFreeze (GuiHost& host, ScenarioContext& ctx)
{
    ctx.cleanupOnceSettled ([&host] { return host.hostedRenderCount() == 0; }, kFreezeBoundMs,
                            "a cancelled freeze was still stopping " + std::to_string (kFreezeBoundMs)
                                + " ms after the case ended, and track 1 was put back under it");
    ctx.cleanup ([&host] { drainModals (host); });
}
#endif

// A track freeze's progress panel, worked with real pointer and keyboard input on a
// MIDI track. A long render: a press on Cancel stops it, the panel says nothing was
// written, and a press on Close takes the panel down with the track unfrozen. A short
// render: the track is frozen while the panel is still up, a press outside it leaves it
// up, Tab rings Close, and Space presses it without starting the transport. A long render again: Tab and Return cancel
// it, and Escape closes the panel. Runs only with a driver sending the input, which
// DUSKSTUDIO_REAL_INPUT_DRIVER names: "x11" or "wayland".
std::optional<ScenarioResult> runFreezeRealPicks (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    if (! host.modalStackEmpty() || ! transport.isStopped())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    const double rate = engine.getCurrentSampleRate();
    if (rate <= 0.0) return ScenarioResult::skip ("requires a positive engine sample rate");
    auto* strip = host.strip (0);
    if (strip == nullptr) return ScenarioResult::fail ("the first strip is unavailable");
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");

    auto& track = ctx.session().track (0);
    if (track.frozen.load()) return ScenarioResult::skip ("requires an unfrozen first track");
    ctx.cleanup (host.preserveKeyboardFocus());
    keepStage (host, ctx);
    ctx.cleanup ([&host, &engine, &track, strip, size, mode = track.mode.load(),
                  regions = track.midiRegions.current()]
    {
        if (track.frozen.load()) engine.unfreezeTrack (0);
        track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (regions));
        strip->restoreTrackMode (mode);
        if (host.fullScreen()) host.pressKey ("F11");
        host.resizeMainWindow (size[0], size[1]);
    });
    drainThenAwaitStoppedFreeze (host, ctx);
    strip->restoreTrackMode ((int) Track::Mode::Midi);
    host.switchToStage (GuiHost::Stage::Recording);
    goFullScreen (host);

    static constexpr int kBoundMs = 30000;
    static constexpr double kLongSeconds = 1200.0;
    static constexpr double kShortSeconds = 1.0;
    auto steps = std::make_shared<std::vector<Step>>();
    const auto input = [&ctx, steps] (std::string kind, std::function<std::vector<int>()> where,
                                      std::string what, std::function<bool()> done)
    { pushRealInput (ctx, *steps, kind, std::move (where), what, std::move (done), kBoundMs); };
    const auto act = [steps] (std::function<void()> run, std::function<bool()> until, std::string timeout)
    {
        steps->push_back ({ 300, std::move (run) });
        steps->push_back ({ 0, [] {}, std::move (until), std::move (timeout), {}, kBoundMs });
    };
    const auto at = [&host] (std::string control) { return [&host, control] { return host.freezePoint (0, control); }; };
    const auto offers = [&host] (std::string control)
    {
        return [&host, control] { return host.panelShown ("freeze") == 1 && ! host.freezePoint (0, control).empty(); };
    };
    const auto gone = [&host] { return host.modalStackEmpty() && host.panelShown ("freeze") < 0; };
    const auto focusOn = [&host] (std::string control)
    {
        return [&host, control]
        {
            const auto ring = host.freezePoint (0, "focus");
            return ! ring.empty() && ring == host.freezePoint (0, control);
        };
    };
    const auto content = [&track, rate] (double seconds)
    {
        MidiRegion region;
        region.lengthInSamples = static_cast<std::int64_t> (rate * seconds);
        region.lengthInTicks = static_cast<std::int64_t> (seconds * 960.0);
        track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (std::vector<MidiRegion> { region }));
    };
    const auto freezeClick = [&host, &ctx]
    {
        ctx.expect (host.clickStripControl (GuiHost::StripKind::Channel, 0, "print", 1, false),
                    "track 1 has no FREEZE button to click");
    };

    const auto outside = [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    };

    steps->push_back ({ 0, [] {}, [&host] { return goFullScreen (host); }, "the window did not go full screen", {}, kBoundMs });
    // Under native Wayland the shell window never sees the pointer over the panel's own
    // surface, so the driver lines up on the transport row before the panel opens.
    pushRealPointerAlignment (host, ctx, *steps, outside, kBoundMs);

    act ([content, freezeClick] { content (kLongSeconds); freezeClick(); },
         [&host, offers] { return offers ("cancel")() && host.renderRunning(); }, "the long freeze did not start");
    input ("click", at ("cancel"), "press Cancel", [&host, &track, offers]
    {
        return ! host.renderRunning() && offers ("close")() && ! track.frozen.load();
    });
    input ("click", at ("close"), "press Close", [&track, gone] { return gone() && ! track.frozen.load(); });

    act ([content, freezeClick] { content (kShortSeconds); freezeClick(); },
         [&track, offers] { return offers ("close")() && track.frozen.load(); },
         "the short freeze did not commit with its panel up");
    input ("click", outside, "press outside the panel", offers ("close"));
    steps->push_back ({ 500, [&ctx, &transport, offers]
    {
        ctx.expect (offers ("close")(), "a press outside closed the freeze panel");
        ctx.expect (transport.isStopped(), "a press outside the freeze panel reached the transport");
    } });
    input ("key", {}, "Tab", focusOn ("close"));
    input ("key", {}, "space", [&track, gone] { return gone() && track.frozen.load(); });
    steps->push_back ({ 500, [&ctx, &transport]
    { ctx.expect (transport.isStopped(), "Space on Close also started the transport"); } });

    act (freezeClick, [&track] { return ! track.frozen.load(); }, "FREEZE did not unfreeze the track");
    act ([content, freezeClick] { content (kLongSeconds); freezeClick(); },
         [&host, offers] { return offers ("cancel")() && host.renderRunning(); }, "the second long freeze did not start");
    input ("key", {}, "Tab", focusOn ("cancel"));
    input ("key", {}, "Return", [&host, &track, offers]
    {
        return ! host.renderRunning() && offers ("close")() && ! track.frozen.load();
    });
    input ("key", {}, "Escape", gone);
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI
// Track 1 as a MIDI track holding one region that many seconds long, which PRINT
// freezes behind its panel, put back when the case ends.
std::optional<ScenarioResult> beginFreezeCase (GuiHost& host, ScenarioContext& ctx, double seconds)
{
    auto& engine = ctx.engine();
    if (! host.modalStackEmpty() || ! engine.getTransport().isStopped() || host.hostedRenderCount() != 0)
        return ScenarioResult::skip ("requires stopped transport and no modal");
    const double rate = engine.getCurrentSampleRate();
    if (! engine.isAudioCallbackRegistered() || rate <= 0.0)
        return ScenarioResult::skip ("requires a running audio device");
    auto* strip = host.strip (0);
    if (strip == nullptr) return ScenarioResult::fail ("the first strip is unavailable");
    auto& track = ctx.session().track (0);
    if (track.frozen.load()) return ScenarioResult::skip ("requires an unfrozen first track");
    if (freezeFileLeft (ctx)) return ScenarioResult::skip ("requires no freeze file for the first track");
    // A render makes the session's freeze folder; one the session did not have goes with
    // the case, once the render has let go and the track is unfrozen.
    const auto folder = freezeFolder (ctx);
    std::error_code ignored;
    if (! std::filesystem::exists (folder, ignored))
        ctx.cleanup ([folder]
        {
            std::error_code kept;
            std::filesystem::remove (folder, kept);
        });
    ctx.cleanup ([&host, &engine, &track, mode = track.mode.load(), regions = track.midiRegions.current()]
    {
        if (track.frozen.load()) engine.unfreezeTrack (0);
        track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (regions));
        // A session opened by the case has built the strips anew.
        if (auto* restored = host.strip (0)) restored->restoreTrackMode (mode);
    });
    drainThenAwaitStoppedFreeze (host, ctx);
    strip->restoreTrackMode ((int) Track::Mode::Midi);
    MidiRegion region;
    region.lengthInSamples = static_cast<std::int64_t> (rate * seconds);
    region.lengthInTicks = static_cast<std::int64_t> (seconds * 960.0);
    track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (std::vector<MidiRegion> { region }));
    return std::nullopt;
}
#endif

// A freeze panel closed over its running render, as draining the modals after a case
// closes it or as its child going by itself takes it down. The close returns at once,
// the render cancelled and still listed while its worker hands the engine back
// through this thread, which a close that waited for the worker would have held. PRINT
// pressed then says the cancelled freeze is still stopping and starts nothing. The
// listing then goes, the audio callback is attached again and no freeze file is left.
std::optional<ScenarioResult> runFreezeCloseMidRender (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    static constexpr double kSeconds = 1200.0;
    if (auto early = beginFreezeCase (host, ctx, kSeconds)) return early;
    auto& engine = ctx.engine();
    auto& track = ctx.session().track (0);

    const console::EditorRef panel { console::EditorKind::channelFreeze, 0 };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 100, [&host, &ctx, panel]
    { ctx.expect (host.toggleConsoleEditor (panel), "the freeze panel did not open"); } });
    steps->push_back ({ 0, [&host, &ctx, &engine, panel]
    {
        host.closeTopModal();
        ctx.expect (! host.consoleEditorOpen (panel), "the freeze panel stayed up");
        ctx.expect (host.renderRunning() && host.hostedRenderCount() == 1,
                    "closing the freeze panel waited for its worker, or stopped listing the render before it stopped");
        // The cancelled worker puts the transport back, then waits on this thread to
        // attach the audio callback again: until this step returns it is still stopping.
        auto& transport = engine.getTransport();
        const auto bound = std::chrono::steady_clock::now() + std::chrono::seconds (5);
        while (! transport.isStopped() && std::chrono::steady_clock::now() < bound)
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
        ctx.expect (transport.isStopped(), "the cancelled freeze did not put the transport back");
        host.pressStripPrint (0);
        ctx.expect (host.modalText() == kStoppingAlert,
                    "PRINT over a stopping freeze raised \"" + host.modalText() + "\", not the still-stopping alert");
        ctx.expect (! host.consoleEditorOpen (panel) && host.hostedRenderCount() == 1,
                    "PRINT over a stopping freeze started another");
        host.closeTopModal();
        ctx.expect (host.modalStackEmpty(), "the still-stopping alert did not close");
    }, [&host, &engine] { return host.renderRunning() && ! engine.isAudioCallbackRegistered(); },
       "the freeze never took the audio callback over", {}, kFreezeBoundMs });
    steps->push_back ({ 0, [&ctx, &engine, &track]
    {
        ctx.expect (engine.isAudioCallbackRegistered(), "the audio callback was not attached again after the freeze stopped");
        ctx.expect (! freezeFileLeft (ctx), "the cancelled freeze left its render");
        ctx.expect (! track.frozen.load(), "the cancelled freeze froze the track");
    }, [&host] { return host.hostedRenderCount() == 0 && ! host.renderRunning(); },
       "the cancelled freeze was never let go", {}, kFreezeBoundMs });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// PRINT while the transport rolls says to stop it first, and neither opens the freeze
// panel nor starts a render.
std::optional<ScenarioResult> runFreezeRefusedWhileRolling (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (auto early = beginFreezeCase (host, ctx, 60.0)) return early;
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    auto& track = ctx.session().track (0);
    ctx.cleanup ([&engine, &transport, playhead = transport.getPlayhead()]
    {
        engine.stop();
        transport.setPlayhead (playhead);
    });

    const console::EditorRef panel { console::EditorKind::channelFreeze, 0 };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 100, [&engine, &transport]
    {
        transport.setPlayhead (0);
        engine.play();
    } });
    steps->push_back ({ 0, [&host, &ctx, &track, panel]
    {
        host.pressStripPrint (0);
        ctx.expect (host.modalText() == kRollingAlert,
                    "PRINT while rolling raised \"" + host.modalText() + "\", not the transport alert");
        ctx.expect (! host.consoleEditorOpen (panel), "PRINT while rolling opened the freeze panel");
        ctx.expect (! host.renderRunning() && host.hostedRenderCount() == 0, "PRINT while rolling started a render");
        ctx.expect (! track.frozen.load() && ! freezeFileLeft (ctx), "PRINT while rolling froze the track");
        host.closeTopModal();
        ctx.expect (host.modalStackEmpty(), "the transport alert did not close");
    }, [&transport] { return transport.isPlaying(); }, "the transport did not roll", {}, kFreezeBoundMs });
    steps->push_back ({ 0, [&engine] { engine.stop(); } });
    steps->push_back ({ 0, [&ctx, &track]
    { ctx.expect (! track.frozen.load(), "the track froze after the transport stopped"); },
       [&transport] { return transport.isStopped(); }, "the transport did not stop", {}, kFreezeBoundMs });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_MULTISAMPLE
bool takeSoundfontOffline (AudioEngine& engine, int track)
{
    auto& strip = engine.getChannelStrip (track);
    auto& slot = strip.getNativeMultisampleSlot();
    slot.prepareReplacement();
    engine.suspendProcessing();
    auto outgoing = slot.detach();
    engine.resumeProcessing();
    strip.markNativeMultisampleRestoreFailed();
    return static_cast<bool> (outgoing);
}
#endif

// PRINT and Mixdown over a track whose soundfont was loaded without one of its samples
// ask before they render, naming the track and the file, and Cancel starts nothing. So
// does PRINT on a track whose compressor that one keys, while the compressor is on.
// Render without them goes on with what was asked for and is not asked again, by either
// of them, until the soundfont is loaded again. A soundfont that is offline as a whole
// is asked about for each render, and none on a muted track. A mixdown goes to the folder
// the session is in when the answer comes, and not at all once another session is open.
std::optional<ScenarioResult> runMissingSoundfontFiles (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI || ! DUSKSTUDIO_HAS_MULTISAMPLE
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI and the soundfont player");
   #else
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& player = engine.getMasteringPlayer();
    if (! host.modalStackEmpty() || ! engine.getTransport().isStopped())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save session");
    keepStage (host, ctx);
    ctx.cleanup ([&host, &session, originalDir, restore]
    {
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
    });
    const auto folder = ctx.tempDir() / "session";
    std::error_code made;
    if (! std::filesystem::create_directories (folder / "audio", made)) return ScenarioResult::fail ("could not make the session folder");
    applySessionDirectory (session, folder);
    if (auto early = beginFreezeCase (host, ctx, 0.2)) return early;
    drainThenAwaitStoppedFreeze (host, ctx);
    host.switchToStage (GuiHost::Stage::Mixing);
    auto& track = session.track (0);

    track.name = "Keys";
    auto song = track.midiRegions.current();
    song.front().notes.push_back ({ 1, 62, 100, 0, 96 });
    track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (song));
    const auto soundfont = ctx.tempDir() / "partial.sfz";
    if (! dusk::fs::writeStringToFile (soundfont, "<region> key=60 sample=*sine\n<region> key=62 sample=gone.wav\n"))
        return ScenarioResult::fail ("could not write the soundfont");

    static constexpr const char* kOffline = "the whole soundfont (offline)";
    const auto question = [] (const std::string& missing)
    {
        return std::vector<std::string> {
            "Soundfont files missing",
            "Notes that need these files will be silent. To hear them, cancel and put the files back. Then choose Reload "
            "in the soundfont's editor, or open the session again for a soundfont that is offline.\n\nTrack 1 (Keys): "
                + missing
        };
    };
    ctx.keep (track.strip.mute);
    auto& keyed = session.track (1);
    auto* keyedStrip = host.strip (1);
    if (keyedStrip == nullptr) return ScenarioResult::fail ("the second strip is unavailable");
    ctx.keep (keyed.strip.compEnabled);
    ctx.cleanup ([&host, &engine, &session, &keyed, mode = keyed.mode.load(), regions = keyed.midiRegions.current()]
    {
        if (keyed.frozen.load()) engine.unfreezeTrack (1);
        session.setTrackKeySource (1, ChannelStripParams::kNoKeySource);
        keyed.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (regions));
        if (auto* restored = host.strip (1)) restored->restoreTrackMode (mode);
    });
    keyedStrip->restoreTrackMode ((int) Track::Mode::Midi);
    keyed.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (song));
    keyed.strip.compEnabled.store (true);
    if (! session.setTrackKeySource (1, 0)) return ScenarioResult::fail ("could not key the second track from the first");

    const auto mixdown = folder / "mixdown.wav";
    const console::EditorRef panel { console::EditorKind::channelFreeze, 0 };
    const auto print = [&host] { host.pressStripPrint (0); };
    const auto printKeyed = [&host] { host.pressStripPrint (1); };
    const auto mix = [&host] { host.startMixdown(); };
    const auto steps = std::make_shared<std::vector<Step>>();
    const auto load = [&ctx, &engine, steps, soundfont]
    {
        const auto loaded = std::make_shared<std::optional<std::string>>();
        steps->push_back ({ 100, [&ctx, &engine, soundfont, loaded]
        {
            ctx.expect (engine.requestNativeMultisampleLoad (0, soundfont, {}, [loaded] (bool ok, std::string error)
                                                             { *loaded = ok ? "" : "failed: " + error; }),
                        "the soundfont load was refused");
        } });
        steps->push_back ({ 0, [&ctx, loaded] { ctx.expect (loaded->value().empty(), "the soundfont load " + loaded->value()); },
                            [&engine, loaded]
        {
            engine.serviceMultisampleLoads();
            return loaded->has_value() && ! engine.hasPendingMultisampleLoads();
        }, "the soundfont did not load" });
    };
    const auto answer = [&host, &ctx, steps, question] (const std::string& what, const std::function<void()>& start,
                                                        const std::string& button, const std::string& missing = "gone.wav",
                                                        const std::function<void()>& meanwhile = [] {})
    {
        steps->push_back ({ 100, start });
        steps->push_back ({ 0, [&host, &ctx, what, button, asked = question (missing), meanwhile]
        {
            ctx.expect (host.confirmationText() == asked, what + " showed '" + host.modalText() + "', not the question");
            ctx.expect (host.hostedRenderCount() == 0 && ! host.renderRunning(), what + " rendered before the answer");
            meanwhile();
            ctx.expect (host.clickModalButton (button), what + "'s question has no " + button + " button");
        }, [&host] { return ! host.modalStackEmpty(); }, what + " did not ask", {}, kFreezeBoundMs });
    };
    const auto nothingStarted = [&host, &ctx, &track, &keyed, steps, panel, mixdown] (const std::string& what)
    {
        steps->push_back ({ 300, [&host, &ctx, &track, &keyed, panel, mixdown, what]
        {
            std::error_code ignored;
            ctx.expect (host.modalStackEmpty() && ! host.consoleEditorOpen (panel) && host.hostedRenderCount() == 0
                            && ! host.renderRunning(), what + " went on after Cancel");
            ctx.expect (! track.frozen.load() && ! keyed.frozen.load() && ! std::filesystem::exists (mixdown, ignored),
                        what + " rendered after Cancel");
        } });
    };
    const auto frozen = [&host, &ctx, &engine, &session, steps] (const std::string& what, int index = 0)
    {
        steps->push_back ({ 0, [&host, &ctx, &engine, what, index]
        {
            host.closeTopModal();
            ctx.expect (! host.consoleEditorOpen ({ console::EditorKind::channelFreeze, index }),
                        what + ": the freeze panel stayed up");
            engine.unfreezeTrack (index);
        }, [&host, &session, index] { return session.track (index).frozen.load() && ! host.renderRunning(); },
           what + " did not freeze the track", {}, kFreezeBoundMs });
    };

    load();
    answer ("PRINT", print, "Cancel");
    nothingStarted ("PRINT");
    answer ("Mixdown", mix, "Cancel");
    nothingStarted ("Mixdown");
    answer ("PRINT of a track it keys", printKeyed, "Cancel");
    nothingStarted ("PRINT of a track it keys");
    steps->push_back ({ 300, [&keyed, printKeyed] { keyed.strip.compEnabled.store (false); printKeyed(); } });
    frozen ("PRINT of that track with its compressor off", 1);
    answer ("PRINT, asked again,", print, "Render without them");
    frozen ("PRINT with the user's agreement");
    steps->push_back ({ 300, print });
    frozen ("the next PRINT, which has nothing left to ask,");
    const auto moved = ctx.tempDir() / "saved as";
    const auto movedMixdown = moved / "mixdown.wav";
    const auto mixed = [&host, &ctx, &player, steps, movedMixdown] (const std::string& what)
    {
        steps->push_back ({ 0, [&ctx, movedMixdown, what]
        {
            std::error_code ignored;
            ctx.expect (std::filesystem::exists (movedMixdown, ignored), what + " wrote no file into the session's folder");
        }, [&host] { return host.clickModalButton ("Close"); }, what + " did not finish with a Close button", {}, kFreezeBoundMs });
        steps->push_back ({ 0, [&host, &player]
        {
            player.unloadFile();
            host.switchToStage (GuiHost::Stage::Mixing);
        }, [&host, &player] { return host.stageViewMatches (GuiHost::Stage::Mastering) && player.isLoaded(); },
           what + " did not open Mastering" });
        // Mastering reads the file for its waveform, and Windows removes no file that is open.
        steps->push_back ({ 0, [] {}, [movedMixdown]
        {
            std::error_code failed;
            std::filesystem::remove (movedMixdown, failed);
            return ! failed;
        }, what + ": its file could not be removed" });
    };
    load();
    answer ("Mixdown over the soundfont loaded again", mix, "Render without them", "gone.wav", [&ctx, &session, moved]
    {
        std::error_code failed;
        std::filesystem::create_directories (moved / "audio", failed);
        ctx.expect (! failed, "could not make the folder the session moves to");
        applySessionDirectory (session, moved);
    });
    mixed ("Mixdown with the user's agreement");
    steps->push_back ({ 0, [&ctx, mixdown]
    {
        std::error_code ignored;
        ctx.expect (! std::filesystem::exists (mixdown, ignored), "Mixdown wrote into the folder the session had left");
    } });

    load();
    steps->push_back ({ 100, [&track, mix] { track.strip.mute.store (true); mix(); } });
    mixed ("Mixdown with the soundfont's track muted");
    steps->push_back ({ 0, [&track, &engine, &ctx]
    {
        track.strip.mute.store (false);
        ctx.expect (takeSoundfontOffline (engine, 0), "Keys had no soundfont to take offline");
    } });
    answer ("Mixdown over an offline soundfont", mix, "Render without them", kOffline);
    mixed ("Mixdown without the offline soundfont");
    answer ("the next Mixdown over it", mix, "Render without them", kOffline, [&host, restore] { reopenSavedSession (host, restore); });
    steps->push_back ({ 300, [&host, &ctx, movedMixdown]
    {
        std::error_code ignored;
        ctx.expect (host.modalStackEmpty() && host.hostedRenderCount() == 0 && ! host.renderRunning(),
                    "an answer given after another session opened started '" + host.modalText() + "'");
        ctx.expect (! std::filesystem::exists (movedMixdown, ignored)
                        && ! std::filesystem::exists (ctx.tempDir() / "mixdown.wav", ignored),
                    "an answer given after another session opened wrote a mixdown");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// What Mixdown, Bounce, Bounce stems and PRINT have to ask about can change while one of
// their questions is up. A soundfont that finishes loading uncovers that another one is
// offline, a control surface unmutes a track or switches a hardware insert on, and a
// compressor gets a key. Every answer is followed by another look, so nothing goes into
// a render unasked, and what has been answered is not asked again.
std::optional<ScenarioResult> runBounceAsksAgain (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI || ! DUSKSTUDIO_HAS_MULTISAMPLE
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI and the soundfont player");
   #else
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    if (! host.modalStackEmpty() || ! engine.getTransport().isStopped())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save session");
    keepStage (host, ctx);
    ctx.cleanup ([&host, &session, originalDir, restore]
    {
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
    });
    const auto folder = ctx.tempDir() / "session";
    std::error_code made;
    if (! std::filesystem::create_directories (folder / "audio", made)) return ScenarioResult::fail ("could not make the session folder");
    applySessionDirectory (session, folder);
    if (auto early = beginFreezeCase (host, ctx, 0.2)) return early;

    auto& keys = session.track (0);
    auto& pad = session.track (1);
    auto* padStrip = host.strip (1);
    if (padStrip == nullptr) return ScenarioResult::fail ("the second strip is unavailable");
    const auto held = std::make_shared<bool> (false);
    ctx.keep (keys.strip.mute);
    ctx.keep (keys.strip.compEnabled);
    auto& auxRoute = session.auxLane (0).hardwareInserts[0];
    auto& auxMode = engine.getAuxLaneStrip (0).insertMode[0];
    keepHardwareMode (ctx, auxRoute, auxMode);
    auxMode.store (AuxLaneStrip::kInsertHardware);
    auxRoute.enabled.store (false);
    keys.strip.mute.store (false);
    ctx.cleanup ([&host, &engine, &session, &pad, held, mode = pad.mode.load(), regions = pad.midiRegions.current()]
    {
        engine.cancelNativeMultisampleLoad (1);
        if (std::exchange (*held, false)) engine.setAssetRenderActive (false);
        session.setTrackKeySource (0, ChannelStripParams::kNoKeySource);
        pad.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (regions));
        if (auto* restored = host.strip (1)) restored->restoreTrackMode (mode);
    });
    // A render that should not have started ends before any of that goes back.
    drainThenAwaitStoppedFreeze (host, ctx);
    padStrip->restoreTrackMode ((int) Track::Mode::Midi);
    keys.name = "Keys";
    pad.name = "Pad";
    auto song = keys.midiRegions.current();
    song.front().notes.push_back ({ 1, 60, 100, 0, 96 });
    keys.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (song));
    pad.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (song));
    host.switchToStage (GuiHost::Stage::Mixing);

    const auto soundfont = ctx.tempDir() / "pad.sfz";
    const auto mixdown = folder / "mixdown.wav";
    const auto stems = folder / "stems.wav";
    const auto stem = folder / "stems_01_Keys.wav";
    const auto bounce = folder / "Mix.wav";
    static constexpr const char* kFinished = "the user's finished mix";
    for (const auto& file : { mixdown, stem, bounce })
        if (! dusk::fs::writeStringToFile (file, kFinished)) return ScenarioResult::fail ("could not write " + file.string());
    if (! dusk::fs::writeStringToFile (soundfont, "<region> key=60 sample=*sine\n"))
        return ScenarioResult::fail ("could not write the soundfont");

    using Question = std::vector<std::string>;
    const Question hardware {
        "Hardware inserts in session",
        "An offline bounce cannot run external gear, so hardware inserts print dry. A realtime bounce plays the session "
        "once through the interface and prints them."
    };
    const auto offline = [] (const std::string& tracks)
    {
        return Question {
            "Soundfont files missing",
            "Notes that need these files will be silent. To hear them, cancel and put the files back. Then choose Reload "
            "in the soundfont's editor, or open the session again for a soundfont that is offline.\n" + tracks
        };
    };
    static constexpr const char* kKeys = "\nTrack 1 (Keys): the whole soundfont (offline)";
    static constexpr const char* kPad  = "\nTrack 2 (Pad): the whole soundfont (offline)";

    const auto steps = std::make_shared<std::vector<Step>>();
    const auto answer = [&host, &ctx, &engine, steps] (const std::string& what, const Question& question,
                                                       const std::string& button,
                                                       const std::function<void()>& meanwhile = [] {})
    {
        steps->push_back ({ 300, [&host, &ctx, what, question, button, meanwhile]
        {
            ctx.expect (host.confirmationText() == question,
                        what + " showed '" + host.modalText() + "', not '" + question.back() + "'");
            ctx.expect (host.hostedRenderCount() == 0 && ! host.renderRunning(), what + " rendered before the answer");
            meanwhile();
            ctx.expect (host.clickModalButton (button), what + ": '" + question.front() + "' has no " + button + " button");
        }, [&host, &engine]
        {
            engine.serviceMultisampleLoads();
            return ! host.modalStackEmpty() && ! engine.hasPendingMultisampleLoads();
        }, what + " did not ask '" + question.front() + "'", {}, kFreezeBoundMs });
    };
    // Nothing is known about a soundfont while another one loads, so the question about
    // hardware comes first, and the load ends under it.
    const auto beginWhileLoading = [&ctx, &engine, &auxRoute, steps, held, soundfont] (const std::function<void()>& start)
    {
        steps->push_back ({ 300, [&ctx, &engine, &auxRoute, held, soundfont, start]
        {
            takeSoundfontOffline (engine, 0);
            auxRoute.enabled.store (true);
            engine.setAssetRenderActive (true);
            *held = true;
            ctx.expect (engine.requestNativeMultisampleLoad (1, soundfont, {}, [&ctx] (bool ok, std::string error)
                                                             { ctx.expect (ok, "the soundfont load failed: " + error); }),
                        "the soundfont load was refused");
            start();
        } });
    };
    const auto endLoading = [&host, &ctx, &engine, steps, held, hardware] (const std::string& what)
    {
        steps->push_back ({ 0, [&ctx, &engine, held, what]
        {
            ctx.expect (engine.hasPendingMultisampleLoads(), what + ": the soundfont did not wait for the case");
            engine.setAssetRenderActive (false);
            *held = false;
        }, [&host, hardware] { return host.confirmationText() == hardware; }, what + " did not ask about the hardware insert",
           {}, kFreezeBoundMs });
    };
    const auto leftAlone = [&host, &ctx, steps] (const std::string& what, const std::filesystem::path& file)
    {
        steps->push_back ({ 300, [&host, &ctx, what, file]
        {
            ctx.expect (host.modalStackEmpty() && host.hostedRenderCount() == 0 && ! host.renderRunning(),
                        what + " went on after Cancel");
            ctx.expect (fileBytes (file) == kFinished, what + " wrote over " + file.filename().string());
        } });
    };

    beginWhileLoading ([&host] { host.startMixdown(); });
    endLoading ("Mixdown");
    answer ("Mixdown", hardware, "Offline");
    answer ("Mixdown with an answer about the hardware", offline (kKeys), "Cancel");
    leftAlone ("Mixdown", mixdown);

    beginWhileLoading ([] {});
    pushFileMenuSteps (host, ctx, *steps, "Bounce stems...");
    steps->push_back ({ 700, [&host, &ctx, stems]
    {
        if (! ctx.expect (host.focusFileName(), "Bounce stems... showed '" + host.modalText() + "', not its browser")) return;
        typeReplacing (host, stems.string());
        ctx.expect (host.clickModalButton ("Save"), "the stems browser has no Save button");
    } });
    steps->push_back ({ 300, [] {}, [&host] { return host.clickModalButton ("Overwrite"); },
                        "Bounce stems did not ask to overwrite the stem", {}, kSettleBoundMs });
    endLoading ("Bounce stems");
    answer ("Bounce stems", hardware, "Offline");
    answer ("Bounce stems with an answer about the hardware", offline (kKeys), "Cancel");
    leftAlone ("Bounce stems", stem);

    steps->push_back ({ 0, [&host, &ctx, &keys, &auxRoute]
    {
        keys.strip.mute.store (true);
        auxRoute.enabled.store (false);
        ctx.expect (host.pressPeerKey (commandChord ('b'), 'b'), "the window did not handle Cmd+B");
    } });
    steps->push_back ({ 700, [&host, &ctx]
    {
        if (! ctx.expect (host.focusFileName(), "Cmd+B showed '" + host.modalText() + "', not the bounce browser")) return;
        typeReplacing (host, "Mix");
        ctx.expect (host.clickModalButton ("Save"), "the bounce browser has no Save button");
    } });
    answer ("Bounce", { "Replace file?", "This file already exists and will be replaced:\n\nMix.wav\n\nContinue?" }, "Replace",
            [&keys] { keys.strip.mute.store (false); });
    answer ("Bounce with the track unmuted", offline (kKeys), "Render without them",
            [&auxRoute] { auxRoute.enabled.store (true); });
    answer ("Bounce with the insert switched on", hardware, "Offline");
    steps->push_back ({ 0, [&ctx, bounce]
    { ctx.expect (fileBytes (bounce) != kFinished, "Bounce with every question answered did not write Mix.wav"); },
       [&host] { return host.clickModalButton ("Close"); }, "Bounce with every question answered did not finish", {}, kFreezeBoundMs });

    steps->push_back ({ 300, [&host, &auxRoute, &engine, &ctx]
    {
        auxRoute.enabled.store (false);
        ctx.expect (takeSoundfontOffline (engine, 1), "Pad had no soundfont to take offline");
        host.pressStripPrint (0);
    } });
    answer ("PRINT", offline (kKeys), "Render without them", [&ctx, &session, &keys]
    {
        keys.strip.compEnabled.store (true);
        ctx.expect (session.setTrackKeySource (0, 1), "could not key the first track from the second");
    });
    answer ("PRINT with a key on the track's compressor", offline (std::string (kKeys) + kPad), "Cancel");
    steps->push_back ({ 300, [&host, &ctx, &keys]
    {
        ctx.expect (host.modalStackEmpty() && ! host.consoleEditorOpen ({ console::EditorKind::channelFreeze, 0 })
                        && host.hostedRenderCount() == 0 && ! host.renderRunning() && ! keys.frozen.load(),
                    "PRINT went on after Cancel");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// A track's hardware insert panel closed as draining the modals or a session replace
// closes it stops following the device manager there and then. The window that keeps
// its view, and the view's controller, is deleted on a later turn of the loop, which at
// quit comes after the device manager has gone.
ScenarioResult runHardwareInsertCloseStopsFollowing (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.modalStackEmpty()) return ScenarioResult::skip ("requires no modal");
    auto* strip = host.strip (0);
    if (strip == nullptr) return ScenarioResult::fail ("the first strip is unavailable");
    auto& engine = ctx.engine();
    auto& insert = ctx.session().track (0).hardwareInsert;
    keepHardwareMode (ctx, insert, engine.getChannelStrip (0).insertMode);
    keepStage (host, ctx);
    ctx.cleanup ([&host] { drainModals (host); });
    host.switchToStage (GuiHost::Stage::Recording);

    auto& devices = engine.getDeviceManager();
    const auto before = devices.changeListenerCount();
    if (! strip->openHardwareInsert()) return ScenarioResult::fail ("the hardware insert panel did not open");
    ctx.expect (devices.changeListenerCount() == before + 1, "the open hardware insert panel does not follow the devices");
    host.closeTopModal();
    ctx.expect (! strip->hardwareInsertOpen(), "the hardware insert panel stayed up");
    ctx.expect (devices.changeListenerCount() == before, "the closed hardware insert panel still follows the devices");
    return ctx.verdict();
   #endif
}

// The AUX stage's native return strip worked with real pointer and keyboard input:
// presses on M mute and unmute the lane, five Tabs ring the fader and Up raises it,
// the automation button's list picks READ and OFF, a drag up the return fader raises
// the return and a double-click puts it back to 0 dB, a double-click on the name
// opens it for typing and Return keeps the typed name, and the Output list opens and
// Escape closes it. Runs only with a driver sending the input, which
// DUSKSTUDIO_REAL_INPUT_DRIVER names.
std::optional<ScenarioResult> runAuxReturnRealInput (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    auto& transport = ctx.engine().getTransport();
    if (! host.modalStackEmpty() || transport.isPlaying() || transport.isRecording())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");

    auto& lane = ctx.session().auxLane (0);
    ctx.keep (lane.params.mute);
    ctx.keep (lane.params.returnLevelDb);
    ctx.keep (lane.params.automationMode);
    keepStage (host, ctx);
    ctx.cleanup ([&host, &lane, size, name = lane.name]
    {
        drainModals (host);
        lane.name = name;
        if (host.fullScreen()) host.pressKey ("F11");
        host.resizeMainWindow (size[0], size[1]);
    });
    lane.params.mute.store (false);
    lane.params.returnLevelDb.store (-60.0f);
    lane.params.automationMode.store ((int) AutomationMode::Off);
    host.switchToStage (GuiHost::Stage::Recording);
    goFullScreen (host);

    static constexpr int kBoundMs = 30000;
    static constexpr const char* kStrip = "aux-1-return";
    auto steps = std::make_shared<std::vector<Step>>();
    const auto input = [&ctx, steps] (std::string kind, std::function<std::vector<int>()> where,
                                      std::string what, std::function<bool()> done)
    { pushRealInput (ctx, *steps, kind, std::move (where), what, std::move (done), kBoundMs); };
    const auto strip = [&host] (std::string control)
    {
        return [&host, control]
        {
            auto* aux = host.auxLane (0);
            return aux != nullptr ? aux->returnPoint (control) : std::vector<int> {};
        };
    };
    const auto row = [&host] (std::string text) { return [&host, text] { return host.contextMenuItemPoint (text); }; };
    const auto listUp = [&host] (std::string first)
    {
        return [&host, first]
        {
            const auto items = host.contextMenuItems();
            return host.contextMenuNative() && ! items.empty() && items.front() == first;
        };
    };
    const auto mode = [&lane] (AutomationMode m)
    {
        return [&lane, m] { return lane.params.automationMode.load() == (int) m; };
    };

    steps->push_back ({ 0, [] {}, [&host] { return goFullScreen (host); }, "the window did not go full screen", {}, kBoundMs });
    // Under native Wayland the shell window never sees the pointer over a native
    // surface, so the driver lines up on the transport row before the AUX stage shows.
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);
    steps->push_back ({ 300, [&host, &ctx]
    {
        host.switchToStage (GuiHost::Stage::Aux);
        const int originalLane = host.activeAuxLane();
        if (originalLane > 0)
        {
            ctx.cleanup ([&host, originalLane] { host.clickAuxSelector (originalLane); });
            host.clickAuxSelector (0);
        }
    } });
    steps->push_back ({ 0, [] {}, [&host, strip] { return host.activeAuxLane() == 0 && ! strip ("mute")().empty(); },
                        "the return strip of aux lane 1 did not come up", {}, kBoundMs });
    input ("click", strip ("mute"), "press M", [&lane] { return lane.params.mute.load(); });
    input ("click", strip ("mute"), "press M again", [&lane] { return ! lane.params.mute.load(); });
    for (int stop = 0; stop < 5; ++stop)
        input ("key", {}, "Tab", [] { return true; });
    input ("key", {}, "Up", [&lane] { return lane.params.returnLevelDb.load() > -59.9f; });
    input ("click", strip ("automation"), "open the automation list", listUp ("Off"));
    input ("click", row ("Read"), "pick Read", mode (AutomationMode::Read));
    input ("click", strip ("automation"), "open the automation list again", listUp ("Off"));
    input ("click", row ("Off"), "pick Off", mode (AutomationMode::Off));
    input ("down", strip ("fader@0.2"), "press the return fader", [] { return true; });
    input ("up", strip ("fader@0.8"), "drag the return fader up", [&lane] { return lane.params.returnLevelDb.load() > -12.0f; });
    input ("dclick", strip ("fader@0.5"), "double-click the return fader",
           [&lane] { return std::abs (lane.params.returnLevelDb.load()) < 1.0e-3f; });
    input ("dclick", strip ("name"), "double-click the lane name", [&host] { return host.panelCapturesKeyboard (kStrip); });
    input ("type", {}, "verb", [] { return true; });
    input ("key", {}, "Return", [&lane, &host] { return lane.name == "verb" && ! host.panelCapturesKeyboard (kStrip); });
    input ("click", strip ("output"), "open the Output list", listUp ("Master only"));
    input ("key", {}, "Escape", [&host] { return host.contextMenuItems().empty() && host.modalStackEmpty(); });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// The plug-in picker worked with real pointer and keyboard input. A stand-in list long
// enough to scroll moves down at least a row for each wheel notch over it, and Escape
// closes it. Then a press on the empty first insert opens the insert chooser, whose
// Plugin button opens the picker; the grouping button switches to Type, a press on the
// filter and typed letters narrow the list to Utility, and a press on its row loads it
// and opens its editor, the typing having started nothing and left the loop as it was.
// With the insert emptied, the picker opened the same way closes on Escape, on a press
// outside it and on Close. Runs only with a driver sending the input, which
// DUSKSTUDIO_REAL_INPUT_DRIVER names: "x11" or "wayland".
std::optional<ScenarioResult> runPluginPickerRealPicks (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    static constexpr const char* kUnit = "dusk.builtin.utility";
    static const std::string kRow = "Utility  (Built-In)";
    static const std::string kPluginButton = "Plugin (VST3 / CLAP / LV2 / AU)";
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    if (builtin::findUnit (kUnit) == nullptr) return ScenarioResult::skip ("built without Utility");
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    if (! host.modalStackEmpty() || transport.isPlaying() || transport.isRecording())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    auto& dsp = engine.getChannelStrip (0);
    if (dsp.getPluginSlot().isLoaded() || dsp.isBuiltinLoaded() || dsp.isNativeClapLoaded()
        || dsp.isNativeLv2Loaded() || dsp.isNativeVst3Loaded() || dsp.isNativeAuLoaded()
        || dsp.isNativeMultisampleLoaded() || dsp.nativeInsertRestoreFailed()
        || dsp.insertMode.load() == ChannelStrip::kInsertHardware)
        return ScenarioResult::skip ("requires an empty first insert");
    auto* strip = host.strip (0);
    if (strip == nullptr) return ScenarioResult::fail ("the first strip is unavailable");
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");
    auto& track = ctx.session().track (0);
    if (track.frozen.load()) return ScenarioResult::skip ("requires an unfrozen first track");

    const bool loopWas = transport.isLoopEnabled();

    ctx.cleanup (host.preserveKeyboardFocus());
    keepStage (host, ctx);
    keepCarriedInsert (ctx, track);
    ctx.keep (dsp.insertMode);
    ctx.cleanup ([&host, &engine, &dsp, strip, size, mode = track.mode.load()]
    {
        drainModals (host);
        host.closeBuiltin (0);
        engine.suspendProcessing();
        dsp.unloadBuiltin();
        engine.resumeProcessing();
        strip->restoreTrackMode (mode);
        strip->refreshInsertButton();
        if (host.fullScreen()) host.pressKey ("F11");
        host.resizeMainWindow (size[0], size[1]);
    });
    strip->restoreTrackMode ((int) Track::Mode::Mono);
    host.switchToStage (GuiHost::Stage::Mixing);
    goFullScreen (host);

    static constexpr int kBoundMs = 30000;
    auto steps = std::make_shared<std::vector<Step>>();
    const auto input = [&ctx, steps] (std::string kind, std::function<std::vector<int>()> where,
                                      std::string what, std::function<bool()> done)
    { pushRealInput (ctx, *steps, kind, std::move (where), what, std::move (done), kBoundMs); };
    const auto act = [steps] (std::function<void()> run, std::function<bool()> until, std::string timeout)
    {
        steps->push_back ({ 300, std::move (run) });
        steps->push_back ({ 0, [] {}, std::move (until), std::move (timeout), {}, kBoundMs });
    };
    const auto picker = [&host] (std::string control) { return [&host, control] { return host.pickerPoint (control); }; };
    const auto pickerUp = [&host] { return ! host.pickerPoint ("filter").empty() && ! host.pickerRows (true).empty(); };
    const auto insert = [&host] { return host.insertPoint (0); };
    const auto chooserPlugin = [&host] { return host.modalButtonPoint (kPluginButton); };
    const auto chooserUp = [chooserPlugin] { return ! chooserPlugin().empty(); };
    const auto openPicker = [&] (std::string why)
    {
        input ("click", insert, "press the empty insert " + why, chooserUp);
        input ("click", chooserPlugin, "press the chooser's Plugin button " + why, pickerUp);
    };

    steps->push_back ({ 0, [] {}, [&host] { return goFullScreen (host) && ! host.insertPoint (0).empty(); },
                        "the window did not go full screen with the first insert on screen", {}, kBoundMs });
    // Under native Wayland the shell window never sees the pointer over the panel's own
    // surface, so the driver lines up on the transport row before the panel opens.
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);

    act ([&ctx, &host] { ctx.expect (host.openScrollingPicker (60), "the stand-in picker did not open"); },
         [&host, pickerUp] { return pickerUp() && ! host.pickerPoint ("list").empty(); },
         "the stand-in picker did not come up");
    input ("wheel", picker ("list"), "3 scroll the list down three notches",
           [&host] { return host.pickerScroll()[0] >= 3 * pluginpicker::kRowHeight; });
    input ("key", {}, "Escape", [&host] { return host.modalStackEmpty(); });

    openPicker ("to pick from");
    input ("click", picker ("group"), "press Group: Maker", [&host] { return host.pickerGrouping() == "Group: Type"; });
    input ("click", picker ("filter"), "press the filter", [&host] { return host.panelCapturesKeyboard ("plugin-picker"); });
    input ("type", {}, "utility", [&host]
    {
        return host.pickerRows (false) == std::vector<std::string> { kRow };
    });
    steps->push_back ({ 300, [&ctx, &transport, loopWas]
    {
        ctx.expect (! transport.isPlaying() && ! transport.isRecording(), "typing in the filter reached the transport");
        ctx.expect (transport.isLoopEnabled() == loopWas, "typing L in the filter toggled the loop");
    } });
    input ("click", picker ("row:" + kRow), "press the Utility row", [&host, &dsp, strip]
    {
        return host.modalStackEmpty() && dsp.isBuiltinLoaded() && dsp.getBuiltinSlot().getPluginId() == kUnit
            && strip->hasOpenBuiltinEditor();
    });

    act ([&host, &engine, &dsp, strip]
    {
        host.closeBuiltin (0);
        engine.suspendProcessing();
        dsp.unloadBuiltin();
        engine.resumeProcessing();
        strip->refreshInsertButton();
    }, [&host, &dsp, strip]
    {
        return ! dsp.isBuiltinLoaded() && ! strip->hasOpenBuiltinEditor() && strip->insertLabel() == "Insert"
            && host.modalStackEmpty();
    }, "the insert did not empty");
    openPicker ("again");
    input ("key", {}, "Escape", [&host] { return host.modalStackEmpty() && host.pickerRows (true).empty(); });
    openPicker ("a third time");
    input ("click", [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { 40, bounds[3] / 2 } : std::vector<int> {};
    }, "press outside the picker", [&host, &dsp]
    {
        return host.modalStackEmpty() && host.pickerRows (true).empty() && ! dsp.isBuiltinLoaded();
    });
    openPicker ("a fourth time");
    input ("click", picker ("close"), "press Close", [&host, &dsp]
    {
        return host.modalStackEmpty() && host.pickerRows (true).empty() && ! dsp.isBuiltinLoaded();
    });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar freezeRealPicks { Scenario {
    "gui.freeze_real_picks", { "gui", "mixer", "keyboard" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runFreezeRealPicks (host, ctx); }
} };

const ScenarioRegistrar freezeCloseMidRender { Scenario {
    "gui.freeze_close_mid_render", { "gui", "mixer", "freeze" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runFreezeCloseMidRender (host, ctx); }
} };

const ScenarioRegistrar freezeRefusedWhileRolling { Scenario {
    "gui.freeze_refused_while_rolling", { "gui", "mixer", "freeze", "transport" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runFreezeRefusedWhileRolling (host, ctx); }
} };

const ScenarioRegistrar missingSoundfontFiles { Scenario {
    "gui.missing_soundfont_files", { "gui", "mixer", "freeze", "bounce", "sfz", "messages" }, Needs::Engine | Needs::Gui,
    {}, {}, 90000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMissingSoundfontFiles (host, ctx); }
} };

const ScenarioRegistrar bounceAsksAgain { Scenario {
    "gui.bounce_asks_again", { "gui", "mixer", "freeze", "bounce", "sfz", "messages" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runBounceAsksAgain (host, ctx); }
} };

const ScenarioRegistrar hardwareInsertCloseStopsFollowing { Scenario {
    "gui.hardware_insert_close_stops_following", { "gui", "mixer", "hardware" }, Needs::Engine | Needs::Gui,
    {}, {}, 10000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runHardwareInsertCloseStopsFollowing (host, ctx); }
} };

const ScenarioRegistrar auxReturnRealInput { Scenario {
    "gui.aux_return_real_input", { "gui", "aux", "keyboard" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runAuxReturnRealInput (host, ctx); }
} };

const ScenarioRegistrar pluginPickerRealPicks { Scenario {
    "gui.plugin_picker_real_picks", { "gui", "plugins", "keyboard" }, Needs::Engine | Needs::Gui,
    {}, {}, 180000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runPluginPickerRealPicks (host, ctx); }
} };

const ScenarioRegistrar hardwareInsertRealPicks { Scenario {
    "gui.hardware_insert_real_picks", { "gui", "mixer", "hardware", "keyboard" }, Needs::Engine | Needs::Gui,
    {}, {}, 180000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runHardwareInsertRealPicks (host, ctx); }
} };

const ScenarioRegistrar dialogRealPicks { Scenario {
    "gui.dialog_real_picks", { "gui", "mixer", "keyboard" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runDialogRealPicks (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
