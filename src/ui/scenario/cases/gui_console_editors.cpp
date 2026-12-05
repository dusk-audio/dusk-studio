#include "../GuiScenarioSupport.h"
#include "../../console/ShellServices.h"
#include "../../../session/SessionSerializer.h"
#include "../../../session/TrackMove.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
using console::EditorKind;
using console::EditorRef;

constexpr const char* kUnit = "dusk.builtin.utility";
constexpr int kBus = 1;
constexpr int kStays = 5;
// The shell's dim floor, which every editor's dim keeps to.
constexpr float kEditorDim = 0.82f;

// Puts Utility in track 1's insert; the cleanup closes whatever editor the case
// left up and takes the unit out again.
std::optional<ScenarioResult> beginConsoleEditorCase (GuiHost& host, ScenarioContext& ctx)
{
    if (! host.canEmbedPluginEditors() || ! host.modalStackEmpty() || host.startupDialogOpen()
        || ! ctx.engine().getTransport().isStopped())
        return ScenarioResult::skip ("requires an embeddable window with no modal and the transport stopped");
    auto& engine = ctx.engine();
    auto& strip = engine.getChannelStrip (kStripIndex);
    if (strip.isBuiltinLoaded() || strip.getPluginSlot().isLoaded())
        return ScenarioResult::skip ("requires an empty insert on track 1");

    keepCarriedInsert (ctx, ctx.session().track (kStripIndex));
    std::string error;
    engine.suspendProcessing();
    const bool loaded = strip.loadBuiltin (kUnit, error);
    engine.resumeProcessing();
    if (! loaded) return ScenarioResult::fail ("could not load Utility: " + error);
    ctx.cleanup ([&host, &engine, tapeTrack = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip()]
    {
        drainModals (host);
        host.closeStripModuleEditors (kStripIndex);
        host.restoreTrackFocus (tapeTrack, focused);
        auto& slot = engine.getChannelStrip (kStripIndex);
        engine.suspendProcessing();
        slot.unloadBuiltin();
        engine.resumeProcessing();
    });
    return std::nullopt;
}

bool consoleUp (GuiHost& host)
{
    return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0;
}

std::string named (EditorRef editor)
{
    static const std::array<const char*, 10> names { "the channel EQ", "the channel COMP", "the unit editor",
                                                     "the SFZ Manager", "the bus COMP", "the bus EQ",
                                                     "the master Tube EQ", "the master COMP", "the master TAPE",
                                                     "the AUX sends panel" };
    return names[(size_t) editor.kind];
}

// Swaps tracks 1 and 2, which the second call puts back.
bool swapFirstTracks (AudioEngine& engine)
{
    std::array<int, Session::kNumTracks> newToOld {};
    for (int t = 0; t < Session::kNumTracks; ++t) newToOld[(size_t) t] = t;
    std::swap (newToOld[0], newToOld[1]);
    const auto plan = trackMoveFromNewToOld (newToOld);
    return plan && engine.moveTracks (*plan);
}

