#include "../GuiScenarioSupport.h"
#include "../../console/ShellServices.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
// The stacking probe asks an X server, so native Wayland has no answer; elsewhere
// -2 means the display server could not say which window is on top.
bool topmostOrUnknown (GuiHost& host, const std::string& panel)
{
    if (host.nativeWaylandWindow()) return true;
    const int answer = host.panelTopmostAtCentre (panel);
    return answer == 1 || answer == -2;
}

std::optional<ScenarioResult> runNativeConsoleSkeleton (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! console::nativeConsoleRequested())
        return ScenarioResult::skip ("runs with DUSKSTUDIO_NATIVE_CONSOLE=1");
    if (! host.canEmbedPluginEditors() || ! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires an embeddable window with no modal");

    const auto originalScale = static_cast<float> (host.uiScale());
    ctx.cleanup ([&host, originalScale]
    {
        host.closeStartupDialog();
        host.restoreUiScale (originalScale);
    });

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (topmostOrUnknown (host, "console"),
                    "another window covers the console's centre");
        ctx.expect (host.openStartupDialog ({ ctx.tempDir() / "First" }, false), "the startup dialog did not open");
    }, [&host] { return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0; },
       "the native console never opened and drew" });

    steps->push_back ({ 100, [&host, &ctx, originalScale]
    {
        ctx.expect (host.panelShown ("console") == 1, "the console stepped aside for the startup dialog");
        ctx.expect (topmostOrUnknown (host, "startup"),
                    "the console stacked above the startup dialog");
        host.restoreUiScale (originalScale * 1.25f);
    }, [&host] { return host.startupDialogOpen() && host.panelFrames ("startup").value_or (0) > 0; },
       "the startup dialog never drew" });

    // X11 rebuilds a child window at a new scale, which would put it on top of its siblings.
    steps->push_back ({ 400, [&host, &ctx, originalScale]
    {
        ctx.expect (topmostOrUnknown (host, "startup"),
                    "the console rose above the startup dialog when the scale rebuilt it");
        host.closeStartupDialog();
        host.restoreUiScale (originalScale);
    }, [&host]
    {
        return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0
            && host.panelFrames ("startup").value_or (0) > 0;
    }, "the console or the startup dialog did not draw again at the new scale" });

    steps->push_back ({ 200, [&host, &ctx]
    {
        ctx.expect (host.panelClick ("console", "bus:0"), "the console did not take a click on a bus");
    }, [&host] { return ! host.startupDialogOpen() && host.panelShown ("console") == 1; },
       "the console did not come back after the startup dialog closed" });

    steps->push_back ({ 0, [] {}, [&host] { return ! host.panelHasKeyboard ("console"); },
        "the console kept the keyboard after a press" });
    steps->push_back ({ 0, [] {}, [&host] { return host.canvasHasKeyboardFocus(); },
        "the shell did not get the keyboard back after a press on the console" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

bool menuHas (const GuiHost& host, const std::string& text)
{
    const auto items = host.contextMenuItems();
    return std::find (items.begin(), items.end(), text) != items.end();
}

std::optional<ScenarioResult> runNativeConsoleStripMenu (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! console::nativeConsoleRequested())
        return ScenarioResult::skip ("runs with DUSKSTUDIO_NATIVE_CONSOLE=1");
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");

    auto& group = ctx.session().track (0).strip.faderGroupId;
    ctx.keep (group);
    group.store (0);
    ctx.cleanup ([&host, tapeTrack = host.tapeSelectedTrack(), strip = host.consoleFocusedStrip()]
    {
        drainModals (host);
        host.restoreTrackFocus (tapeTrack, strip);
    });

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelRightClick ("console", "track.0.name"), "the console has no name on track 1");
    }, [&host] { return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0; },
       "the native console never opened and drew" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.contextMenuNative(), "the strip menu was not drawn natively");
        ctx.expect (host.panelShown ("console") == 1, "the console stepped aside for its own menu");
        ctx.expect (menuHas (host, "Clone to track..."), "the strip menu has no Clone to track...");
        ctx.expect (host.clickContextMenuItem ("Fader group..."), "the strip menu has no Fader group...");
    }, [&host] { return menuHas (host, "Rename track..."); },
       "a right-click on the strip name opened no strip menu" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.clickContextMenuItem ("Group 2"), "Group 2 could not be picked");
    }, [&host] { return menuHas (host, "Group 2"); },
       "the Fader group submenu did not open" });

    steps->push_back ({ 0, [] {}, [&host, &group]
    {
        return group.load (std::memory_order_relaxed) == 2 && host.contextMenuItems().empty();
    }, "picking Group 2 did not put track 1 in fader group 2 and close the menu" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar nativeConsoleSkeleton { Scenario {
    "gui.native_console_skeleton", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleSkeleton (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleStripMenu { Scenario {
    "gui.native_console_strip_menu", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleStripMenu (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
