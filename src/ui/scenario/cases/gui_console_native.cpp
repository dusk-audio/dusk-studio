#include "../GuiScenarioSupport.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
std::optional<ScenarioResult> runNativeConsoleSkeleton (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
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

std::optional<ScenarioResult> runNativeConsoleGate (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");

    auto& strip = ctx.session().track (0).strip;
    ctx.keep (strip.gateEnabled);
    for (auto* value : { &strip.gateThresholdDb, &strip.gateAttackMs, &strip.gateReleaseMs })
        ctx.keep (*value);
    strip.gateEnabled.store (false);
    strip.gateThresholdDb.store (-65.0f);
    strip.gateAttackMs.store (1.0f);
    strip.gateReleaseMs.store (150.0f);
    if (const char* dir = std::getenv ("DUSKSTUDIO_SCENARIO_CAPTURE_DIR"); dir != nullptr && *dir != '\0')
    {
        auto& engine = ctx.engine();
        if (! engine.isProcessingSuspended())
        {
            engine.suspendProcessing();
            ctx.cleanup ([&engine] { engine.resumeProcessing(); });
        }
        ctx.keep (strip.meterGateInputPeak);
        strip.meterGateInputPeak.store (0.2f, std::memory_order_relaxed);
    }
    const auto focused = host.consoleFocusedStrip();
    const auto selected = host.tapeSelectedTrack();
    const bool timelineWas = host.setTimelineShown (false);
    ctx.cleanup ([&host, focused, selected, timelineWas]
    {
        if (host.panelShown ("gate-editor") == 1)
            host.panelInput ("gate-editor", "escape");
        host.setTimelineShown (timelineWas);
        host.restoreTrackFocus (selected, focused);
    });

    auto steps = std::make_shared<std::vector<Step>>();
    const auto click = [&host, &ctx] (const char* control)
    {
        ctx.expect (host.panelClick ("console", control), std::string ("the console did not expose ") + control);
    };
    const auto drag = [&host, &ctx] (const char* control, int pixels = 28, const char* panel = "console")
    {
        ctx.expect (host.panelDrag (panel, control, pixels), std::string ("the console could not turn ") + control);
    };
    const auto ready = [&host] { return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0; };
    steps->push_back ({ 0, [click] { click ("track.0.gate.in"); }, ready, "the console did not draw the gate" });
    steps->push_back ({ 0, [click] { click ("track.0.gate.threshold"); },
                        [&strip] { return strip.gateEnabled.load(); }, "the gate lamp did not engage the gate" });
    steps->push_back ({ 0, [drag] { drag ("track.0.gate.attack"); },
                        [&strip] { return strip.gateThresholdDb.load() > -59.0f; }, "THRESH did not move" });
    steps->push_back ({ 0, [drag] { drag ("track.0.gate.release"); },
                        [&strip] { return strip.gateAttackMs.load() > 2.0f; }, "ATK did not move" });
    auto frames = std::make_shared<std::uint64_t> (0);
    steps->push_back ({ 0, [&host, &ctx, frames]
    {
        captureConsole (host, ctx, "gate-engaged-full.ppm");
        *frames = host.panelFrames ("console").value_or (0);
        host.setTimelineShown (true);
    }, [&strip] { return strip.gateReleaseMs.load() > 250.0f; }, "REL did not move" });
    steps->push_back ({ 0, [&host, &ctx, click]
    {
        captureConsole (host, ctx, "gate-engaged-compact.ppm");
        ctx.expect (! host.consoleControlPoint ("track.0.gate.threshold").empty(), "compact GATE hid its threshold");
        ctx.expect (host.consoleControlPoint ("track.0.gate.attack").empty()
                    && host.consoleControlPoint ("track.0.gate.release").empty(),
                    "compact GATE showed its timing knobs");
        click ("track.0.gate.in");
    }, [&host, frames] { return host.panelFrames ("console").value_or (0) > *frames + 1; },
       "the compact console did not draw the gate" });
    steps->push_back ({ 0, [&strip, click]
    {
        strip.gateThresholdDb.store (-65.0f);
        strip.gateAttackMs.store (1.0f);
        strip.gateReleaseMs.store (150.0f);
        click ("track.0.gate.editor");
    }, [&strip] { return ! strip.gateEnabled.load(); }, "the compact gate lamp did not bypass the gate" });
    const console::EditorRef editor { console::EditorKind::channelGate, 0 };
    const auto gateShown = [&host, editor]
    {
        return host.consoleEditorOpen (editor) && host.panelShown ("gate-editor") == 1
            && host.panelFrames ("gate-editor").value_or (0) >= 2;
    };
    const auto gateClosed = [&host, editor]
    {
        return ! host.consoleEditorOpen (editor) && host.panelShown ("gate-editor") < 0
            && host.consoleCover() < 1.0e-3f;
    };
    steps->push_back ({ 0, [&host, &ctx, &strip]
    {
        ctx.expect (! strip.gateEnabled.load(), "opening the gate editor engaged the gate");
        ctx.expect (host.consoleCover() >= 0.819f, "the gate editor did not use the console's dark modal cover");
        ctx.expect (host.panelClick ("gate-editor", "in"), "the editor did not expose its lamp");
    }, gateShown, "clicking GATE did not open a console module panel" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        if (const char* dir = std::getenv ("DUSKSTUDIO_SCENARIO_CAPTURE_DIR"); dir != nullptr && *dir != '\0')
        {
            ctx.expect (host.capturePanel ("gate-editor", std::filesystem::path (dir) / "gate-dialog.ppm"),
                        "could not capture the gate editor");
            captureConsole (host, ctx, "gate-dim.ppm");
        }
        ctx.expect (host.panelClick ("gate-editor", "threshold"), "the editor did not expose its threshold");
    }, [&strip] { return strip.gateEnabled.load(); }, "the editor lamp did not engage the gate" });
    steps->push_back ({ 0, [drag] { drag ("attack", 52, "gate-editor"); },
                        [&strip] { return strip.gateThresholdDb.load() > -59.0f; }, "editor threshold did not move" });
    steps->push_back ({ 0, [drag] { drag ("release", 52, "gate-editor"); },
                        [&strip] { return strip.gateAttackMs.load() > 2.0f; }, "editor attack did not move" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelPointer ("console", "track.0.gate.in", 0.5f, true), "the console took no outside press");
    }, [&strip] { return strip.gateReleaseMs.load() > 250.0f; }, "editor release did not move" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelPointer ("console", "track.0.gate.in", 0.5f, false), "the outside press did not let go");
    }, gateClosed, "pressing outside did not dismiss the gate editor and clear its dim" });
    steps->push_back ({ 100, [&host, &ctx, &strip]
    {
        ctx.expect (strip.gateEnabled.load(), "the press that dismissed the editor also toggled the strip's lamp");
        host.setTimelineShown (false);
    } });
    steps->push_back ({ 0, [click] { click ("track.0.gate.editor"); },
                        [&host] { return ! host.consoleControlPoint ("track.0.gate.attack").empty(); },
                        "the full GATE strip did not return" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelInput ("gate-editor", "escape"), "the gate editor did not take Escape");
    }, gateShown, "the full GATE label did not open the editor" });
    steps->push_back ({ 0, [] {}, gateClosed, "Escape did not close the gate editor and clear its dim" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

std::optional<ScenarioResult> runNativeConsoleEq (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");

    using EqMode = ChannelStripParams::EqMode;
    auto& strip = ctx.session().track (0).strip;
    keepChannelEq (ctx, strip);
    strip.eqEnabled.store (false);
    strip.hpfEnabled.store (false);
    strip.eqLfBell.store (false);
    strip.lfGainDb.store (4.0f);
    strip.hmGainDb.store (-3.0f);
    strip.setEqMode (EqMode::EType);
    const auto originalScale = static_cast<float> (host.uiScale());
    const bool timelineWas = host.setTimelineShown (false);
    ctx.cleanup ([&host, &ctx, originalScale, timelineWas, editModeWas = ctx.session().editMode,
                  tapeTrack = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip()]
    {
        drainModals (host);
        ctx.session().editMode = editModeWas;
        if (host.consoleCapturesKeyboard()) host.panelInput ("console", "escape");
        host.restoreUiScale (originalScale);
        host.setTimelineShown (timelineWas);
        host.restoreTrackFocus (tapeTrack, focused);
    });
    auto frames = std::make_shared<std::uint64_t> (0);
    const auto drewSince = [&host, frames]
    {
        return host.panelFrames ("console").value_or (0) > *frames + 2;
    };
    const auto markFrames = [&host, frames] { *frames = host.panelFrames ("console").value_or (0); };

    // The readout and dial hit areas overlap at row 27 of the 42 px gain cell.
    static constexpr float kReadoutEdge = 27.0f / 42.0f;
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelPointer ("console", "track.0.eq.hm.gain", kReadoutEdge, true),
                    "the HM gain readout did not receive the press");
    }, [&host]
    {
        return host.timelineViewMatches (false) && host.panelShown ("console") == 1 && ! host.stripCompact (0)
            && ! host.consoleControlPoint ("track.0.eq.hm.gain").empty()
            && ! host.consoleControlPoint ("track.0.eq.lf.shape").empty();
    }, "the console did not draw the full EQ bands on track 1" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelPointer ("console", "track.0.eq.hm.gain", kReadoutEdge, false),
                    "the HM gain readout did not receive the release");
    } });
    steps->push_back ({ 0, [&host, &ctx, &strip]
    {
        ctx.expect (! strip.eqEnabled.load(), "opening the HM gain readout engaged the EQ");
        ctx.expect (host.panelInput ("console", "escape"), "the HM gain readout did not take Escape");
    }, [] { return activePanelInputText ("console") == "-3"; },
       "clicking just below the HM gain dial did not open its value for editing" });
    static constexpr float kFilterReadoutEdge = 21.0f / 34.0f;
    steps->push_back ({ 0, [&host, &ctx, &strip]
    {
        ctx.expect (! strip.eqEnabled.load(), "cancelling the HM gain edit engaged the EQ");
        ctx.expect (host.panelPointer ("console", "track.0.eq.hpf", kFilterReadoutEdge, true),
                    "the HP readout did not receive the press");
    }, [&host] { return ! host.consoleCapturesKeyboard(); }, "the HM gain readout kept the keyboard" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelPointer ("console", "track.0.eq.hpf", kFilterReadoutEdge, false),
                    "the HP readout did not receive the release");
    } });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelInput ("console", "escape"), "the HP readout did not take Escape");
    }, [] { return activePanelInputText ("console") == "OFF"; },
       "clicking just below the HP dial did not open its value for editing" });
    steps->push_back ({ 0, [&host, &ctx, &strip]
    {
        ctx.expect (! strip.hpfEnabled.load() && ! strip.eqEnabled.load(), "editing the HP readout engaged a filter or EQ");
        ctx.expect (host.panelClick ("console", "track.0.eq.lf.shape"), "the console has no LF shape switch on track 1");
    }, [&host] { return ! host.consoleCapturesKeyboard(); }, "the HP readout kept the keyboard" });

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
    }, [&host]
    {
        return host.panelFrames ("context-menu").value_or (2) >= 2 && host.contextMenuItemEnabled ("Reset EQ");
    }, "a right-click on the EQ header did not offer Reset EQ" });

    steps->push_back ({ 0, [&host, &ctx, &strip]
    {
        strip.hmGainDb.store (5.0f);
        ctx.expect (host.panelAltClickAsFocusLeaves ("console", "track.0.eq.hm.gain"),
                    "the console has no HM gain knob on track 1");
    }, [&host, &strip]
    {
        return ! strip.eqLfBell.load (std::memory_order_relaxed) && strip.eqEnabled.load (std::memory_order_relaxed)
            && strip.eqMode() == EqMode::GType && host.contextMenuItems().empty();
    }, "Reset EQ did not put the LF band back to a shelf, keeping the voicing and the engage switch" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.session().editMode = EditMode::Range;
        ctx.expect (host.panelKeyAsFocusLeaves ("console", "g"), "the console took no key");
    }, [&strip] { return std::abs (strip.hmGainDb.load()) < 1.0e-3f; },
       "an Alt-click drawn after the keyboard left the console did not reset the HM gain" });
    steps->push_back ({ 0, [] {}, [&ctx] { return ctx.session().editMode == EditMode::Grab; },
                        "a G drawn after the keyboard left the console did not reach the shell" });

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
                   [&host] { return host.consoleCapturesKeyboard(); }, kBoundMs);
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

