#include "../GuiScenarioSupport.h"
#include "../../HardwareInsertModel.h"
#include "../../../dsp/AuxLaneStrip.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../engine/builtin/BuiltinRegistry.h"
#include "../../../session/FreezeFiles.h"
#include "../../PluginPickerModel.h"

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
    if (! host.fullScreen()) host.pressKey ("F11");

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

    steps->push_back ({ 0, [] {}, [&host] { return host.fullScreen() && ! host.ioControlPoint (0, "button").empty(); },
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
    ctx.keep (ctx.engine().getChannelStrip (0).insertMode);
    ctx.keep (ctx.engine().getAuxLaneStrip (0).insertMode[0]);
    for (auto* params : { &insert, &laneInsert })
    {
        ctx.keep (params->enabled);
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
    if (! host.fullScreen()) host.pressKey ("F11");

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

    steps->push_back ({ 0, [] {}, [&host] { return host.fullScreen(); }, "the window did not go full screen", {}, kBoundMs });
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
    if (! host.fullScreen()) host.pressKey ("F11");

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

    steps->push_back ({ 0, [] {}, [&host] { return host.fullScreen(); }, "the window did not go full screen", {}, kBoundMs });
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
    ctx.cleanup ([&engine, &track, strip, mode = track.mode.load(), regions = track.midiRegions.current()]
    {
        if (track.frozen.load()) engine.unfreezeTrack (0);
        track.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (regions));
        strip->restoreTrackMode (mode);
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
    ctx.keep (engine.getChannelStrip (0).insertMode);
    ctx.keep (insert.enabled);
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
    if (! host.fullScreen()) host.pressKey ("F11");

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

    steps->push_back ({ 0, [] {}, [&host] { return host.fullScreen(); }, "the window did not go full screen", {}, kBoundMs });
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
    if (! host.fullScreen()) host.pressKey ("F11");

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

    steps->push_back ({ 0, [] {}, [&host] { return host.fullScreen() && ! host.insertPoint (0).empty(); },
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
