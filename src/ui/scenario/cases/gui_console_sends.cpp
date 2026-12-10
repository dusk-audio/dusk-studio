#include "../GuiScenarioSupport.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "../../imgui/DuskPanelWindow.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
using console::EditorKind;
using console::EditorRef;
using P = ChannelStripParams;

constexpr const char* kSend = "track.0.aux.send1";
constexpr int kBoundMs = 30000;

bool consoleUp (GuiHost& host)
{
    return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0;
}

bool menuHas (const GuiHost& host, const std::string& text)
{
    const auto items = host.contextMenuItems();
    return std::find (items.begin(), items.end(), text) != items.end();
}

bool closeTo (float value, float expected)
{
    return std::abs (value - expected) < 0.05f;
}

// Track 1's sends at -12 dB, post-fader and on, in the mixing stage at full screen,
// where the strips are tall enough to show their sends; the cleanup puts all of it back.
std::optional<ScenarioResult> beginSendsCase (GuiHost& host, ScenarioContext& ctx)
{
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");
    auto& strip = ctx.session().track (kStripIndex).strip;
    for (int send = 0; send < P::kNumAuxSends; ++send)
    {
        ctx.keep (strip.auxSendDb[(size_t) send]);
        ctx.keep (strip.auxSendPreFader[(size_t) send]);
        strip.auxSendDb[(size_t) send].store (-12.0f);
        strip.auxSendPreFader[(size_t) send].store (false);
    }
    ctx.keep (strip.auxSendsBypassed);
    strip.auxSendsBypassed.store (false);
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");
    const bool wasFullScreen = host.fullScreen();
    keepStage (host, ctx);
    ctx.cleanup ([&host, size, tapeTrack = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip()]
    {
        host.restoreTrackFocus (tapeTrack, focused);
        host.resizeMainWindow (size[0], size[1]);
    });
    ctx.cleanupOnceSettled ([&host, wasFullScreen] { return host.fullScreen() == wasFullScreen; }, 3000,
                           "the sends case did not restore the window's full screen mode");
    ctx.cleanup ([&host, wasFullScreen]
    {
        if (host.fullScreen() != wasFullScreen) host.pressKey ("F11");
    });
    const auto typing = [&host]
    {
        return host.panelCapturesKeyboard ("console") || host.panelCapturesKeyboard ("aux-sends");
    };
    ctx.cleanupOnceSettled ([typing] { return ! typing(); }, 3000,
                           "a send value field kept the keyboard during cleanup");
    ctx.cleanup ([&host]
    {
        drainModals (host);
        for (const auto* panel : { "console", "aux-sends" })
            if (host.panelCapturesKeyboard (panel)) host.panelInput (panel, "escape");
    });
    host.switchToStage (GuiHost::Stage::Mixing);
    if (! host.fullScreen()) host.pressKey ("F11");
    return std::nullopt;
}

std::function<bool()> sendsShown (GuiHost& host)
{
    return [&host] { return host.fullScreen() && consoleUp (host) && ! host.consoleControlPoint (kSend).empty(); };
}

#if DUSKSTUDIO_HAS_NATIVE_UI
std::optional<std::string> sendInput (const char* panel)
{
    if (const auto* window = imgui::DuskPanelWindow::openForScenario (panel))
        return window->activeInputTextForScenario();
    return std::nullopt;
}
#endif

