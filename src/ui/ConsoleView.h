#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "BankMapping.h"
#include "ConsoleLayout.h"
#include "ChannelStripComponent.h"
#include "EmbeddedModal.h"
#include "MiniTimelineStrip.h"
#include "NativeEmbeddedParent.h"
#include "console/ConsoleController.h"
#include "console/ConsoleEditors.h"
#include "console/ConsoleModel.h"
#include "console/FreezePanel.h"
#include "console/HardwareInsertDialog.h"
#include "console/IoPanel.h"
#include "console/ModuleEditors.h"
#include "console/ShellServices.h"
#include "console/StripActions.h"
#include "console/StripLayout.h"
#include "console/StripServices.h"
#include "../session/Session.h"
#include "../session/TrackMove.h"
#include "../engine/AudioEngine.h"

namespace duskstudio
{
namespace console { class ConsoleAccessibility; class ConsoleSurfaceHost; }
namespace imgui { class DuskPanelWindow; }

// The console draws in one native child that fills this component. The hidden
// strips behind it host the inserts' loaders, plug-in editors and dialogs. While
// the child cannot open, this component shows its plain fill.
class ConsoleView final : public NativeChildHost
{
public:
    // Engine ref so each ChannelStripComponent gets a PluginSlot
    // reference - UI calls slot.loadFromFile etc. on message thread.
    ConsoleView (Session& session, AudioEngine& engine);
    // The controller's hooks reach the strips, so it stops before they go.
    ~ConsoleView() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;
    void parentHierarchyChanged() override;

    // Keyboard strip focus: Left/Right move the focus ring across the 24
    // strips (auto-flipping the visible bank at a boundary); the focused
    // strip becomes the A/S/X target via the same path a click uses.
    void moveFocus (int delta);
    // Rings the strip and pages the console to it when banking is active.
    // select passes it on to the strip-focus callback.
    void focusStrip (int track, bool select = true);
    int  getFocusedStrip() const noexcept { return model.focusedStrip(); }
    void restoreFocusForScenario (int track) { model.setFocusedStrip (track); repaint(); }

    // Min: VCA comp's "513 ms" / "0.2 ms" textboxes don't clip.
    static constexpr int kMinChannelWidth = consolelayout::kMinChannelWidth;
    // Min: single-row 4-knob COMP labels ("4.0:1", "AUTO", "10.0") fit.
    static constexpr int kMinBusWidth     = consolelayout::kMinBusWidth;
    // Min: with the Pultec HF split across two 2-cell rows, the widest EQ row
    // is the LF 3-cell row; "HF− ATTEN FREQ" now gets a half-strip cell so the
    // floor drops well below the old 4-cell-row constraint.
    static constexpr int kMinMasterWidth  = consolelayout::kMinMasterWidth;

    // Ref widths add ~25 px so "VCA 513 ms" / "HF BOOST FREQ" labels
    // never clip in the comfortable-default layout.
    static constexpr int kRefChannelWidth = consolelayout::kRefChannelWidth;
    static constexpr int kRefBusWidth     = consolelayout::kRefBusWidth;
    static constexpr int kRefMasterWidth  = consolelayout::kRefMasterWidth;

    // Auto-compact triggers (TIMELINE mode independent of user toggle):
    //   Height: the recording-stage module stack leaves about 185 px of
    //           visible fader travel at this boundary; below it, collapse.
    //   Width:  only fires when layout already pushed strips well below
    //           the floor. At kMin the knobs are still readable.
    static constexpr int kAutoCompactStripHeight = 820;
    static constexpr int kAutoCompactChannelWidth = consolelayout::kFullFaceChannelWidth;

    static constexpr int kStripGap     = consolelayout::kStripGap;
    static constexpr int kSectionGap   = consolelayout::kSectionGap;

    // Above this width we drop banking and show all 24 strips.
    int allTracksContentWidth() const;

    // Comfortable strips that fit at kMinChannelWidth, with the explicit
    // EightUp override once its 116 px floor is available. Buses + master
    // are always reserved. Capped at kNumTracks.
    int  channelsThatFit() const;

    // Lets the parent compute fit/numBanks for a width it's about to
    // set on the console, avoiding the one-frame stale-width race
    // during snap-resizes.
    static int channelsThatFitForWidth (int componentWidth) noexcept;

    // 1 when all fit (no banking). bankStride gives strips per non-
    // final bank; last bank may be sparse.
    int  numBanks()    const noexcept;
    int  bankStride()  const noexcept;

    static int numBanksForWidth (int componentWidth) noexcept;

    // MainComponent calls this before laying out page buttons and timeline
    // rows, so both observe the page normalised for the incoming width.
    void synchroniseBankStateForWidth (int componentWidth) noexcept;

    // Inclusive 1-based range (e.g. {1, 13} for first bank when
    // stride==13). Used by the dynamic bank-button row.
    std::pair<int, int> rangeForBank (int bankIndex) const noexcept;
    static std::pair<int, int> rangeForBankAtWidth (int bankIndex,
                                                      int componentWidth) noexcept;

