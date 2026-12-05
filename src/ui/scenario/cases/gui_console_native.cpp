#include "../GuiScenarioSupport.h"
#include "../../console/ShellServices.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iterator>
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

// Keeps every EQ control of a strip, so a case that resets the EQ leaves it as it was.
void keepChannelEq (ScenarioContext& ctx, ChannelStripParams& strip)
{
    for (auto* flag : { &strip.eqEnabled, &strip.eqLfBell, &strip.eqHfBell, &strip.eqDigitalMode, &strip.eqBlackMode,
                        &strip.hpfEnabled, &strip.lpfEnabled })
        ctx.keep (*flag);
    for (auto* value : { &strip.hpfFreq, &strip.lpfFreq, &strip.lfGainDb, &strip.lfFreq, &strip.lmGainDb, &strip.lmFreq,
                         &strip.lmQ, &strip.hmGainDb, &strip.hmFreq, &strip.hmQ, &strip.hfGainDb, &strip.hfFreq })
        ctx.keep (*value);
    for (auto& value : strip.digitalEq.values)
        ctx.keep (value);
}

// With DUSKSTUDIO_SCENARIO_CAPTURE_DIR set the console is kept there at each scale,
// for a reviewer to check the EQ's text and lines are drawn at the window's pixels.
void captureConsole (GuiHost& host, ScenarioContext& ctx, const std::string& name)
{
   #if defined (__linux__)
    const auto* destination = std::getenv ("DUSKSTUDIO_SCENARIO_CAPTURE_DIR");
    if (destination == nullptr || *destination == '\0') return;
    const auto directory = std::filesystem::u8path (destination);
    std::error_code error;
    std::filesystem::create_directories (directory, error);
    if (! ctx.expect (! error, "could not create the scenario capture directory: " + error.message())) return;
    ctx.expect (host.capturePanel ("console", directory / name), "could not capture the console");
   #else
    (void) host;
    (void) ctx;
    (void) name;
   #endif
}