// A strip's send turned by a drag inside one automation touch, set by a typed
// level, switched pre-fader and reset from its right-click menu; then with the
// timeline up, which makes the strips compact, the AUX pill's label opens the
// AUX sends panel, whose knobs drag and take a typed level the same way, and
// Escape closes it.
std::optional<ScenarioResult> runNativeConsoleSends (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (auto early = beginSendsCase (host, ctx)) return early;
    auto& strip = ctx.session().track (kStripIndex).strip;
    ctx.cleanup ([&ctx, &strip]
    {
        ctx.note ("send 1 was " + std::to_string (strip.auxSendDb[0].load()) + " dB, field "
                  + sendInput ("console").value_or ("inactive") + "; send 2 was "
                  + std::to_string (strip.auxSendDb[1].load()) + " dB, field "
                  + sendInput ("aux-sends").value_or ("inactive"));
    });
    const auto timeline = std::make_shared<std::optional<bool>>();
    ctx.cleanup ([&host, timeline]
    {
        if (*timeline) host.setTimelineShown (**timeline);
    });

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, sendsShown (host), "the console never showed track 1's sends at full screen",
                        {}, kBoundMs });

    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.panelPointer ("console", kSend, 0.5f, true), "the console has no aux 1 send on track 1"); } });
    steps->push_back ({ 100, [&host, &ctx, &strip]
    {
        ctx.expect (strip.auxSendTouched[0].load(), "a press on the send did not touch it");
        ctx.expect (host.panelPointer ("console", "track.0.insert", 0.5f, true), "the console has no insert on track 1");
    } });
    steps->push_back ({ 100, [&host, &ctx, &strip]
    {
        ctx.expect (strip.auxSendTouched[0].load(), "the send let go of its touch inside the drag");
        ctx.expect (host.panelPointer ("console", "track.0.insert", 0.5f, false), "the drag did not let go");
    } });
    steps->push_back ({ 0, [] {}, [&strip] { return ! strip.auxSendTouched[0].load(); },
                        "letting go of the send did not end its touch" });
    steps->push_back ({ 0, [&host, &ctx, &strip]
    {
        ctx.expect (closeTo (strip.auxSendDb[0].load(), (float) P::kAuxSendMaxDb),
                    "a drag up past the top left the send at " + std::to_string (strip.auxSendDb[0].load()));
        for (int send = 1; send < P::kNumAuxSends; ++send)
            ctx.expect (closeTo (strip.auxSendDb[(size_t) send].load(), -12.0f), "the drag moved another send");
        ctx.expect (host.panelClick ("console", "track.0.aux.send1.value"), "the send has no level caption");
    } });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.panelType ("console", "+3 dB"), "the console took no typing"); },
                        [] { return sendInput ("console").has_value(); },
                        "clicking the send readout did not open its value field" });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.panelInput ("console", "return"), "the console took no Return"); },
                        [] { return sendInput ("console") == "+3 dB"; },
                        "the send field did not receive +3 dB" });
    steps->push_back ({ 0, [] {}, [&strip] { return closeTo (strip.auxSendDb[0].load(), 3.0f); },
                        "typing +3 dB did not set the send to +3 dB" });

    for (const bool pre : { true, false })
    {
        const std::string item = pre ? "Switch to PRE-fader" : "Switch to POST-fader";
        steps->push_back ({ 100, [&host, &ctx]
        { ctx.expect (host.panelRightClick ("console", kSend), "the console has no aux 1 send on track 1"); } });
        steps->push_back ({ 0, [&host, &ctx, item]
        {
            ctx.expect (host.contextMenuNative(), "the send menu was not drawn natively");
            ctx.expect (host.clickContextMenuItem (item), "the send menu has no " + item);
        }, [&host] { return menuHas (host, "Track 1 AUX 1 send"); }, "a right-click on the send opened no send menu" });
        steps->push_back ({ 0, [] {}, [&host, &strip, pre]
        { return host.modalStackEmpty() && strip.auxSendPreFader[0].load() == pre; }, item + " did not take" });
        steps->push_back ({ 0, [&ctx, &strip, item]
        {
            ctx.expect (! strip.auxSendPreFader[1].load(), item + " flipped aux 2");
            ctx.expect (closeTo (strip.auxSendDb[0].load(), 3.0f), item + " changed the level");
        } });
    }

    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.panelRightClick ("console", kSend), "the console has no aux 1 send on track 1"); } });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickContextMenuItem ("Reset to off"), "the send menu has no Reset to off"); },
                        [&host] { return menuHas (host, "Reset to off"); }, "the send menu did not open again" });
    steps->push_back ({ 0, [] {}, [&host, &strip]
    { return host.modalStackEmpty() && strip.auxSendDb[0].load() <= P::kAuxSendOffDb + 0.5f; },
                        "Reset to off did not turn the send off" });

    const EditorRef panel { EditorKind::channelSends, kStripIndex };
    steps->push_back ({ 100, [&host, timeline] { *timeline = host.setTimelineShown (true); } });
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.panelClick ("console", "track.0.aux.editor"), "the AUX pill took no click"); },
                        [&host] { return ! host.consoleControlPoint ("track.0.aux.editor").empty(); },
                        "the strip showed no AUX pill with the timeline up" });
    steps->push_back ({ 100, [&host, &ctx]
    {
        ctx.expect (host.panelShown ("console") == 1, "the console stepped aside for the AUX sends panel");
        ctx.expect (host.consoleCover() > 0.5f, "the console did not dim under the AUX sends panel");
        ctx.expect (host.panelPointer ("aux-sends", "send2", 0.5f, true), "the panel has no aux 2 send");
    }, [&host, panel]
    {
        return host.consoleEditorOpen (panel) && host.panelShown ("aux-sends") == 1
            && host.panelFrames ("aux-sends").value_or (0) > 0;
    }, "the AUX pill's label did not open the AUX sends panel" });
    steps->push_back ({ 100, [&host, &ctx, &strip]
    {
        ctx.expect (strip.auxSendTouched[1].load(), "a press on the panel's send did not touch it");
        ctx.expect (host.panelPointer ("aux-sends", "send2.value", 1.0f, true), "the panel has no aux 2 level");
    } });
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.panelPointer ("aux-sends", "send2.value", 1.0f, false), "the panel's drag did not let go"); } });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.panelClick ("aux-sends", "send2.value"), "the panel has no aux 2 level"); },
                        [&strip] { return ! strip.auxSendTouched[1].load() && strip.auxSendDb[1].load() < -12.5f; },
                        "a drag down on the panel's send did not lower it inside one touch" });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.panelType ("aux-sends", "-6"), "the panel took no typing"); },
                        [] { return sendInput ("aux-sends").has_value(); },
                        "clicking the AUX panel readout did not open its value field" });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.panelInput ("aux-sends", "return"), "the panel took no Return"); },
                        [] { return sendInput ("aux-sends") == "-6"; },
                        "the AUX panel field did not receive -6" });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.panelInput ("aux-sends", "escape"), "the panel took no Escape"); },
                        [&strip] { return closeTo (strip.auxSendDb[1].load(), -6.0f); },
                        "typing -6 in the panel did not set aux 2 to -6 dB" });
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.consoleCover() < 1.0e-3f, "the console kept its dim after the panel closed"); },
                        [&host, panel] { return ! host.consoleEditorOpen (panel) && host.panelShown ("aux-sends") < 0; },
                        "Escape did not close the AUX sends panel" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// A send dragged with the window system's own pointer, inside one automation touch,