// Every editor the native console opens comes up over it while it stays up and
// dims itself, and goes on Escape, on a press on the console, on a modal, on a
// track move that takes its strip and on a new session; one on a strip that stays
// put survives the move.
std::optional<ScenarioResult> runNativeConsoleEditors (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! console::nativeConsoleRequested())
        return ScenarioResult::skip ("runs with DUSKSTUDIO_NATIVE_CONSOLE=1");
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save the session");
    if (auto early = beginConsoleEditorCase (host, ctx)) return early;
    ctx.cleanup ([&session, originalDir] { applySessionDirectory (session, originalDir); });
    ctx.cleanup ([&engine] { engine.getUndoManager().clearUndoHistory(); });

    auto steps = std::make_shared<std::vector<Step>>();
    const auto open = [&host] (EditorRef editor) { return [&host, editor] { return host.consoleEditorOpen (editor); }; };
    const auto closed = [&host] (EditorRef editor)
    { return [&host, editor] { return ! host.consoleEditorOpen (editor) && host.panelShown ("console") == 1; }; };
    const auto expectCovered = [&host, &ctx] (EditorRef editor)
    {
        ctx.expect (host.panelShown ("console") == 1, "the console stepped aside for " + named (editor));
        ctx.expect (host.consoleCover() >= kEditorDim - 1.0e-3f, "the console did not dim under " + named (editor));
    };

    steps->push_back ({ 0, [] {}, [&host] { return consoleUp (host); }, "the native console never opened and drew" });

    const std::vector<EditorRef> byEscape { { EditorKind::channelEq, kStripIndex }, { EditorKind::channelComp, kStripIndex },
                                            { EditorKind::busComp, kBus }, { EditorKind::masterEq, 0 },
                                            { EditorKind::masterComp, 0 }, { EditorKind::masterTape, 0 } };
    for (const auto editor : byEscape)
    {
        steps->push_back ({ 100, [&host, editor] { host.toggleConsoleEditor (editor); }, [&host] { return consoleUp (host); },
                            "the console did not come back" });
        steps->push_back ({ 100, [&host, &ctx, editor, expectCovered]
        {
            expectCovered (editor);
            ctx.expect (host.pressPeerKey ("escape"), "the window did not handle Escape");
        }, open (editor), named (editor) + " did not open from the console" });
        steps->push_back ({ 0, [] {}, closed (editor), "Escape did not close " + named (editor) });
    }

    // The bus EQ is still a JUCE panel, which the console steps aside for.
    const EditorRef busEq { EditorKind::busEq, kBus };
    steps->push_back ({ 100, [&host, busEq] { host.toggleConsoleEditor (busEq); } });
    steps->push_back ({ 100, [&host, &ctx]
    {
        ctx.expect (host.panelShown ("console") == 0, "the console stayed up over the bus EQ panel");
        ctx.expect (host.pressPeerKey ("escape"), "the window did not handle Escape");
    }, open (busEq), "the bus EQ did not open from the console" });
    steps->push_back ({ 0, [] {}, closed (busEq), "Escape did not close the bus EQ or the console did not come back" });

    // The insert slot's own click, and a press on the console beside the editor.
    const EditorRef unit { EditorKind::channelUnit, kStripIndex };
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.panelClick ("console", "track.0.insert"), "the console has no insert on track 1"); } });
    steps->push_back ({ 100, [&host, &ctx, unit, expectCovered]
    {
        expectCovered (unit);
        ctx.expect (host.panelClick ("console", "bus:3"), "the console did not take a press on bus 4");
    }, open (unit), "a click on the insert did not open the unit's editor" });
    steps->push_back ({ 0, [] {}, closed (unit), "a press on the console did not close the unit's editor" });

   #if DUSKSTUDIO_HAS_MULTISAMPLE
    const EditorRef library { EditorKind::sfzLibrary, kStripIndex };
    steps->push_back ({ 100, [&host, library] { host.toggleConsoleEditor (library); } });
    steps->push_back ({ 100, [&host, &ctx, library, expectCovered]
    {
        expectCovered (library);
        ctx.expect (host.panelClick ("console", "bus:3"), "the console did not take a press on bus 4");
    }, open (library), "the SFZ Manager did not open from the console" });
    steps->push_back ({ 0, [] {}, closed (library), "a press on the console did not close the SFZ Manager" });
   #endif

    const EditorRef comp { EditorKind::channelComp, kStripIndex };
    const EditorRef tape { EditorKind::masterTape, 0 };
    steps->push_back ({ 100, [&host, comp] { host.toggleConsoleEditor (comp); } });
    steps->push_back ({ 100, [&host, tape] { host.toggleConsoleEditor (tape); }, open (comp), "the COMP editor did not open" });
    steps->push_back ({ 100, [&host] { host.raiseAlert ("Audio device lost", "The audio device went away."); },
                        [&host, comp, tape] { return host.consoleEditorOpen (tape) && ! host.consoleEditorOpen (comp); },
                        "opening the TAPE editor did not close the COMP editor" });
    steps->push_back ({ 100, [&host] { dismissAlert (host); }, [&host, tape]
    { return ! host.consoleEditorOpen (tape) && host.modalText().rfind ("Audio device lost", 0) == 0; },
       "the alert opened with the TAPE editor still up" });

    const EditorRef moving { EditorKind::channelComp, 1 };
    const EditorRef staying { EditorKind::channelComp, kStays };
    steps->push_back ({ 100, [&host, moving] { host.toggleConsoleEditor (moving); },
                        [&host] { return host.modalStackEmpty() && consoleUp (host); }, "the alert did not close" });
    steps->push_back ({ 100, [&ctx, &engine] { ctx.expect (swapFirstTracks (engine), "tracks 1 and 2 did not swap"); },
                        open (moving), "the COMP editor on track 2 did not open" });
    steps->push_back ({ 100, [&ctx, &engine, &host, staying]
    {
        ctx.expect (swapFirstTracks (engine), "tracks 1 and 2 did not swap back");
        host.toggleConsoleEditor (staying);
    }, [&host, moving] { return ! host.consoleEditorOpen (moving); }, "the move left the COMP editor on track 2 up" });
    steps->push_back ({ 100, [&ctx, &engine] { ctx.expect (swapFirstTracks (engine), "tracks 1 and 2 did not swap"); },
                        open (staying), "the COMP editor on track 6 did not open" });
    steps->push_back ({ 300, [&ctx, &engine, &host, staying, tape]
    {
        ctx.expect (host.consoleEditorOpen (staying), "a move of tracks 1 and 2 closed the editor on track 6");
        ctx.expect (swapFirstTracks (engine), "tracks 1 and 2 did not swap back");
        host.toggleConsoleEditor (tape);
    } });

    steps->push_back ({ 100, [&host, &ctx, restore] { ctx.expect (host.openSession (restore), "the saved session did not open"); },
                        open (tape), "the TAPE editor did not open over the editor on track 6" });
    steps->push_back ({ 0, [] {}, [&host, tape] { return ! host.consoleEditorOpen (tape) && consoleUp (host); },
                        "opening a session left the TAPE editor up" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// An editor opened by a click on the console and dismissed by a press on the
// console beside it, both with the window system's own pointer, which a native
// console gets the way the user's press reaches it. Runs only with a driver sending
// the input, which DUSKSTUDIO_REAL_INPUT_DRIVER names: "x11" or "wayland".
std::optional<ScenarioResult> runNativeConsoleEditorRealInput (GuiHost& host, ScenarioContext& ctx)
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
    if (auto early = beginConsoleEditorCase (host, ctx)) return early;
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");
    ctx.cleanup ([&host, size]
    {
        if (host.fullScreen()) host.pressKey ("F11");
        host.resizeMainWindow (size[0], size[1]);
    });
    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Recording);
    if (! host.fullScreen()) host.pressKey ("F11");

    static constexpr int kBoundMs = 30000;
    const EditorRef unit { EditorKind::channelUnit, kStripIndex };
    const auto at = [&host] (std::string control) { return [&host, control] { return host.consoleControlPoint (control); }; };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, [&host] { return host.fullScreen() && consoleUp (host); },
                        "the window did not go full screen with the console up", {}, kBoundMs });
    // Under native Wayland the shell window never sees the pointer over the console's
    // child, so the driver lines up on the transport row, which is JUCE's however far
    // the first move lands from it.
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);
    pushRealInput (ctx, *steps, "click", at ("track.0.insert"), "the insert slot on track 1",
                   [&host, unit] { return host.consoleEditorOpen (unit); }, kBoundMs);
    steps->push_back ({ 300, [&host, &ctx]
    {
        ctx.expect (host.panelShown ("console") == 1, "the console stepped aside for the unit's editor");
        ctx.expect (host.consoleCover() >= kEditorDim - 1.0e-3f, "the console did not dim under the unit's editor");
    } });
    pushRealInput (ctx, *steps, "click", at ("bus:3"), "bus 4 on the console, beside the editor",
                   [&host, unit] { return ! host.consoleEditorOpen (unit) && host.panelShown ("console") == 1; }, kBoundMs);
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.consoleCover() < 1.0e-3f, "the console kept its dim after the editor closed"); } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar nativeConsoleEditors { Scenario {
    "gui.native_console_editors", { "gui", "console", "editors" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleEditors (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleEditorRealInput { Scenario {
    "gui.native_console_editor_real_input", { "gui", "console", "editors" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleEditorRealInput (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