std::optional<ScenarioResult> runNativeConsoleEq (GuiHost& host, ScenarioContext& ctx)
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

    using EqMode = ChannelStripParams::EqMode;
    auto& strip = ctx.session().track (0).strip;
    keepChannelEq (ctx, strip);
    strip.eqLfBell.store (false);
    strip.setEqMode (EqMode::EType);
    const auto originalScale = static_cast<float> (host.uiScale());
    ctx.cleanup ([&host, originalScale, tapeTrack = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip()]
    {
        drainModals (host);
        host.restoreUiScale (originalScale);
        host.restoreTrackFocus (tapeTrack, focused);
    });
    auto frames = std::make_shared<std::uint64_t> (0);
    const auto drewSince = [&host, frames]
    {
        return host.panelFrames ("console").value_or (0) > *frames + 2;
    };
    const auto markFrames = [&host, frames] { *frames = host.panelFrames ("console").value_or (0); };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelClick ("console", "track.0.eq.lf.shape"), "the console has no LF shape switch on track 1");
    }, [&host] { return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0; },
       "the native console never opened and drew" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelClick ("console", "track.0.eq.gType"), "the console has no G-Type button on track 1");
    }, [&strip]
    {
        return strip.eqLfBell.load (std::memory_order_relaxed) && strip.eqEnabled.load (std::memory_order_relaxed);
    }, "a click on the LF SHELF switch did not make the band a bell and engage the EQ" });

    steps->push_back ({ 0, [&host, &ctx, markFrames]
    {
        ctx.expect (host.panelClick ("console", "track.0.eq.graph"), "the console has no EQ graph button");
        markFrames();
    }, [&strip] { return strip.eqMode() == EqMode::GType; }, "a click on G-Type did not pick the G voicing" });

    static constexpr float kFactors[] { 1.0f, 1.5f, 2.0f };
    for (std::size_t i = 0; i < std::size (kFactors); ++i)
    {
        const float next = i + 1 < std::size (kFactors) ? originalScale * kFactors[i + 1] : originalScale;
        const auto name = "native-console-eq-" + std::to_string (static_cast<int> (kFactors[i] * 100.0f)) + ".ppm";
        steps->push_back ({ 400, [&host, &ctx, name, next, markFrames]
        {
            captureConsole (host, ctx, name);
            host.restoreUiScale (next);
            markFrames();
        }, drewSince, "the console did not draw with the EQ graph shown" });
    }

    steps->push_back ({ 200, [&host, &ctx, markFrames]
    {
        ctx.expect (host.panelClick ("console", "track.0.eq.graph"), "the EQ graph button went away");
        markFrames();
    }, drewSince, "the console did not draw again at its own scale" });

    steps->push_back ({ 600, [&host, &ctx]
    {
        ctx.expect (host.panelRightClick ("console", "track.0.eq.editor"), "the console has no EQ header on track 1");
    }, drewSince, "the console did not draw with the EQ graph hidden" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.contextMenuNative(), "the EQ menu was not drawn natively");
        ctx.expect (menuHas (host, "Black - G-series, modern"), "the EQ menu has no G-series item");
        ctx.expect (host.clickContextMenuItem ("Reset EQ"), "the EQ menu has no Reset EQ");
    }, [&host] { return menuHas (host, "Reset EQ"); }, "a right-click on the EQ header opened no EQ menu" });

    steps->push_back ({ 0, [] {}, [&host, &strip]
    {
        return ! strip.eqLfBell.load (std::memory_order_relaxed) && strip.eqEnabled.load (std::memory_order_relaxed)
            && strip.eqMode() == EqMode::GType && host.contextMenuItems().empty();
    }, "Reset EQ did not put the LF band back to a shelf, keeping the voicing and the engage switch" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// A double-click on a strip's name with the window system's own pointer opens it
// for typing, and the field stays open through the second press's release, under
// X11 and native Wayland. Runs only with a driver sending the input, which
// DUSKSTUDIO_REAL_INPUT_DRIVER names.
std::optional<ScenarioResult> runNativeConsoleRenameRealInput (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! console::nativeConsoleRequested())
        return ScenarioResult::skip ("runs with DUSKSTUDIO_NATIVE_CONSOLE=1");
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");

    auto& name = ctx.session().track (0).name;
    ctx.cleanup ([&host, &ctx, &name, was = name, tapeTrack = host.tapeSelectedTrack(),
                  focused = host.consoleFocusedStrip()]
    {
        drainModals (host);
        name = was;
        ctx.engine().getUndoManager().clearUndoHistory();
        host.restoreTrackFocus (tapeTrack, focused);
    });

    static constexpr int kBoundMs = 30000;
    const auto nameAt = [&host] { return host.consoleControlPoint ("track.0.name"); };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, [&host] { return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0; },
                        "the native console never opened and drew", {}, kBoundMs });
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);
    pushRealInput (ctx, *steps, "dclick", nameAt, "the name of track 1",
                   [&host] { return host.panelHasKeyboard ("console"); }, kBoundMs);
    // Typed after the second press has let go: a field that closed on the release
    // takes none of it, and the name stays as it was.
    pushRealInput (ctx, *steps, "type", {}, "renamed", [] { return true; }, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "Return", [&name] { return name == "renamed"; }, kBoundMs);
    steps->push_back ({ 0, [] {}, [&host] { return ! host.panelHasKeyboard ("console"); },
                        "the console kept the keyboard after the name was entered" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// A window too narrow for a page of full-face strips: the console scrolls rather than
// squeeze them, and the bar and the wheel move it with the compositor's own pointer.
std::optional<ScenarioResult> runNativeConsoleScrollRealInput (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! console::nativeConsoleRequested())
        return ScenarioResult::skip ("runs with DUSKSTUDIO_NATIVE_CONSOLE=1");
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::skip ("requires a main window");

    static constexpr int kWidth = 1000;
    ctx.cleanup ([&host, size, tapeTrack = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip()]
    {
        host.resizeMainWindow (size[0], size[1]);
        host.setMainWindowMinimumWidth (size[2]);
        host.restoreTrackFocus (tapeTrack, focused);
    });
    const auto inView = [&host] (const std::string& control)
    {
        const auto at = host.consoleControlPoint (control);
        const auto bounds = host.mainWindowSize();
        return at.size() >= 2 && bounds.size() >= 2 && at[0] >= 0 && at[0] < bounds[0];
    };

    static constexpr int kBoundMs = 30000;
    auto steps = std::make_shared<std::vector<Step>>();
    // A case before this one can leave full screen as it ends, and a native Wayland
    // compositor answers that with the window's old size after this case has asked
    // for its own.
    steps->push_back ({ 0, [&host, &ctx, size]
    {
        ctx.expect (host.setMainWindowMinimumWidth (kWidth - 100) && host.resizeMainWindow (kWidth, size[1]),
                    "the main window did not take a width of " + std::to_string (kWidth));
        host.restoreTrackFocus (host.tapeSelectedTrack(), 0);
    }, [&host] { return ! host.fullScreen(); }, "the window did not leave full screen", {}, kBoundMs });
    steps->push_back ({ 0, [] {}, [&host, inView]
    {
        return host.panelShown ("console") == 1 && inView ("strip:0") && ! inView ("master")
            && ! host.consoleControlPoint ("scroll").empty();
    }, "the narrow console did not draw its first strip with the master past its right edge and a scroll bar",
       [&host, size] { host.resizeMainWindow (kWidth, size[1]); }, kBoundMs });
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] / 2, 60 } : std::vector<int> {};
    }, kBoundMs);
    const auto thumb = [&host] { return host.consoleControlPoint ("scroll"); };
    pushRealInput (ctx, *steps, "down", thumb, "the console's scroll bar", [] { return true; }, kBoundMs);
    pushRealInput (ctx, *steps, "up", [&host]
    {
        const auto at = host.consoleControlPoint ("scroll");
        const auto bounds = host.mainWindowSize();
        return at.size() >= 2 && bounds.size() >= 2 ? std::vector<int> { bounds[0] - 20, at[1] }
                                                     : std::vector<int> {};
    }, "the right end of the scroll bar", [inView] { return inView ("master") && ! inView ("strip:0"); }, kBoundMs);
    pushRealInput (ctx, *steps, "wheel", thumb, "-10 the console's scroll bar",
                   [inView] { return inView ("strip:0") && ! inView ("master"); }, kBoundMs);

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

const ScenarioRegistrar nativeConsoleEq { Scenario {
    "gui.native_console_eq", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleEq (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleRenameRealInput { Scenario {
    "gui.native_console_rename_real_input", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleRenameRealInput (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleScrollRealInput { Scenario {
    "gui.native_console_scroll_real_input", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleScrollRealInput (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