// and switched pre-fader by a real right-click and a real pick from its menu. Runs
// only with a driver sending the input, which DUSKSTUDIO_REAL_INPUT_DRIVER names.
std::optional<ScenarioResult> runNativeConsoleSendsRealInput (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    if (auto early = beginSendsCase (host, ctx)) return early;
    auto& strip = ctx.session().track (kStripIndex).strip;

    const auto at = [&host] (std::string control) { return [&host, control] { return host.consoleControlPoint (control); }; };
    const auto row = [&host] (std::string text) { return [&host, text] { return host.contextMenuItemPoint (text); }; };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, sendsShown (host), "the console never showed track 1's sends at full screen",
                        {}, kBoundMs });
    // Under native Wayland the shell window never sees the pointer over the console's
    // child, so the driver lines up on the transport row.
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);
    pushRealInput (ctx, *steps, "down", at (kSend), "the aux 1 send on track 1",
                   [&strip] { return strip.auxSendTouched[0].load(); }, kBoundMs);
    pushRealInput (ctx, *steps, "up", at ("track.0.insert"), "up past the top of the send's travel",
                   [&strip] { return ! strip.auxSendTouched[0].load() && closeTo (strip.auxSendDb[0].load(), (float) P::kAuxSendMaxDb); },
                   kBoundMs);
    pushRealInput (ctx, *steps, "rclick", at (kSend), "open the send's menu",
                   [&host] { return host.contextMenuNative() && menuHas (host, "Track 1 AUX 1 send"); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", row ("Switch to PRE-fader"), "switch the send pre-fader",
                   [&host, &strip] { return host.modalStackEmpty() && strip.auxSendPreFader[0].load(); }, kBoundMs);
    steps->push_back ({ 300, [&ctx, &strip]
    {
        ctx.expect (closeTo (strip.auxSendDb[0].load(), (float) P::kAuxSendMaxDb), "the menu pick changed the level");
        ctx.expect (! strip.auxSendPreFader[1].load(), "the menu pick flipped aux 2");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar nativeConsoleSends { Scenario {
    "gui.native_console_sends", { "gui", "console", "aux" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleSends (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleSendsRealInput { Scenario {
    "gui.native_console_sends_real_input", { "gui", "console", "aux" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleSendsRealInput (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