    // Screen page index (0..numBanks()-1), NOT a hardware bank. The matching
    // hardware bank is derived by ConsoleBankState - see BankMapping.h.
    void setBank (int bankIndex);
    int  getBank() const noexcept { return model.page(); }

    // A track's insert, its loaders and the editors and dialogs the shell still
    // hosts for it; null out of range.
    console::InsertHosting* insertHosting (int track) const noexcept
    { return (track >= 0 && track < Session::kNumTracks) ? strips[(size_t) track].get() : nullptr; }

    // Called from MainComponent::requestQuit before systemRequestedQuit
    // so editor windows (real top-level DocumentWindows on Linux) die
    // in a quiet window rather than racing Mutter's teardown.
    void dropAllPluginEditors (NativeEditorTeardown teardown);

    // Around a track move. Before: every open automation pass on a track that
    // moves is spliced into its own lane, and every editor over a strip whose
    // track moves closes. After: those strips are built again against the
    // strips and inserts the engine now runs in their slots, fader-group drags
    // follow their members, and the focus ring follows its track. True when the
    // keyboard focus was in a strip that went.
    void closeTrackEditors (const TrackMovePlan& plan);
    bool followTrackMove (const TrackMovePlan& plan);

    // The module editors and dialogs over the console: Escape closes the top one, a
    // modal closes the editors, and a new session closes them all.
    bool openEditor (console::EditorRef editor) { return editors.open (editor); }
    bool toggleEditor (console::EditorRef editor) { return editors.toggle (editor); }
    bool editorOpen (console::EditorRef editor) const { return editors.isOpen (editor); }
    void closeEditor (console::EditorRef editor) { editors.close (editor); }
    bool closeTopEditor() { return editors.closeTopEditor(); }
    // A modal is about to show, or the stage changes. The dialogs stay up under it.
    void closeEditorsForModal() { editors.closeForModal(); }
    // Before a session load or a template apply builds this view again: the editors
    // close, and so does any menu or list the console, an editor or a dialog has up,
    // whose rows reach this view's controller and strips.
    void closeForSessionReplace();
    // A key the shell got while a field of the native console or of its panel types,
    // which on Windows is every key and elsewhere one the child was not focused to take:
    // the field's.
    bool offerKey (const std::string& description, std::uint32_t character);
    float consoleCoverForScenario() const;
    // Where the console's panel drew a control, in the top-level window: x, y.
    std::vector<int> panelControlPointForScenario (const std::string& control) const;
    // A request to the native console as assistive technology makes it.
    bool accessibleActionForScenario (const std::string& id, const std::string& action);
    console::ModuleEditors& moduleEditorsForScenario() noexcept { return moduleEditors; }
    console::IoPanel& ioPanelForScenario() noexcept { return ioPanel; }
    console::HardwareInsertDialog& hardwareInsertForScenario() noexcept { return hardwareInsert; }
    console::FreezePanel& freezeForScenario() noexcept { return freeze; }
    // A press on the track's PRINT, handled at once rather than on a later turn.
    void pressPrintForScenario (int track) { pressPrint (track); }
    // Puts the track in mode (0 mono, 1 stereo, 2 MIDI) as a pick does, then opens its
    // input settings. False when they did not open.
    bool openInputSettingsForScenario (int track, int mode);
    // The track's hardware insert panel, opened as the slot's menu opens it.
    bool openHardwareInsertForScenario (int track);
    // The panel over the track for a figure, its slot left out of hardware mode.
    bool openHardwareInsertForCapture (int track);
    void closeHardwareInsertForCapture (int track);
    // The dialog up over the console, which the shell's modal stack held before.
    std::optional<console::EditorRef> dialogForScenario() const;
    // The shell's dim is up for that editor.
    bool coveredForScenario (console::EditorRef editor) const noexcept { return coveredFor == editor; }
    console::ConsoleSurfaceHost* consoleSurfaceForScenario() const noexcept { return surfaceHost.get(); }
    // Closes the native console's window, and its next count opens fail; zero cancels.
    bool failConsoleOpensForScenario (int count);
    int consoleOpenAttemptsForScenario() const;
    bool forceCompactForScenario (bool compact) noexcept { return model.forceCompactForScenario (compact); }
    void observeMeterFramesForScenario() const;
    // The native console's tree, null until its window first opened; its model; and
    // the layout its next frame gives a track's strip.
    console::ConsoleAccessibility* consoleAccessibilityForScenario();
    const console::ConsoleModel& consoleModelForScenario() const noexcept { return model; }
    std::optional<console::ChannelLayout> channelLayoutForScenario (int track) const;

private:
    Session& sessionRef;
    AudioEngine& engineRef;

    std::array<std::unique_ptr<ChannelStripComponent>, Session::kNumTracks> strips;

public:
    // OR'd with auto-compact (engaged when window too narrow).
    void setStripsCompactMode (bool compact);

