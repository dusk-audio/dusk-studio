#include "../GuiScenarioSupport.h"
#include "../../../engine/builtin/BuiltinRegistry.h"
#include "../../../session/SessionSerializer.h"
#include "../../../session/TrackMove.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <functional>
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
using console::EditorKind;
using console::EditorRef;

constexpr const char* kUnit = "dusk.builtin.utility";
constexpr int kBus = 1;
constexpr int kStays = 5;
// The shell's dim floor, which every editor's dim keeps to.
constexpr float kEditorDim = 0.82f;
constexpr int kEditorBoundMs = 10000;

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

// The log tag of the plug-in editor that kind opens; empty for a panel of our own.
std::string pluginEditorTag (EditorKind kind)
{
    if (kind == EditorKind::channelEq)  return "channel-eq-editor";
    if (kind == EditorKind::masterEq)   return "master-tube-editor";
    if (kind == EditorKind::masterTape) return "tape-editor";
    const bool comp = kind == EditorKind::channelComp || kind == EditorKind::busComp || kind == EditorKind::masterComp;
    return comp ? "comp-editor" : "";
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

// Every editor the native console opens comes up over it, its window on top, while it
// stays up and dims itself, and goes on Escape, on a press on the console, on a modal, on a
// track move that takes its strip and on a new session; one on a strip that stays
// put survives the move.
std::optional<ScenarioResult> runNativeConsoleEditors (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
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
                                            { EditorKind::busComp, kBus }, { EditorKind::busEq, kBus },
                                            { EditorKind::masterEq, 0 },
                                            { EditorKind::masterComp, 0 }, { EditorKind::masterTape, 0 } };
    for (const auto editor : byEscape)
    {
        steps->push_back ({ 100, [&host, editor] { host.toggleConsoleEditor (editor); }, [&host] { return consoleUp (host); },
                            "the console did not come back" });
        const auto tag = pluginEditorTag (editor.kind);
        steps->push_back ({ 100, [&host, &ctx, editor, expectCovered, tag]
        {
            expectCovered (editor);
            ctx.expect (tag.empty() || topmostOrUnknown (host, tag), "another window covers " + named (editor));
            ctx.expect (host.pressPeerKey ("escape"), "the window did not handle Escape");
        }, [&host, isOpen = open (editor), tag]
        { return isOpen() && (tag.empty() || host.dafEditorFrames (tag).value_or (0) > 0); },
           named (editor) + " did not open from the console", {}, kEditorBoundMs });
        steps->push_back ({ 0, [] {}, closed (editor), "Escape did not close " + named (editor) });
    }

    // Escape as it lands in the console's window, which the pointer has not left.
    for (const auto editor : { EditorRef { EditorKind::channelComp, kStripIndex }, EditorRef { EditorKind::busEq, kBus },
                               EditorRef { EditorKind::masterTape, 0 } })
    {
        steps->push_back ({ 100, [&host, editor] { host.toggleConsoleEditor (editor); }, [&host] { return consoleUp (host); },
                            "the console did not come back" });
        steps->push_back ({ 100, [&host, &ctx]
        { ctx.expect (host.panelInput ("console", "escape"), "the console took no Escape"); },
                            open (editor), named (editor) + " did not open from the console", {}, kEditorBoundMs });
        steps->push_back ({ 0, [] {}, closed (editor), "Escape in the console's window did not close " + named (editor) });
    }

    // The insert slot's own click, and a press on the console beside the editor.
    const EditorRef unit { EditorKind::channelUnit, kStripIndex };
    steps->push_back ({ 100, [] {}, [&host] { return host.panelClick ("console", "track.0.insert"); },
                        "the console has no insert on track 1", {}, kSettleBoundMs });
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

// An editor opened by a click on the console, dismissed by Escape and by a press on
// the console beside it, with Space reaching the transport under it, all with the window
// system's own pointer and keyboard. The pointer rests on the console after the opening
// click, so the keys land there. Runs only with a driver sending the input, which
// DUSKSTUDIO_REAL_INPUT_DRIVER names: "x11" or "wayland".
std::optional<ScenarioResult> runNativeConsoleEditorRealInput (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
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
    goFullScreen (host);

    static constexpr int kBoundMs = 30000;
    const EditorRef unit { EditorKind::channelUnit, kStripIndex }, tape { EditorKind::masterTape, 0 };
    const auto at = [&host] (std::string control) { return [&host, control] { return host.consoleControlPoint (control); }; };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, [&host] { return goFullScreen (host) && consoleUp (host); },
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
    const auto pushEscape = [&] (EditorRef editor)
    {
        pushRealInput (ctx, *steps, "key", {}, "Escape",
                       [&host, editor] { return ! host.consoleEditorOpen (editor) && consoleUp (host); }, kBoundMs);
    };
    pushEscape (unit);
    pushRealInput (ctx, *steps, "click", at ("master.tape.editor"), "the master's TAPE label",
                   [&host, tape] { return host.consoleEditorOpen (tape); }, kBoundMs);
    auto& engine = ctx.engine();
    ctx.cleanup ([&engine] { engine.stop(); });
    const auto playing = [&engine] { return engine.getTransport().isPlaying(); };
    pushRealInput (ctx, *steps, "key", {}, "space", playing, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "space", [playing] { return ! playing(); }, kBoundMs);
    pushEscape (tape);
    pushRealInput (ctx, *steps, "click", at ("track.0.insert"), "the insert slot on track 1 again",
                   [&host, unit] { return host.consoleEditorOpen (unit); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", at ("bus:3"), "bus 4 on the console, beside the editor",
                   [&host, unit] { return ! host.consoleEditorOpen (unit) && host.panelShown ("console") == 1; }, kBoundMs);
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.consoleCover() < 1.0e-3f, "the console kept its dim after the editor closed"); } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

bool menuShows (const GuiHost& host, const std::string& text)
{
    const auto items = host.contextMenuItems();
    return std::find (items.begin(), items.end(), text) != items.end();
}

// A session load builds the console again: the menu the old one had up goes with
// it, and the new one stays stepped aside under an alert that was up before it
// existed until the alert goes.
std::optional<ScenarioResult> runNativeConsoleSessionReplace (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.canEmbedPluginEditors() || ! host.modalStackEmpty() || host.startupDialogOpen()
        || ! ctx.engine().getTransport().isStopped())
        return ScenarioResult::skip ("requires an embeddable window with no modal and the transport stopped");
    auto& session = ctx.session();
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save the session");
    ctx.cleanup ([&host, &session, originalDir]
    {
        drainModals (host);
        applySessionDirectory (session, originalDir);
    });
    ctx.cleanup ([&engine = ctx.engine()] { engine.getUndoManager().clearUndoHistory(); });

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelRightClick ("console", "track.0.name"), "the console has no name on track 1");
    }, [&host] { return consoleUp (host); }, "the native console never opened and drew" });

    steps->push_back ({ 0, [&host, &ctx, restore]
    {
        reopenSavedSession (host, restore);
        ctx.expect (host.contextMenuItems().empty(), "opening a session left the old console's menu up");
    }, [&host] { return menuShows (host, "Rename track..."); }, "a right-click on track 1's name opened no menu" });

    steps->push_back ({ 0, [&host] { host.raiseAlert ("Audio device lost", "The audio device went away."); },
                        [&host] { return consoleUp (host); }, "the console did not come back after the session opened" });

    steps->push_back ({ 100, [&host, &ctx, restore]
    {
        ctx.expect (host.panelShown ("console") != 1, "the console stayed up under the alert");
        reopenSavedSession (host, restore);
    }, [&host] { return host.modalText().rfind ("Audio device lost", 0) == 0; }, "the alert did not open" });

    steps->push_back ({ 400, [&host, &ctx]
    {
        ctx.expect (host.modalText().rfind ("Audio device lost", 0) == 0, "opening the session closed the alert");
        ctx.expect (host.panelShown ("console") != 1, "the console built under the alert drew over it");
        dismissAlert (host);
    } });

    steps->push_back ({ 0, [] {}, [&host] { return host.modalStackEmpty() && consoleUp (host); },
                        "the console did not come back once the alert closed" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// A console whose window cannot open says so once and draws nothing. A resize
// brings it back, trying at most once a second through a drag and once more after
// the drag's last change.
std::optional<ScenarioResult> runNativeConsoleUnavailable (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.canEmbedPluginEditors() || ! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires an embeddable window with no modal");
    const auto size = host.mainWindowSize();
    if (size.size() < 4 || size[0] - 80 < size[2])
        return ScenarioResult::skip ("requires a main window wider than its minimum");
    ctx.cleanup ([&host, size]
    {
        host.failConsoleOpens (0);
        drainModals (host);
        host.resizeMainWindow (size[0] - 1, size[1]);
        host.resizeMainWindow (size[0], size[1]);
    });

    struct Run
    {
        int attempts = 0;
        std::chrono::steady_clock::time_point dragStart {};
    };
    auto run = std::make_shared<Run>();
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx, run]
    {
        run->attempts = host.consoleOpenAttempts();
        ctx.expect (host.failConsoleOpens (2), "the console has no window to fail");
    }, [&host] { return consoleUp (host); }, "the native console never opened and drew" });

    steps->push_back ({ 0, [] {}, [&host] { return host.modalText().rfind ("Console unavailable", 0) == 0; },
                        "no alert said the console could not open" });

    steps->push_back ({ 1500, [&host, &ctx, run]
    {
        ctx.expect (host.modalCount() == 1, "the failed open raised more than one alert");
        ctx.expect (host.panelShown ("console") != 1, "the console drew although its window failed");
        ctx.expect (host.consoleOpenAttempts() == run->attempts + 1, "the console tried again without a resize");
        dismissAlert (host);
    } });

    steps->push_back ({ 400, [&host, &ctx, run]
    {
        ctx.expect (host.panelShown ("console") != 1, "the console drew once the alert closed, with no resize");
        ctx.expect (host.consoleOpenAttempts() == run->attempts + 1, "the console tried again when the alert closed");
    }, [&host] { return host.modalStackEmpty(); }, "the alert did not close" });

    for (int i = 0; i < 4; ++i)
        steps->push_back ({ i == 0 ? 0 : 150, [&host, run, size, i]
        {
            if (i == 0) run->dragStart = std::chrono::steady_clock::now();
            host.resizeMainWindow (size[0] - (i % 2 == 0 ? 40 : 80), size[1]);
        } });

    steps->push_back ({ 100, [&host, &ctx, run]
    {
        ctx.expect (host.modalStackEmpty(), "a failed retry raised a second alert");
        if (host.panelShown ("console") != 1)
            ctx.expect (host.consoleOpenAttempts() == run->attempts + 2,
                        "the drag's first second did not make exactly one attempt");
    } });

    steps->push_back ({ 0, [&host, &ctx, run]
    {
        ctx.expect (std::chrono::steady_clock::now() - run->dragStart >= std::chrono::milliseconds (900),
                    "the console opened sooner than its retry interval allows");
        ctx.expect (host.consoleOpenAttempts() == run->attempts + 3, "the console did not open on its third attempt");
        ctx.expect (host.modalStackEmpty(), "the console opened with an alert up");
    }, [&host] { return consoleUp (host); }, "the console did not open after the drag ended" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// A track move closes the name being typed on a strip whose track moves, so it
// cannot land on the track that takes the slot, and the menu the console has up,
// whose items act on a track by its slot; the shell gets the keyboard back.
std::optional<ScenarioResult> runNativeConsoleTrackMove (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.modalStackEmpty() || host.startupDialogOpen() || ! ctx.engine().getTransport().isStopped())
        return ScenarioResult::skip ("requires a window with no modal and the transport stopped");
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    ctx.cleanup ([&host, tapeTrack = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip()]
    {
        drainModals (host);
        if (host.consoleCapturesKeyboard()) host.panelInput ("console", "escape");
        host.restoreTrackFocus (tapeTrack, focused);
    });
    const auto names = std::make_shared<std::array<std::string, 2>> (
        std::array<std::string, 2> { session.track (0).name, session.track (1).name });
    const auto namesKept = [&session, names]
    { return session.track (0).name == (*names)[0] && session.track (1).name == (*names)[1]; };
    // Both moves run in one step, so the case never ends with the tracks swapped.
    const auto swapAndBack = [&ctx, &engine, namesKept] (const std::string& what, std::function<bool()> closed)
    {
        ctx.expect (swapFirstTracks (engine), "tracks 1 and 2 did not swap");
        ctx.expect (closed(), "the move left " + what + " up");
        ctx.expect (swapFirstTracks (engine), "tracks 1 and 2 did not swap back");
        ctx.expect (namesKept(), "the move changed the tracks' names");
    };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.consoleAccessibleAction ("track.0.name", "press"), "the console refused a press on track 1's name");
    }, [&host] { return consoleUp (host); }, "the native console never opened and drew" });

    steps->push_back ({ 100, [&host, swapAndBack]
    {
        swapAndBack ("the name being typed on track 1", [&host] { return ! host.consoleCapturesKeyboard(); });
    }, [&host] { return host.consoleCapturesKeyboard(); }, "a press on track 1's name did not open it for typing" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelRightClick ("console", "track.0.name"), "the console has no name on track 1");
    }, [&host] { return ! host.panelHasKeyboard ("console"); }, "the console kept the keyboard after the move" });

    steps->push_back ({ 0, [&host, swapAndBack]
    {
        swapAndBack ("the console's strip menu", [&host] { return host.contextMenuItems().empty(); });
    }, [&host] { return menuShows (host, "Rename track..."); }, "a right-click on track 1's name opened no menu" });

    steps->push_back ({ 0, [] {}, [&host] { return host.modalStackEmpty() && consoleUp (host); },
                        "the console did not come back after its menu closed" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// The menu bar keeps the panels visible at full brightness. A press on one
// dismisses the menu without reaching the control underneath.
std::optional<ScenarioResult> runNativePanelsUnderMenuBar (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    if (! host.modalStackEmpty() || host.startupDialogOpen() || ! transport.isStopped())
        return ScenarioResult::skip ("requires a window with no modal and the transport stopped");
    keepStage (host, ctx);
    auto timeline = std::make_shared<std::optional<bool>>();
    ctx.cleanup ([&host, timeline]
    {
        drainModals (host);
        if (*timeline) host.setTimelineShown (**timeline);
    });
    // With DUSKSTUDIO_SCENARIO_CAPTURE_DIR set on Linux, the window under each menu is
    // kept there for a reviewer to look at.
    const auto keepWindow = [&host, &ctx] (const std::string& name)
    {
       #if defined (__linux__)
        const auto* destination = std::getenv ("DUSKSTUDIO_SCENARIO_CAPTURE_DIR");
        if (destination == nullptr || *destination == '\0') return;
        const auto directory = std::filesystem::u8path (destination);
        std::error_code error;
        std::filesystem::create_directories (directory, error);
        ctx.expect (! error && host.capturePanel ("main", directory / (name + ".ppm")),
                    "could not keep the window as " + name);
       #else
        (void) host;
        (void) ctx;
        (void) name;
       #endif
    };

    const auto cover = [&host] (const std::string& panel)
    { return panel == "console" ? host.consoleCover() : host.panelCoverDim (panel); };
    const auto allShown = [&host, cover] (const std::vector<std::string>& panels)
    {
        return std::all_of (panels.begin(), panels.end(), [&host, cover] (const std::string& panel)
        {
            const float dim = cover (panel);
            return (host.panelShown (panel) == 1 || host.dafEditorFrames (panel).has_value())
                && dim >= 0.0f && dim < 1.0e-3f;
        });
    };

    auto steps = std::make_shared<std::vector<Step>>();
    const auto underMenu = [&host, &ctx, steps, keepWindow, allShown] (std::string stage, std::vector<std::string> panels,
                                                                       std::string menu)
    {
        steps->push_back ({ 0, [&host, &ctx, menu]
        { ctx.expect (host.clickMenuBar (menu), "the " + menu + " menu is unavailable"); },
            [&host, allShown, panels] { return host.modalStackEmpty() && allShown (panels); },
            "the " + stage + " panels were not up and undimmed before the " + menu + " menu opened", {}, kSettleBoundMs });
        steps->push_back ({ 0, [&host, &ctx, keepWindow, stage, menu]
        {
            if (! host.contextMenuNative())
            {
                ctx.note ("the " + menu + " menu on " + stage + " is drawn by its stand-in");
                host.closeTopModal();
                return;
            }
            const int topmost = host.panelTopmostAtCentre ("context-menu");
            ctx.expect (topmost == 1 || topmost == -2, "the " + menu + " menu is not the topmost window at its centre ("
                                                           + std::to_string (topmost) + ")");
            keepWindow (stage + "-under-" + menu + "-menu");
            ctx.expect (host.contextMenuKey ("escape"), "the " + menu + " menu took no Escape");
        }, [&host, allShown, panels]
        {
            if (host.contextMenuItems().empty()) return false;
            return ! host.contextMenuNative() || (host.panelFrames ("context-menu").value_or (0) > 0 && allShown (panels));
        }, "the " + stage + " panels did not stay visible and undimmed under the " + menu + " menu", {}, kSettleBoundMs });
        steps->push_back ({ 0, [] {}, [&host, allShown, panels] { return host.modalStackEmpty() && allShown (panels); },
                            "the " + stage + " panels were not undimmed once the menu closed", {}, kSettleBoundMs });
    };

    const std::vector<std::string> mixing { "console", "mini-timeline" };
    steps->push_back ({ 0, [&host, timeline]
    {
        host.switchToStage (GuiHost::Stage::Mixing);
        // The ribbon stands in for the tape strip while that is put away.
        *timeline = host.setTimelineShown (false);
    } });
    for (const std::string menu : { "File", "View", "Settings" })
        underMenu ("MIXING", mixing, menu);

    steps->push_back ({ 0, [] {}, [&host] { return host.clickMenuBar ("File"); },
                        "the File menu is unavailable", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.panelPointer ("console", "track.0.insert", 0.5f, true), "the console has no track.0.insert"); },
        [&host] { return ! host.contextMenuItems().empty(); }, "File did not open" });
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.panelPointer ("console", "track.0.insert", 0.5f, false), "the insert press did not let go"); },
        [&host] { return host.modalStackEmpty(); }, "a press on the console did not dismiss File" });
    steps->push_back ({ 500, [&host, &ctx]
    { ctx.expect (host.modalStackEmpty(), "the press that dismissed File also opened the insert slot"); } });

    // A press on the ribbon closes the menu and does not seek.
    auto before = std::make_shared<std::int64_t> (0);
    steps->push_back ({ 0, [&host, &ctx, &transport, before]
    {
        *before = transport.getPlayhead();
        ctx.expect (host.clickMenuBar ("Settings"), "the Settings menu is unavailable");
    }, [&host, allShown, mixing] { return host.modalStackEmpty() && allShown (mixing); },
        "the MIXING panels were not up before the press on the ribbon", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&host, &ctx, &engine, before]
    {
        if (! host.contextMenuNative())
        {
            ctx.note ("the Settings menu over the ribbon is drawn by its stand-in");
            host.closeTopModal();
            return;
        }
        const auto target = *before + static_cast<std::int64_t> (engine.getCurrentSampleRate() * 10.0);
        ctx.expect (host.clickMiniSample (target), "the mini timeline took no press");
    }, [&host, allShown]
    {
        if (host.contextMenuItems().empty()) return false;
        return ! host.contextMenuNative() || (host.panelFrames ("context-menu").value_or (0) > 0 && allShown ({ "mini-timeline" }));
    }, "the mini timeline did not stay undimmed under the Settings menu", {}, kSettleBoundMs });
    steps->push_back ({ 300, [&ctx, &transport, before]
    {
        ctx.expect (transport.getPlayhead() == *before, "the press that closed the menu moved the playhead");
    }, [&host] { return host.modalStackEmpty(); }, "a press on the mini timeline left the menu open", {},
        kSettleBoundMs });

    steps->push_back ({ 0, [&host] { host.switchToStage (GuiHost::Stage::Mastering); } });
    underMenu ("MASTERING", { "mastering-page", "mastering-eq" }, "Settings");

    // The first aux lane's own plug-in editor stays up under the menu as well.
    // The lane shown before goes back last, after its insert is cleared.
    auto originalLane = std::make_shared<int> (-1);
    ctx.cleanup ([&host, originalLane]
    {
        if (*originalLane >= 0) host.clickAuxSelector (*originalLane);
    });
    static constexpr const char* kLaneUnit = "dusk.builtin.delay";
    auto& aux = engine.getAuxLaneStrip (kAuxLane);
    const bool withEditor = host.canEmbedPluginEditors() && builtin::findUnit (kLaneUnit) != nullptr
                         && ! aux.isBuiltinLoaded (kAuxSlot) && ! aux.getPluginSlot (kAuxSlot).isLoaded()
                         && ! aux.nativeInsertRestoreFailed (kAuxSlot);
    if (withEditor)
    {
        ctx.keep (aux.insertMode[(std::size_t) kAuxSlot]);
        keepCarriedInsert (ctx, ctx.session().auxLane (kAuxLane), kAuxSlot);
        ctx.cleanup ([&host, &engine, &aux]
        {
            drainModals (host);
            engine.suspendProcessing();
            aux.unloadBuiltin (kAuxSlot);
            engine.resumeProcessing();
            if (auto* lane = host.auxLane (kAuxLane))
            {
                lane->refreshSlot (kAuxSlot);
                lane->rebuildSlots();
            }
        });
    }
    else
    {
        ctx.note ("Tape Echo 2 is not built in, the first aux insert is taken or this display "
                  "embeds no editor; the AUX leg runs without a plug-in editor");
    }
    steps->push_back ({ 0, [&host, &ctx, withEditor, originalLane]
    {
        host.switchToStage (GuiHost::Stage::Aux);
        if (const int shown = host.activeAuxLane(); shown >= 0 && shown != kAuxLane)
        {
            *originalLane = shown;
            ctx.expect (host.clickAuxSelector (kAuxLane), "the aux stage cannot show the first lane");
        }
        auto* lane = host.auxLane (kAuxLane);
        if (withEditor)
            ctx.expect (lane != nullptr && lane->loadBuiltin (kAuxSlot, kLaneUnit), "Tape Echo 2 did not load on the aux lane");
    } });
    std::vector<std::string> auxPanels { "aux-1-return", "aux-1-sources" };
    if (withEditor) auxPanels.push_back ("aux-plugin-editor");
    underMenu ("AUX", auxPanels, "Settings");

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

const ScenarioRegistrar nativeConsoleSessionReplace { Scenario {
    "gui.native_console_session_replace", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleSessionReplace (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleUnavailable { Scenario {
    "gui.native_console_unavailable", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleUnavailable (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleTrackMove { Scenario {
    "gui.native_console_track_move", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleTrackMove (host, ctx); }
} };

const ScenarioRegistrar nativePanelsUnderMenuBar { Scenario {
    "gui.native_panels_under_menu_bar", { "gui", "console", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 90000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativePanelsUnderMenuBar (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