// A field of the native console that types keeps every key the shell is handed
// while it does, which on Windows is every key and under X11 any the child was not
// focused to take: none of them plays, drops a marker, toggles the click or the
// timeline, opens the shortcuts, pages or moves the focus. Once the field closes
// the shell has its keys again.
std::optional<ScenarioResult> runNativeConsoleFieldKeys (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.modalStackEmpty() || host.startupDialogOpen() || ! ctx.engine().getTransport().isStopped())
        return ScenarioResult::skip ("requires a window with no modal and the transport stopped");

    auto& session = ctx.session();
    ctx.keep (session.metronomeEnabled);
    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Recording);
    ctx.cleanup ([&host, &session, name = session.track (0).name, tapeTrack = host.tapeSelectedTrack(),
                  strip = host.consoleFocusedStrip()]
    {
        drainModals (host);
        if (host.consoleCapturesKeyboard()) host.panelInput ("console", "escape");
        session.track (0).name = name;
        host.restoreTrackFocus (tapeTrack, strip);
    });

    struct Before
    {
        std::size_t markers = 0;
        bool metronome = false;
        bool timeline = false;
        int bank = 0;
        int focused = 0;
        std::string name;
    };
    auto before = std::make_shared<Before>();
    const auto typing = [&host] { return host.consoleCapturesKeyboard(); };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.consoleAccessibleAction ("track.0.name", "press"), "the console refused a press on track 1's name");
    }, [&host] { return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0; },
       "the native console never opened and drew" });

    steps->push_back ({ 100, [&host, &ctx, &session, before]
    {
        before->markers = session.getMarkers().size();
        before->metronome = session.metronomeEnabled.load (std::memory_order_relaxed);
        before->timeline = host.timelineViewMatches (true);
        before->bank = host.consoleBank();
        before->focused = host.consoleFocusedStrip();
        before->name = session.track (0).name;
        static constexpr std::array<std::pair<const char*, char>, 7> kShellKeys { {
            { "spacebar", ' ' }, { "M", 'm' }, { "C", 'c' }, { "T", 't' }, { "shift + /", '?' }, { "2", '2' },
            { "cursor right", 0 } } };
        for (const auto& [description, text] : kShellKeys)
            ctx.expect (host.pressKey (description, text),
                        std::string ("the shell did not hand ") + description + " to the console's field");
    }, typing, "a press on track 1's name did not open it for typing" });

    steps->push_back ({ 300, [&host, &ctx, &session, before]
    {
        ctx.expect (session.getMarkers().size() == before->markers, "M dropped a marker under the typing field");
        ctx.expect (ctx.engine().getTransport().isStopped(), "Space started playback under the typing field");
        ctx.expect (session.metronomeEnabled.load (std::memory_order_relaxed) == before->metronome,
                    "C toggled the click under the typing field");
        ctx.expect (host.timelineViewMatches (before->timeline), "T toggled the timeline under the typing field");
        ctx.expect (! host.shortcutsOpen(), "? opened the shortcuts under the typing field");
        ctx.expect (host.consoleBank() == before->bank, "a digit paged the console under the typing field");
        ctx.expect (host.consoleFocusedStrip() == before->focused, "Right moved the focus under the typing field");
        ctx.expect (host.consoleCapturesKeyboard(), "the shell's keys closed the console's field");
        ctx.expect (host.panelInput ("console", "escape"), "the console did not take Escape");
    } });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.pressKey ("C", 'c'), "the shell did not take C once the field closed");
    }, [&host, &session, before] { return ! host.consoleCapturesKeyboard() && session.track (0).name == before->name; },
       "Escape did not close track 1's name unchanged" });

    steps->push_back ({ 0, [] {}, [&session, before]
    {
        return session.metronomeEnabled.load (std::memory_order_relaxed) != before->metronome;
    }, "C did not toggle the click once the field had closed" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// A stage switch takes the console's window down with the console at once, closes
// the editor over it, and the console comes back under its siblings.
std::optional<ScenarioResult> runNativeConsoleStageSwitch (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.canEmbedPluginEditors() || ! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires an embeddable window with no modal");

    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Recording);
    ctx.cleanup ([&host] { host.closeStripModuleEditors (kStripIndex); });
    auto& track = ctx.session().track (kStripIndex);
    auto& mute = track.strip.mute;
    ctx.keep (mute);
    ctx.keep (track.automationMode);
    track.automationMode.store (static_cast<int> (AutomationMode::Off), std::memory_order_relaxed);
    const console::EditorRef eq { console::EditorKind::channelEq, kStripIndex };
    const auto consoleUp = [&host] { return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0; };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, eq] { host.toggleConsoleEditor (eq); }, consoleUp,
                        "the native console never opened and drew" });

    for (const auto stage : { GuiHost::Stage::Mastering, GuiHost::Stage::Aux })
    {
        const std::string named = stage == GuiHost::Stage::Mastering ? "MASTERING" : "AUX";
        steps->push_back ({ 100, [&host, &ctx, stage, named]
        {
            host.switchToStage (stage);
            ctx.expect (host.panelShown ("console") != 1, "the console stayed up over the " + named + " stage");
        }, [&host, eq] { return host.consoleEditorOpen (eq); }, "the channel EQ did not open from the console" });
        steps->push_back ({ 300, [&host, &ctx, &mute, stage]
        {
            const bool muted = mute.load (std::memory_order_relaxed);
            ctx.expect (! host.consoleAccessibleAction ("track.0.mute", "press")
                        && mute.load (std::memory_order_relaxed) == muted,
                        "an accessibility action changed mute with the console hidden");
            host.switchToStage (GuiHost::Stage::Recording);
            ctx.expect (host.panelShown ("console") == 1, "the console did not come back with the RECORDING stage");
            if (stage == GuiHost::Stage::Mastering)
                for (const auto* panel : { "mastering-page", "mastering-eq", "mastering-comp",
                                           "mastering-limiter", "mastering-phase" })
                    ctx.expect (host.panelShown (panel) != 1, std::string (panel) + " stayed up over RECORDING");
        }, [&host, eq, stage] { return host.stageViewMatches (stage) && ! host.consoleEditorOpen (eq)
            && host.consoleCover() <= 0.0f; },
           "the " + named + " stage did not come up without the channel EQ" });
        steps->push_back ({ 300, [&host, &ctx, eq, named]
        {
            ctx.expect (topmostOrUnknown (host, "console"), "the console came back from " + named + " under another window");
            host.toggleConsoleEditor (eq);
        }, consoleUp, "the console did not draw again after " + named });
    }

    steps->push_back ({ 100, [&host, &ctx]
    {
        host.switchToStage (GuiHost::Stage::Mixing);
        ctx.expect (host.panelShown ("console") == 1, "the console went down for the MIXING stage");
    }, [&host, eq] { return host.consoleEditorOpen (eq); }, "the channel EQ did not open again from the console" });
    steps->push_back ({ 0, [] {}, [&host, eq] { return ! host.consoleEditorOpen (eq) && host.panelShown ("console") == 1; },
                        "the channel EQ stayed up across the switch to MIXING" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// Ends in MIXING, so its cleanup puts the launch stage back and moves every strip's
// controls. The suite runs cases in name order, so gui.native_console_stage_put_back_drawn
// runs right after it.
std::optional<ScenarioResult> runNativeConsoleStagePutBack (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");
    if (guiStage (ctx.engine().getStage()) == GuiHost::Stage::Mixing)
        return ScenarioResult::skip ("requires a window that is not in MIXING");

    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Mixing);
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, [&host]
    {
        return host.stageViewMatches (GuiHost::Stage::Mixing) && host.panelShown ("console") == 1
            && host.nativePanelsBehind().empty();
    }, "the console never drew MIXING", {}, kSettleBoundMs });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// A case reads the console's controls where its last frame drew them, so the runner
// starts it only once every shown panel has drawn what the previous case put back.
std::optional<ScenarioResult> runNativeConsoleStagePutBackDrawn (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (host.panelShown ("console") != 1)
        return ScenarioResult::skip ("requires the console on screen");
    const auto behind = host.nativePanelsBehind();
    ctx.expect (behind.empty(), "the " + (behind.empty() ? std::string() : behind.front())
                                    + " panel had not drawn what it shows when the case began");
    return ctx.verdict();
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

const ScenarioRegistrar nativeConsoleGate { Scenario {
    "gui.native_console_gate", { "gui", "console", "gate" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleGate (host, ctx); }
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
const ScenarioRegistrar nativeConsoleFieldKeys { Scenario {
    "gui.native_console_field_keys", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleFieldKeys (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleStageSwitch { Scenario {
    "gui.native_console_stage_switch", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleStageSwitch (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleStagePutBack { Scenario {
    "gui.native_console_stage_put_back", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleStagePutBack (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleStagePutBackDrawn { Scenario {
    "gui.native_console_stage_put_back_drawn", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleStagePutBackDrawn (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