    // Swaps input/IN/ARM/PRINT for 4 AUX send knobs - tracking
    // controls only matter while recording.
    void setStripsMixingMode (bool mixing);

    // Forwards strip clicks to TapeStrip selection so A/S/X target
    // the just-touched strip even when no region was selected.
    void setOnStripFocusRequested (std::function<void (int)> cb);

private:
    // The keyboard stays with the shell under an editor opened from the console. Its
    // keys still land in the console's window: after the opening click on Windows, and
    // on X11 and Wayland for as long as the pointer rests there.
    bool keysReachShell() const override;
    bool rebuildTrackStrips (const TrackMovePlan& plan);


    std::function<void (int)> stripFocusCb;

    void applyBankChange();
    std::unique_ptr<ChannelStripComponent> makeStrip (int track);

    console::ShellServices makeShellServices();
    console::StripServices makeStripServices();
    console::StripActionHooks makeStripActionHooks();
    console::EditorBackend makeEditorBackend();
    console::IoPanelHooks makeIoPanelHooks();
    console::HardwareInsertHooks makeHardwareInsertHooks();
    console::FreezeHooks makeFreezeHooks();
    // Every dialog over the console steps aside while a modal covers the window.
    void showDialogs (bool shown);
    // The native console's own panel: the AUX sends its compact AUX pill opens,
    // or a bus's tone EQ. One is up at a time, as ConsoleEditors has it.
    bool openPanel (console::EditorRef editor);
    void closePanel();
    bool panelOpen (console::EditorRef editor) const;
    console::EditorShell makeEditorShell();
    // The dim behind the editor or panel up over the window, and the native editors it
    // hides. Only the editor it went up for takes it down again.
    void coverFor (console::EditorRef editor, float alpha);
    void uncoverFor (console::EditorRef editor);
    // Where a child of this design size sits over the window, centred, and scaled down
    // to fit when `fit` says so; the dim leaves that area to it.
    console::ChildGeometry placeChild (int width, int height, bool fit);
    // Where the console's own child sits in the window.
    console::ChildGeometry consoleGeometry() const;
    void restoreModalFocus();
    // A click on the insert slot opens the built-in unit's editor, not the hosted
    // plug-in's.
    bool insertOpensUnit (int track) const;
    // withoutSoundfont: the tracks the user has let go without their soundfont.
    void pressPrint (int track, const std::vector<int>& withoutSoundfont = {});
   #if DUSKSTUDIO_HAS_DUSK_DSP
    void* channelCompressor (int track);
   #endif
    // Runs after the console's frame, unless the console has gone by then.
    void later (std::function<void()> work);
    void syncSurface();
    float coverOverConsole() const;
    // How dark the native console draws itself under what covers it.
    float consoleDim() const;
    std::uintptr_t nativeParent() const;
    void consoleUnavailable();
    void retryConsoleIfDue();
    void dismissMenu();
    bool coveredSinceBuilt() const;
    // Not stepped aside for a surface the shell put over the window.
    bool surfaceUncovered() const;

    // Declared after the strips so the controller, whose hooks reach them, goes first.
    console::ConsoleModel model;
    console::ConsoleController controller { sessionRef, model, engineRef.getTransport(),
                                            [this] { return engineRef.getCurrentSampleRate(); } };
    console::ConsoleEditors editors { makeEditorBackend() };

    std::unique_ptr<imgui::DuskPanelWindow> panelWindow;
    std::optional<console::EditorRef> panelEditor;
    std::unique_ptr<DimOverlay> editorDim;
    PluginEditorHider editorHider;
    std::optional<console::EditorRef> coveredFor;
    // Declared after the dim, which the editors' closing takes down.
    console::ModuleEditors moduleEditors { sessionRef, engineRef, controller, makeEditorShell() };
    console::IoPanel ioPanel { sessionRef, engineRef, makeEditorShell(), makeIoPanelHooks() };
    console::HardwareInsertDialog hardwareInsert { sessionRef, engineRef, makeEditorShell(), makeHardwareInsertHooks() };
    console::FreezePanel freeze { sessionRef, engineRef, makeEditorShell(), makeFreezeHooks() };

    // The native console. The proxy carries the plug-in editor tag, so a covering
    // surface that hides editors takes the console down with them.
    platform::NativeEmbeddedParent failedParent;
    bool retryPending = false;
    std::chrono::steady_clock::time_point lastRetry {};
    bool menuOpen = false;
    float coverAlpha = 0.0f;
    // The modals already up when this view was built, as for a session loaded under
    // an alert. Each hid the editors before the proxy existed, so the console steps
    // aside for them itself.
    std::vector<std::pair<const EmbeddedModal*, unsigned long long>> builtUnder;
    NativePanelProxy surfaceProxy;
    std::unique_ptr<console::ConsoleSurfaceHost> surfaceHost;
    std::shared_ptr<char> alive = std::make_shared<char>();
    console::StripActions stripActions { sessionRef, makeStripActionHooks() };
};
} // namespace duskstudio
