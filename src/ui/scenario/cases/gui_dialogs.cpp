#include "../GuiScenarioSupport.h"

#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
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
    pushRealPointerAlignment (host, ctx, *steps, io ("button"), kBoundMs);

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

const ScenarioRegistrar dialogRealPicks { Scenario {
    "gui.dialog_real_picks", { "gui", "mixer", "keyboard" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runDialogRealPicks (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
