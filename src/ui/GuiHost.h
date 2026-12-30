#pragma once

#include "DspReadout.h"
#include "console/ConsoleEditors.h"
#include "../dsp/PhaseAnalyzer.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// What a GUI scenario is allowed to touch. Everything a case would otherwise
// reach through the component tree, expressed in std types so the cases stay
// free of the GUI framework; MainComponent implements it in GuiScenarios.cpp,
// which is the only place that knows how any of this is realised.
namespace duskstudio
{
class MultiCompStage;
}

namespace duskstudio::scenario
{
struct MiniMarkerPaint
{
    std::string name;
    std::uint32_t tickColour = 0, labelColour = 0;
    float tickHeight = 0.0f, tickWidth = 0.0f;
    int labelX = 0, labelY = 0, labelWidth = 0;
};

// One channel strip's insert.
class StripHandle
{
public:
    virtual ~StripHandle() = default;

    // Engine-side loads, so the audio thread is fenced the way the picker's are.
    virtual bool loadNativeClap (const std::filesystem::path& file,
                                 const std::string& pluginId,
                                 std::string& errorOut) = 0;
    virtual bool loadNativeLv2  (const std::filesystem::path& file,
                                 const std::string& pluginId,
                                 std::string& errorOut) = 0;
    virtual bool loadNativeVst3 (const std::filesystem::path& file,
                                 const std::string& pluginId,
                                 std::string& errorOut) = 0;
    virtual void unloadNativePlugins() = 0;

    // Repaint the insert button so the strip shows what the engine now holds.
    virtual void refreshInsertButton() = 0;

    // The insert button's text as the strip last painted it, health labels
    // included.
    virtual std::string insertLabel() const = 0;

    // True once an editor is actually up. A plug-in whose editor cannot be
    // attached leaves the modal stack carrying the alert that says so.
    virtual bool openEditor() = 0;
    virtual void closeEditor() = 0;
    virtual bool hasOpenEditor() const = 0;
    // A built-in unit's editor, which opens over the window rather than in the
    // insert's plug-in modal.
    virtual bool hasOpenBuiltinEditor() const = 0;

    // Linux CLAP only: the plug-in took the container and put no window in it.
    virtual bool pluginWindowMissing() const = 0;

    // Linux sandboxed editors: the window the child reported for the latest
    // open, and whether the X server holds it inside the open editor's window.
    virtual std::uint64_t remoteEditorReportedWindow() const = 0;
    virtual bool remoteEditorWindowEmbedded() const = 0;

    // The value behind the open editor, by control name. False when no editor
    // is up, or the plug-in has no such control.
    virtual bool readEditorControl (const std::string& name, double& valueOut) const = 0;

    // Click MUTE / SOLO as the mouse would; the click lands on a later tick.
    virtual void clickMute() = 0;
    virtual void clickSolo() = 0;
    virtual bool clickArm() = 0;
    virtual bool armLit() const = 0;
    // What the PRINT / FREEZE button reads, "PRINT (lit)" while PRINT is on.
    virtual bool clickPrint() = 0;
    virtual std::string printButton() const = 0;
    virtual bool midiActivityVisible() const = 0;
    virtual bool midiActivityLit() const = 0;
    virtual bool inputSettingsOpen() const = 0;
    // Open, and drawn rather than stepped aside for a modal over the window.
    virtual bool inputSettingsShown() const = 0;
    virtual bool openInputSettings (int mode) = 0;
    // The insert's hardware panel, opened as the slot's menu opens it.
    virtual bool openHardwareInsert() = 0;
    virtual bool hardwareInsertOpen() const = 0;
    virtual void loadBuiltin (const std::string& id) = 0;
    virtual void clickMonitor() = 0;
    virtual void clickAutomationMode() = 0;
    virtual void restoreTrackMode (int mode) = 0;
    virtual bool instrumentControlsMatch (int input, bool monitor) const = 0;
    // The mode selector shows mode, a Track::Mode, and the input rows are the ones
    // that mode uses.
    virtual bool modeControlsMatch (int mode) const = 0;
   #if defined (_WIN32) && DUSKSTUDIO_HAS_NATIVE_UI
    virtual std::function<bool()> captureBuiltinEditorHiddenProbe() const = 0;
    virtual bool builtinEditorDisposed() const = 0;
   #endif
};

// One aux lane's plug-in slots.
class AuxLaneHandle
{
public:
    virtual ~AuxLaneHandle() = default;

    virtual bool loadNativeClap (int slot, const std::filesystem::path& file,
                                 const std::string& pluginId) = 0;
    virtual void unloadSlot (int slot) = 0;

    // A built-in unit through the lane's own load path, and the unit id the
    // slot's inline editor is currently built for (empty when none is up).
    virtual bool loadBuiltin (int slot, const std::string& unitId) = 0;
    virtual std::string builtinEditorUnit (int slot) const = 0;
    // Where that editor sits, x, y, width, height, in the main window's pixels at a
    // display scale of 1; empty while none is up.
    virtual std::vector<int> builtinEditorBounds (int slot) const = 0;

    // The slot made a hardware insert, and a control of its inline panel as
    // GuiHost::hardwareInsertPoint reads one.
    virtual void openHardwareInsert (int slot) = 0;
    virtual std::vector<int> hardwareInsertPoint (int slot, const std::string& control) const = 0;
    // A control of the lane's native return strip in the main window's pixels:
    // "name", "mute", "automation", "output", "fader" or "fader.value", with
    // "@0.3" for a place along it, up the fader from its foot. Empty until the
    // strip's window is up.
    virtual std::vector<int> returnPoint (const std::string& control) const = 0;

    // The lane embeds a native editor from its slot row rather than from a
    // modal, so rebuilding the row is what tries the attach.
    virtual void rebuildSlots() = 0;
    virtual bool attachEditor (int slot) = 0;
    // Repaint one slot row, and the text its header button then carries.
    virtual void refreshSlot (int slot) = 0;
    virtual std::string slotLabel (int slot) const = 0;
    // On, the Sources panel keeps the rows each frame draws, which sourceRows reads
    // back; false while the panel is not showing.
    virtual bool captureSources (bool enabled) = 0;
    virtual std::vector<std::string> sourceRows() const = 0;
    // Whether the last frame drew a level on the lane's strip meter and on that
    // track's Sources row: 1 lit, 0 dark, -1 when either window is not up or the
    // meter not laid out to tell.
    virtual std::array<int, 2> metersDrawn (int track) const = 0;
};

class GuiHost
{
public:
    virtual ~GuiHost() = default;

    virtual const std::vector<std::string>& firstLaunchErrors() const = 0;

    // The strip and aux components only exist while their stage is up.
    enum class Stage { Recording, Mixing, Aux, Mastering };
    virtual void switchToStage (Stage) = 0;
    virtual bool clickStage (Stage) = 0;
    virtual bool stageViewMatches (Stage) const = 0;
    virtual bool stripStageControlsMatch (int index, bool mixing) const = 0;
    virtual bool pressKey (const std::string& description, char text = 0) = 0;
    virtual std::function<void()> preserveKeyboardFocus() = 0;
    virtual int consolePageCount() const = 0;
    virtual bool consolePageMatches (int index) const = 0;
    virtual bool timelineViewMatches (bool expanded) const = 0;
    using MoveResizeProbe = std::function<std::optional<bool>()>;
    virtual MoveResizeProbe captureConsoleMoveResize() const = 0;
    virtual bool stripCompact (int index) const = 0;
    // Every channel, bus and master compressor shows its gain reduction reading.
    virtual bool grMetersShown() const = 0;
    // The level text under a channel strip's send knob, as drawn.
    virtual std::string stripSendLabel (int track, int send) const = 0;
    // The text a channel strip's high- or low-pass knob shows; empty while the
    // strip is not showing.
    virtual std::optional<std::string> stripFilterText (int track, bool highPass) = 0;

    virtual bool builtinPointer (int track, const std::string& control, float position, bool pressed) = 0;
    virtual void closeBuiltin (int track) = 0;
    virtual bool openSfzLibrary (int track) = 0;
    virtual void closeSfzLibrary (int track) = 0;
    virtual bool sfzLibraryOpen (int track) const = 0;
    virtual bool sfzLibraryPointer (int track, const std::string& control, float position, bool pressed) = 0;
    virtual bool sfzLibraryInput (int track, const std::string& input) = 0;
    virtual void captureSfzLibrary (int track, const std::filesystem::path&) = 0;
    virtual void captureSfzSources (int track, bool enabled) = 0;
    virtual std::vector<std::string> sfzSourceRequests (int track) const = 0;
    // Escape at the window, sent through the display server so the message loop
    // has to reach the window system to read it. False where the platform has no
    // such route.
    virtual bool pressEscapeThroughDisplayServer() = 0;
    // A press on the dim behind a track's built-in editor, in the window's corner,
    // which the centred editor never covers. False when no editor is up.
    virtual bool clickBuiltinEditorDim (int track) = 0;
    virtual bool openAudioEditor (int track, int region) = 0;
    virtual bool clickAudioEditorButton (const std::string& name) = 0;
    // Both clicks in one call, so the pair is a double-click however slowly the editor draws.
    virtual bool doubleClickAudioEditorButton (const std::string& name) = 0;
    virtual bool clickAudioEditorSample (std::int64_t sample) = 0;
    virtual std::vector<double> audioEditorView() const = 0;
    // { marks, sampleRate }: the bar numbers or time stamps the editor's ruler drew in
    // its last frame, and the rate the editor reads time at. Empty with no editor up.
    virtual std::vector<double> audioEditorRuler() const = 0;
    virtual std::vector<int> audioEditorPoint (const std::string& kind, std::int64_t sample) const = 0;
    virtual bool audioEditorPointer (int x, int y, bool down, int modifiers = 0) = 0;
    virtual std::vector<std::int64_t> audioEditorSelection() const = 0;
    virtual std::vector<int> audioAutomationPoint (std::int64_t sample, float value) const = 0;
    // The audio editor on a track's take lanes, the way the timeline's take count opens it.
    virtual bool openAudioEditorOnTakes (int track) = 0;
    // Take ids in lane order, newest first; empty when the editor shows no lanes.
    virtual std::vector<std::uint64_t> audioEditorTakeLanes() const = 0;
    virtual std::uint64_t audioEditorCompletedFrames() const = 0;
    // In the frame audioEditorPointer takes: "lane" is a take's waveform at a timeline
    // sample; "name", "audition", "delete", "confirm" and "cancel" its header controls.
    // Empty while the lane or the control is off screen.
    virtual std::vector<int> audioEditorTakePoint (const std::string& kind, std::uint64_t take,
                                                   std::int64_t sample) const = 0;
    // Scrolls the lanes to the take's, the newest when take is 0; lands on the next frame.
    virtual bool revealAudioEditorTake (std::uint64_t take) = 0;
    // { renamingTake, confirmingDeleteTake, draggedTake, dragStart, dragEnd }.
    virtual std::vector<std::int64_t> audioEditorTakeState() const = 0;
    // The lane caption's explanation of a refused take edit; empty when none shows.
    virtual std::string audioEditorTakeNotice() const = 0;
    // Characters typed into the editor's open text field.
    virtual bool typeInAudioEditor (const std::string& text) = 0;
    // The whole take-lane caption; empty when the editor shows no lanes.
    virtual std::string audioEditorTakeCaption() const = 0;
    // Tells the editor's child it gained or lost the keyboard, as the platform does
    // when the focus moves. A Windows child never holds it, so every key reaches the
    // shell's window instead.
    virtual bool audioEditorKeyboardFocus (bool focused) = 0;
    // How often a field or menu opening in the editor has asked for the keyboard.
    virtual int audioEditorKeyboardRequests() const = 0;
    virtual bool openPiano (int track, int region) = 0;
    virtual void closePiano() = 0;
    virtual bool clickPianoControl (const std::string& name) = 0;
    virtual bool clickPianoCcToggle() = 0;
    virtual bool pianoCcPointer (std::int64_t tick, int value, bool down) = 0;
    virtual int pianoCcController() const = 0;
    virtual bool pianoNotePointer (std::int64_t tick, int pitch, bool down, int modifiers = 0) = 0;
    // The pointer over a pitch's key on the open piano roll's keyboard.
    virtual bool pianoKeyPointer (int pitch, bool down) = 0;
    virtual bool pausePianoFrames (bool paused) = 0;
    virtual std::uint64_t pianoCompletedFrames() const = 0;
    virtual std::vector<int> pianoSelection() const = 0;
    // The open piano roll's edit cursor, in ticks from the region's start; -1 when none is open.
    virtual std::int64_t pianoEditCursor() const = 0;
    virtual bool setTimelineShown (bool shown) = 0;
    virtual std::vector<double> tapeView() const = 0;
    virtual void restoreTapeView (const std::vector<double>& view) = 0;
    virtual bool tapeWheel (float fraction, float delta, bool command, bool shift) = 0;
    // Modifiers as tapeRegionPointer takes them: 1 Shift, 4 right button.
    virtual bool tapeRulerPointer (float fraction, bool down, int modifiers = 0) = 0;
    virtual std::int64_t tapeRulerSample (float fraction) const = 0;
    // The audio files whose waveform the tape strip has in memory, and the regions
    // it has painted since launch while their waveform was still to come.
    struct TapeWaveforms { int read = 0, paintedUnread = 0; };
    virtual TapeWaveforms tapeWaveforms() const = 0;
    virtual bool clickContextMenuItem (const std::string& text) = 0;
    virtual bool clickFileMenu() = 0;
    // A menu bar title by name: "File", "View" or "Settings".
    virtual bool clickMenuBar (const std::string& name) = 0;
    // True when the open menu has that row and it can be chosen; clicks nothing.
    virtual bool contextMenuItemEnabled (const std::string& text) const = 0;
    // A key at the open menu's native view: "cursor down", "return", "escape"...
    virtual bool contextMenuKey (const std::string& description) = 0;
    // Simulate loss of the menu window without picking a row or sending Escape.
    virtual bool closeContextMenuWindow() = 0;
    // True while the open menu is drawn by the native view rather than its stand-in.
    virtual bool contextMenuNative() const = 0;
    // How many menus have opened since the start, submenus not counted.
    virtual int contextMenusOpened() const = 0;
    // The middle of the open menu's row reading `text`, x then y in the main window's
    // pixels; empty when it has none that can be picked.
    virtual std::vector<int> contextMenuItemPoint (const std::string& text) const = 0;
    // True while the top modal is an alert drawn by its native view.
    virtual bool alertNative() const = 0;
    // The middle of the top alert's button by its label, or of its text field
    // ("##field"), x then y in the main window's pixels; empty when it has none.
    virtual std::vector<int> alertControlPoint (const std::string& control) const = 0;
    // What Settings > Quickstart would hand to the desktop; empty when absent.
    virtual std::filesystem::path quickstartDocument() const = 0;
    // The directory the running executable sits in; empty if the platform would not say.
    virtual std::filesystem::path executableDirectory() const = 0;
    virtual void refreshMasteringSource() = 0;
    virtual bool focusFileName() = 0;
    // The folder the topmost file browser lists; empty when none is on top.
    virtual std::filesystem::path fileBrowserFolder() const = 0;
    // True while the topmost file browser is still listing its folder.
    virtual bool fileBrowserScanning() const = 0;
    // File browsers closed while listing a folder whose scan has not stopped yet.
    virtual int retiredFileBrowserScans() const = 0;
    // File browsers not yet destroyed; a closed one lingers until the next message-loop tick.
    virtual int fileBrowserPanels() const = 0;
    // Holds, or lets go of, the file browsers' checks of a folder they are about to show.
    virtual void holdFileBrowserFolderChecks (bool held) = 0;
    virtual bool clickFileBrowserControl (bool path) = 0;
    virtual bool clickFileBrowserUp() = 0;
    // The "file:" field, editable or not.
    virtual bool clickFileBrowserFileField() = 0;
    // The top browser's control holding the keyboard: "path", "Files", "file",
    // "up", a button's text, "other", or empty when none does.
    virtual std::string fileBrowserFocus() const = 0;
    virtual std::vector<std::string> dpImportSummary() const = 0;
    virtual bool dropFilesOnTrack (int track, const std::vector<std::filesystem::path>& files) = 0;
    // Files held over the point dropFilesOnTrack drops on, then taken away:
    // the drop line's x and the pointer's, in the tape strip. The line is -1
    // when none shows; empty when the row is not on screen.
    virtual std::vector<int> tapeDropHover (int track, const std::vector<std::filesystem::path>& files) = 0;
    // The same files brought over that point and held there until tapeDropLeave:
    // the drop line's x and the pointer's, as tapeDropHover gives them.
    virtual std::vector<int> tapeDropHold (int track, const std::vector<std::filesystem::path>& files) = 0;
    // The drop line's x while files are held; -1 when none shows.
    virtual int tapeDropLine() const = 0;
    virtual void tapeDropLeave() = 0;
    // How many times the tape strip has painted; -1 without one.
    virtual int tapePaints() const = 0;
    // True while the tape strip's playhead follows the display's vblank.
    virtual bool tapePlayheadOnVBlank() const = 0;
    // The sample under the point dropFilesOnTrack drops on.
    virtual std::int64_t tapeDropPointSample (int track) const = 0;
    virtual int tapeXForSample (std::int64_t sample) const = 0;
    // Stands in for the Alt key a drop reads: true lands at the pointer, false
    // at the playhead, nullopt reads the key again.
    virtual void forceDropAtMouse (std::optional<bool> atMouse) = 0;
    virtual std::vector<std::string> confirmationText() const = 0;
    virtual std::vector<std::string> multiImportRows() const = 0;
    // Each multi-import row's destination as its dropdown shows it.
    virtual std::vector<std::string> multiImportTargetText() const = 0;
    // The single-file import target picker's rows; see ImportTargetPicker::rowsForScenario.
    virtual std::vector<std::string> importTargetRows() const = 0;
    virtual bool clickMultiImportTarget (int row) = 0;
    virtual bool captureMiniMarkers (bool enabled) = 0;
    virtual std::vector<MiniMarkerPaint> miniMarkerPaint() const = 0;
    // The sample the mini timeline's open view ends at; -1 without one.
    virtual std::int64_t miniTimelineEnd() const = 0;
    virtual bool clickMiniSample (std::int64_t sample) = 0;
    // The tooltip the mini timeline has the window show; empty while none shows.
    virtual std::string miniTimelineTooltip() const = 0;
    virtual bool clickMiniMarker (int index) = 0;
    // A key at the mini timeline's native child, as a focused child receives it.
    virtual bool pressMiniKey (const std::string& description) = 0;
    // The native panels draw every frame under the runner, which counts them. On, they
    // draw on demand as they do outside a run, and with `floor` off they also skip the
    // periodic frame. Every case that turns this on turns it off in its cleanup.
    virtual void panelFramesOnDemand (bool onDemand, bool floor) = 0;
    // Holds back the frames of the open native panel with this log tag; false while none
    // is open. Every case that holds them back lets them go in its cleanup.
    virtual bool pausePanelFrames (const std::string& logTag, bool paused) = 0;
    // Frames the open DAF editor with this log tag ("comp-editor", "channel-eq-editor",
    // "builtin-plugin-editor", ...) has completed; empty while none is open or where
    // its backend counts none.
    virtual std::optional<std::uint64_t> dafEditorFrames (const std::string& logTag) const = 0;
    // Presses the open DAF editor with this log tag has held back under a shell menu
    // since it opened; empty while none is open.
    virtual std::optional<std::uint64_t> dafEditorPressesHeld (const std::string& logTag) const = 0;
    // Frames the open native panel with this log tag ("mini-timeline", "piano-roll",
    // "mastering-eq", ...) has completed; empty while none is open.
    virtual std::optional<std::uint64_t> panelFrames (const std::string& logTag) const = 0;
    // Return the frame count and begin recording causes for the next observation.
    virtual std::uint64_t observePanelFrames (const std::string& logTag) = 0;
    // Frames drawn without a panel request since the start of this observation.
    virtual std::uint64_t panelSystemRepaints (const std::string& logTag) const = 0;
    // The first and latest frame causes in the observation, if it drew anything.
    virtual std::string panelFrameCauses (const std::string& logTag) const = 0;
    // How far that panel's last frame drawn after a rest moved Dear ImGui's clock, in
    // seconds. Cleared by the call; empty when it drew none since, or none is open.
    virtual std::optional<float> panelClockAfterRest (const std::string& logTag) = 0;
    // Input for that panel as DuskPanelWindow::inputForScenario reads it: a key,
    // "hover", "shift + hover" or "scroll-down".
    virtual bool panelInput (const std::string& logTag, const std::string& input) = 0;
    // A click on a control the open panel with this log tag reports, as its view
    // names it, after focusing its window as a press there does. False when no
    // such panel is open or it reports no such control.
    virtual bool panelClick (const std::string& logTag, const std::string& control) = 0;
    // The same with the right button, pressed and released there.
    virtual bool panelRightClick (const std::string& logTag, const std::string& control) = 0;
    // A left click there with Alt held at the press, the keyboard leaving the panel before
    // the press is drawn.
    virtual bool panelAltClickAsFocusLeaves (const std::string& logTag, const std::string& control) = 0;
    // The same for a key, as DuskPanelWindow::inputForScenario reads it.
    virtual bool panelKeyAsFocusLeaves (const std::string& logTag, const std::string& key) = 0;
    // Two left clicks there, close enough together to count as a double-click.
    virtual bool panelDoubleClick (const std::string& logTag, const std::string& control) = 0;
    // A left press at the centre of that control, moved `pixelsUp` higher and let
    // go there, as the mouse turns a knob.
    virtual bool panelDrag (const std::string& logTag, const std::string& control, int pixelsUp) = 0;
    // A left press or release at `position` down that control, the window focused
    // first as a press there does; a press while one is held moves the pointer.
    virtual bool panelPointer (const std::string& logTag, const std::string& control, float position,
                               bool pressed) = 0;
    // Characters typed into whatever field of that panel holds the keyboard.
    virtual bool panelType (const std::string& logTag, const std::string& text) = 0;
    // 1 while that panel's window is open and shown, 0 while it is open and hidden,
    // -1 while none is open.
    virtual int panelShown (const std::string& logTag) const = 0;
    // Whether that panel's native window holds the keyboard.
    virtual bool panelHasKeyboard (const std::string& logTag) const = 0;
    // Tells that panel it gained or lost the keyboard, as the platform does when the
    // focus moves.
    virtual bool panelKeyboardFocus (const std::string& logTag, bool focused) = 0;
    // Gives the main window the focus with the pointer over that panel, whose window the
    // X server then tells it has it. Empty where no X server draws the panel, else
    // whether the server took it.
    virtual std::optional<bool> focusWindowUnderPanelPointer (const std::string& logTag) = 0;
    // Whether a field in that panel is open for typing.
    virtual bool panelCapturesKeyboard (const std::string& logTag) const = 0;
    // The accessibility fixture (src/ui/a11y/AccessibilityFixture.h) centred over
    // the main window, writing into `directory`, under the panel tag "a11y-fixture".
    // False where the native UI or AccessKit is off or no native child can open.
    virtual bool openAccessibilityFixture (const std::filesystem::path& directory) = 0;
    virtual void closeAccessibilityFixture() = 0;
    // Its tree is up for assistive technology to read.
    virtual bool accessibilityFixtureReady() const = 0;
    // The probe outside the process wrote "done" into the directory.
    virtual bool accessibilityProbeFinished() const = 0;
    // What it acted on, "id<TAB>action<TAB>value" each.
    virtual std::vector<std::string> accessibilityFixtureActions() const = 0;
    virtual bool clickTimeFormat() = 0;
    // The menu bar's DSP segment, and a double-click on it.
    virtual std::string dspReadout() const = 0;
    virtual bool doubleClickDspReadout() = 0;
    // Readings the segment shows instead of the engine's until nullopt; false
    // without a status bar. The paint is the segment's strongest text pixel as
    // ARGB, 0 without a status bar.
    virtual bool pinDspReadings (std::optional<DspReadings>) = 0;
    virtual std::uint32_t dspReadoutPaint() = 0;
    // Whether the DSP segment's text fits inside the segment; false without a
    // status bar.
    virtual bool dspReadoutFits() const = 0;
    virtual bool clickRecord() = 0;
    virtual bool clickMidiMerge() = 0;
    virtual bool clickPianoMidiMerge() = 0;
    // Transport on/enabled, followed by piano-roll on/enabled; -1 until laid out.
    virtual std::array<int, 4> midiMergeControls() const = 0;
    // What keeps a click from reaching the transport's MIDI Merge toggle where it is
    // drawn, one line each: the toggle not showing, a bank, timeline-toolbar or stage
    // button laid over it, or another control under its centre. Empty when nothing does.
    virtual std::vector<std::string> midiMergeObstructions() const = 0;
    // The transport toggle's mean painted colour as ARGB, in its current state; 0
    // without a transport bar.
    virtual std::uint32_t midiMergePaint() = 0;
    virtual bool doubleClickTempo() = 0;
    virtual bool rightClickPunch() = 0;
    virtual bool focusModalTextInput() = 0;
    virtual std::string clockText() const = 0;
    // When TAP last registered a tap, in the milliseconds of the app's own tap
    // clock; 0 before any tap, -1 without a transport bar.
    virtual std::int64_t lastTapMs() const = 0;

    // Null when the index is out of range, or the stage that realises the
    // component is not the one currently shown.
    virtual StripHandle*   strip   (int index) = 0;
    virtual AuxLaneHandle* auxLane (int index) = 0;

    // A strip's automation mode as the strip itself shows it: the mode label,
    // and whether its fader takes input (READ locks it). False when that strip
    // is not built.
    enum class StripKind { Channel, Bus, Master, Aux };
    virtual bool automationView (StripKind kind, int index,
                                 std::string& label, bool& faderEnabled) = 0;
    // A named control on a strip: "name" on a channel strip,
    // "print" (PRINT / FREEZE, shown outside MIXING) on a channel strip,
    // "insert" (the slot's header button) on an aux lane, "eq" (the EQ header's label) on a bus strip,
    // "comp" (the COMP header's label) on a bus strip or the master.
    virtual bool clickStripControl (StripKind kind, int index, const std::string& control,
                                    int clicks, bool right) = 0;
    // The lane's return fader's foot and top in dB, as its last frame drew it; empty
    // before one.
    virtual std::vector<double> auxReturnRange (int lane) const = 0;
    virtual std::uint32_t tapeRegionColour (int track, int region) const = 0;
    // True when the tape strip is up and lays that audio region out on its
    // track's row.
    virtual bool tapeRegionShown (int track, int region) const = 0;
    virtual std::vector<std::string> midiBindingRows() const = 0;
    virtual bool clickMidiBindingRemove (int row) = 0;
    // The top modal's body and the window it sits in, as x, y, width, height
    // and width, height, then 1 when the window behind it is dimmed.
    virtual std::vector<int> modalLayout() const = 0;
    virtual bool clickModalBackdrop() = 0;
    virtual bool modalHasKeyboardFocus() const = 0;
    // True when the top modal's body is what the window shows at the body's centre.
    virtual bool modalBodyOnTop() const = 0;
    // The open context menu's rows in order: separators as "-", headers by
    // their text.
    virtual std::vector<std::string> contextMenuItems() const = 0;

    // pressKey and pressPeerKey tap a key: the press, then its release.
    virtual bool pressPeerKey (const std::string& description, char text = 0) = 0;
    // A key held down at the window: the first call presses it, and each further call
    // before releasePeerKey is an auto-repeat, a press with no release between, as the
    // platform delivers one.
    virtual bool holdPeerKey (const std::string& description, char text = 0) = 0;
    virtual void releasePeerKey() = 0;
    // Leaves no component holding the keyboard, as Windows leaves the window once a
    // native child takes it, so keys at the window reach the window itself. Returns
    // what gives the keyboard back.
    virtual std::function<void()> unfocusWindow() = 0;
    virtual bool clickModalAt (float xFraction, float yFraction) = 0;
    virtual bool clickFader (int index, bool readout, bool right = false) = 0;
    virtual bool faderEditing (int index) const = 0;
    virtual double faderValue (int index) const = 0;

    virtual bool openAudioSettings() = 0;
    virtual bool audioSettingsOpen() const = 0;
    virtual void closeAudioSettings (std::function<void()> afterClose = {}) = 0;
    virtual bool clickAudioSettingsControl (const std::string& control) = 0;
    virtual bool inputAudioSettings (const std::string& input) = 0;
    virtual bool pointerAudioSettings (const std::string& control, float position, bool pressed) = 0;
    virtual bool captureAudioSettings (const std::filesystem::path&) = 0;
    // The launch dialog over the running window, listing `sessions` as its
    // recents. With `runChoice` false the choice it is dismissed with is only
    // recorded, for startupChoice(): pressing Quit would otherwise end the run.
    virtual bool openStartupDialog (const std::vector<std::filesystem::path>& sessions,
                                    bool runChoice) = 0;
    virtual bool startupDialogOpen() const = 0;
    virtual bool showStartupUpdate (const std::string& tag) = 0;
    virtual void closeStartupDialog() = 0;
    // "row:N", "template:N", "tab-recent", "tab-open", "tab-new", "open" or
    // "quit", clicked where the dialog last drew it; "scroll-down" wheels the
    // list. False when the control is not on screen.
    virtual bool clickStartupControl (const std::string& control) = 0;
    virtual bool doubleClickStartupControl (const std::string& control) = 0;
    // Wheels the list by `wheel` notches, which may be a trackpad's fraction.
    virtual bool scrollStartupList (float wheel) = 0;
    virtual int startupSelectedRow() const = 0;
    // "recent:<path>", "new:<template>", "open-file", "quit" or "skip"; empty
    // until the dialog has been dismissed.
    virtual std::string startupChoice() const = 0;
    // For "audio-editor", "piano-roll", "startup", or any other open native panel by
    // the log tag panelFrames takes: { characters, without a glyph }
    // over the names the panel drew in its last frame, or { -1, -1 } while it is not
    // open.
    virtual std::array<int, 2> panelNameGlyphs (const std::string& panel) const = 0;
    // The names the same panel drew in its last frame, as drawn, one per line. Empty
    // while it is not open.
    virtual std::string panelNameText (const std::string& panel) const = 0;
    // Reads the same panel's window back into a PPM at `path`, now; "main" reads the
    // main window, embedded modals included. False while it is not open or where the
    // platform cannot read a window back.
    virtual bool capturePanel (const std::string& panel, const std::filesystem::path& path) = 0;
    virtual double uiScale() const = 0;
    virtual void restoreUiScale (float scale) = 0;
    // Whether the native panels draw Light rather than Dark. The setter switches
    // them at once and saves nothing.
    virtual bool lightAppearance() const = 0;
    virtual void setLightAppearance (bool light) = 0;
    // Peer x, y, width, height and fullscreen state.
    virtual std::vector<int> mainWindowBounds() const = 0;
    // Where the window system's pointer was last seen over the main window, in its
    // pixels: x, y.
    virtual std::vector<int> pointerInMainWindow() const = 0;
    virtual void restoreMainWindowBounds (const std::vector<int>& bounds) = 0;
    // The main window's width and height, then the smallest width and height it
    // may be sized to, all in interface units before the UI scale. Empty
    // without a window.
    virtual std::vector<int> mainWindowSize() const = 0;
    // Sizes the main window, in the units mainWindowSize gives; the runner puts the
    // launch size back after the case.
    virtual bool resizeMainWindow (int width, int height) = 0;
    // A layout probe must restore the original limit before it completes.
    virtual bool setMainWindowMinimumWidth (int width) = 0;
    virtual int tapeExpansionState() const = 0;
    virtual int timelineChaseState() const = 0;
    virtual bool openRegionEditor (int track, int region, bool midi) = 0;
    virtual int regionEditorChase() const = 0;
    virtual void closeRegionEditors() = 0;
    virtual std::array<double, 4> pianoViewport() const = 0;
    virtual std::array<int, 4> pianoOptions() const = 0;
    virtual bool scrollPiano (float delta, bool command, bool shift, bool smooth) = 0;
    virtual bool clickPianoFit() = 0;
    virtual bool focusPiano() = 0;
    virtual bool setStripCompact (int track, bool compact) = 0;
    virtual bool clickStripModule (int track, int module, bool label, bool right) = 0;
    virtual bool stripModuleEditorOpen (int track, int module) const = 0;
    // The strip name the open EQ editor is titled with.
    virtual std::string stripModuleEditorTitle (int track, int module) const = 0;
    // The native channel EQ's first frame and host parameter exchange.
    virtual bool stripEqEditorDrawn (int track) const = 0;
    virtual bool setStripEqGraphShown (int track, bool shown) = 0;
    virtual bool stripEqEditorEdit (int track, const std::string& symbol, float value) = 0;
    virtual std::optional<float> stripEqEditorShows (int track, const std::string& symbol) const = 0;
    virtual void closeStripModuleEditors (int track) = 0;
    // A key into the compressor editor or built-in unit editor the strip has open.
    virtual bool inputStripPanel (int track, const std::string& input) = 0;
    // Whether a native panel is inside its own frame now.
    virtual bool panelFrameDrawing() const = 0;
    // The master strip's TAPE split button: its label opens Tape Machine 2's own
    // editor, its status light engages the stage.
    virtual bool clickMasterTape (bool label) = 0;
    virtual bool masterTapeEditorOpen() const = 0;
    virtual bool masterTapeEditorDrawn() const = 0;
    // Works one control of the open tape editor, by its parameter symbol,
    // through the callbacks a drag in the editor calls.
    virtual bool masterTapeEdit (const std::string& paramSymbol, float value) = 0;
    virtual void closeMasterTape() = 0;
    // A compressor's editor, Multi-Comp 2's own over a dimmed window, on a channel
    // strip, a bus or the master (whose index is ignored). openCompEditor goes
    // through the strip's own open, which toggles as its COMP label does.
    virtual bool openCompEditor (StripKind kind, int index) = 0;
    virtual bool compEditorOpen (StripKind kind, int index) const = 0;
    virtual bool compEditorDrawn (StripKind kind, int index) const = 0;
    // Whether a value is being typed in the open editor.
    virtual bool compEditorTyping (StripKind kind, int index) const = 0;
    // Works one control of the open editor, by its parameter symbol, through the
    // callbacks a drag in the editor calls.
    virtual bool compEditorEdit (StripKind kind, int index, const std::string& paramSymbol, float value) = 0;
    // What the open editor was last given for that parameter; empty while none is open.
    virtual std::optional<float> compEditorShows (StripKind kind, int index,
                                                  const std::string& paramSymbol) const = 0;
    // The compressor stage the open editor draws; null while none is open.
    virtual const MultiCompStage* compEditorStage (StripKind kind, int index) const = 0;
    // The caption the open editor's own button (SIDECHAIN on a channel or a bus) was
    // last given and whether it was lit; empty and unlit while no editor is open or it
    // has not asked.
    virtual std::string compEditorButton (StripKind kind, int index) const = 0;
    virtual bool compEditorButtonLit (StripKind kind, int index) const = 0;
    // The open editor's window in the main window's pixels: x, y, width, height. Empty
    // while none is open.
    virtual std::vector<int> compEditorBounds (StripKind kind, int index) const = 0;
    virtual void closeCompEditor (StripKind kind, int index) = 0;
    // A press on the dim behind whichever compressor editor is up, in the
    // window's corner, which the centred editor never covers. False when none
    // is up.
    virtual bool clickCompEditorDim() = 0;
    // Whether any editor's or panel's dim is up over the window.
    virtual bool windowDimmed() const = 0;
    // A module editor through the call the native console's sections make, which
    // toggles as the module's label does; false with no editor up afterwards.
    virtual bool toggleConsoleEditor (console::EditorRef editor) = 0;
    virtual bool consoleEditorOpen (console::EditorRef editor) const = 0;
    // How dark the native console draws itself under what covers it.
    virtual float consoleCover() const = 0;
    // Closes the native console's window, and its next count opens fail as on a
    // display that cannot carry it; zero cancels. False without a native console.
    virtual bool failConsoleOpens (int count) = 0;
    // How many times the native console has tried to open its window.
    virtual int consoleOpenAttempts() const = 0;
    // Where the native console's last frame drew a control ("track.0.insert",
    // "bus:0"), in the main window's pixels: x, y; empty while it drew none.
    virtual std::vector<int> consoleControlPoint (const std::string& control) const = 0;
    // What the native console's control with this id reads out as its accessible value,
    // "None" or "Track 2" for a sidechain badge; empty when the console has no such control.
    virtual std::string consoleControlValue (const std::string& control) const = 0;
    // The same for a control on the panel the console has up ("hpf" on the bus
    // EQ, "send2" on the AUX sends).
    virtual std::vector<int> consolePanelControlPoint (const std::string& control) const = 0;
    // A request to the native console's tree as a screen reader makes it, "press"
    // or "showMenu" on a ConsoleSemantics id; false when the console refused it.
    virtual bool consoleAccessibleAction (const std::string& id, const std::string& action) = 0;
    // Whether a field of the native console holds the keyboard.
    virtual bool consoleCapturesKeyboard() const = 0;
    // The pointer moved onto a control of the native console with no button held;
    // false while the console does not show it or something covers it.
    virtual bool hoverConsoleControl (const std::string& control) = 0;
    // The tooltip the native console has the window show; empty while none shows.
    virtual std::string consoleTooltip() const = 0;
    // The COMP header's label on a channel strip, as the strip shows it.
    virtual std::string stripCompLabel (int track) const = 0;
    struct CompDrawing
    {
        bool framed = false, headerFits = false, choiceFits = false;
        // Distance from the right edge of the meter to the leftmost lit lamp.
        float green = 0, yellow = 0, red = 0;
    };
    virtual CompDrawing stripCompDrawing (int track) const = 0;
    // A compressor control on the face of a channel strip, a bus or the master,
    // worked through the window as the mouse works it: "handle", the threshold
    // handle on the gain-reduction meter, or the parameter symbol of a knob or of
    // LIMIT ("fet_attack", "opto_limit", "bus_makeup"). A drag presses at the
    // control's centre and lets go `pixels` higher; a click presses and lets go
    // there `clicks` times in a row. False while the control is not on screen.
    virtual bool dragStripComp (StripKind kind, int index, const std::string& control, int pixels) = 0;
    virtual bool clickStripComp (StripKind kind, int index, const std::string& control, int clicks) = 0;
    virtual bool clickInsert (int track, bool right = false) = 0;
    virtual std::vector<std::string> pickerRows (bool headers) const = 0;
    virtual bool clickPickerRow (const std::string& text) = 0;
    // Opens the insert picker on `rows` stand-in effects, long enough to scroll
    // however few plug-ins this machine has scanned.
    virtual bool openScrollingPicker (int rows) = 0;
    // The insert picker list's scroll offset and the most it can scroll; zeros
    // when no picker is up.
    virtual std::array<int, 2> pickerScroll() const = 0;
    // A wheel over the picker list in the units its window hands the view: one a
    // notch on every platform, a twentieth for each point of a macOS trackpad.
    virtual bool wheelPicker (float units) = 0;
    // A control of the picker, as PluginPickerModel's controlArea names it, in the main
    // window's pixels; empty while no picker shows it.
    virtual std::vector<int> pickerPoint (const std::string& control) const = 0;
    // What the picker's grouping button reads; empty while no picker is up.
    virtual std::string pickerGrouping() const = 0;
    // A strip's insert button in the main window's pixels; empty while it is not on screen.
    virtual std::vector<int> insertPoint (int track) const = 0;
    virtual bool clickMasteringButton (const std::string& label) = 0;
    virtual bool clickMasteringTarget() = 0;
    virtual bool masteringPhasePointer (const std::string& control, float position, bool pressed, int modifiers = 0) = 0;
    virtual void resetMasteringPhasePanel() = 0;
    virtual bool masteringPhaseCapturesKeyboard() const = 0;
    virtual bool masteringPhaseHasKeyboard() const = 0;
    virtual bool typeInMasteringPhase (const std::string& text) = 0;
    virtual const PhaseAnalyzer::Report* masteringPhaseReport() const = 0;
    virtual bool clickMasteringModulePicker() = 0;
    virtual bool masteringModulePickerShown() const = 0;
    virtual int masteringModuleIndex() const = 0;
    virtual void restoreMasteringModule (int index) = 0;
    // How many of the mastering stage's four native panels are open, or -1 when
    // this build has none. Zero while the stage is not up.
    virtual int masteringPanelsOpen() const = 0;
    // How many the stage shows side by side in this build: four, three in a build
    // without the Dusk DSP, -1 in one without native panels.
    virtual int masteringPanelsExpected() const = 0;
    // What the mastering stage does to its native panels on a press outside them
    // or the window losing the keyboard: each closes a list left open. False while
    // the stage is not up.
    virtual bool closeMasteringPanelLists() = 0;
    // The narrowest main window width at which the stage shows every module side by
    // side rather than one at a time; 0 before the stage is built.
    virtual int masteringSideBySideWidth() const = 0;
    // A press or release at a control of the mastering panel with this log tag, as
    // masteringControl names and places it; false while that control is not
    // wholly on screen. Whether that panel holds the keyboard for an open list or
    // field.
    virtual bool masteringPanelPointer (const std::string& panel, const std::string& control, float position,
                                        bool pressed, int modifiers = 0) = 0;
    virtual bool masteringPanelCapturesKeyboard (const std::string& panel) const = 0;
    // Where a press on a control of the MASTERING page lands, in modalLayout's
    // coordinates: x, y; empty while the page does not show it. The controls are
    // "load", "load-latest", "export", "rewind", "play", "stop", "reset-loudness",
    // "target", "compact-picker" and "waveform".
    virtual std::vector<int> masteringPagePoint (const std::string& control) const = 0;
    // Where that panel sits, shown or not, in modalLayout's coordinates: x, y,
    // width, height; empty for an unknown panel or a build without them.
    // "mastering-page" is the page the panels sit on.
    virtual std::vector<int> masteringPanelArea (const std::string& panel) const = 0;
    // The multiband preset the picker shows: 0 for "Select preset...", n for the
    // n-th preset.
    virtual int masteringCompPreset() const = 0;
    virtual void restoreMasteringCompPreset (int choice) = 0;
    // A double-click at a control of the multiband comp's native panel, named as
    // masteringControl names it.
    virtual bool doubleClickMasteringComp (const std::string& control) = 0;
    // Where the last frame of the mastering panel with this log tag
    // ("mastering-eq", "mastering-comp", "mastering-limiter", "mastering-phase")
    // drew that control, in the panel's pixels, while it drew all of it inside the
    // panel clear of every other control; empty otherwise, while that panel is not
    // shown, and until it has drawn twice, as a click before then is lost (see
    // DuskPanelWindow::takesPointerForScenario). The multiband's controls are its parameter symbols and the EQ's,
    // the limiter's and Phase's their session keys; each view's
    // controlPointForScenario lists the rest. The multiband's "meter_<band>" (0 to
    // 3) is that band's gain-reduction bar, from the display's top at position 0 to
    // the bar's foot at 1, while the band plays.
    virtual std::optional<std::array<float, 2>> masteringControl (const std::string& panel,
                                                                  const std::string& control,
                                                                  float position = 0.5f) const = 0;
    virtual bool typeInMasteringComp (const std::string& text) = 0;
    virtual bool masteringCompCapturesKeyboard() const = 0;
    // An open compressor editor's own window as the display server holds it:
    // on a channel strip, a bus or the master (whose index is ignored). RGB, row
    // by row, width * height * 3 bytes; `ppm` is a file it may write. Only
    // noCapture means the platform cannot read the editor back (anything but an
    // X11 window on Linux).
    struct FacePixels
    {
        enum class Status { noCapture, notShown, captureFailed, read };
        Status status = Status::noCapture;
        int width = 0, height = 0;
        std::vector<unsigned char> rgb;
    };
    virtual FacePixels compEditorPixels (StripKind kind, int index, const std::filesystem::path& ppm) = 0;
    // The left button in the same editor, through the display server as the
    // user's pointer reaches it: the pointer moves to x, y in the editor
    // window's own pixels, then the button goes down (button 1), comes up (-1)
    // or stays as it is (0), so a move between a press and a release drags.
    // False where the editor cannot be read back, or none is open.
    virtual bool compEditorPointer (StripKind kind, int index, float x, float y, int button) = 0;
    virtual std::string masteringTargetText() const = 0;
    // The Mastering page's source line, and the file its waveform was last
    // pointed at (empty once cleared). Both empty before the page is built.
    virtual std::string masteringSourceText() const = 0;
    virtual std::filesystem::path masteringWaveformFile() const = 0;
    virtual std::uint32_t masteringLoudnessColour (bool peak) const = 0;
    // What the integrated / true-peak cell shows; set on the same view tick
    // that colours it.
    virtual std::string masteringLoudnessText (bool peak) const = 0;
    virtual void restoreMasteringTarget (int index) = 0;
    virtual bool midiBindingsOpen() const = 0;
    virtual bool virtualKeyboardOpen() const = 0;
    virtual bool tunerOpen() const = 0;
    virtual bool inputVirtualKeyboard (const std::string& key) = 0;
    virtual void closeVirtualKeyboard() = 0;
    // The transport bar's keyboard button, pressed the way its click handler runs.
    virtual bool clickVirtualKeyboardButton() = 0;
    // A press on the dim behind the keyboard, in the window's corner. False when the
    // keyboard is not up.
    virtual bool clickVirtualKeyboardDim() = 0;
    // The main canvas, the window's own shortcut handler, holds the keyboard.
    virtual bool canvasHasKeyboardFocus() const = 0;

    virtual bool meterClip (int index) = 0;
    // Repaints and text refreshes the console's meters and strips have asked for
    // since launch.
    virtual std::uint64_t meterRepaintRequests() const = 0;
    // Display-only timers, the gain-reduction and VU meters' and the mini
    // timeline's, running now. Each stops while its component is hidden.
    virtual int meterTimersRunning() const = 0;
    // Whether the timer that refreshes what a view draws runs now: "tape" for
    // the tape strip, "mini-timeline" for the ribbon that stands in for it,
    // "mastering" for the MASTERING page, "waveform" for its overview. False
    // for a view not built yet.
    virtual bool viewRefreshRunning (const std::string& view) const = 0;
    // Whether a channel strip's gain-reduction meter has its timer running;
    // nullopt without the strip.
    virtual std::optional<bool> stripMeterTimerRunning (int track) const = 0;
    // The window as the display server holds it, read back into `ppm`: of a
    // Channel strip's input meter (its lower part, where a decay ends) or an
    // Aux lane's strip meter (below its -20 dB tick), how many pixels are lit,
    // and the meter's height in pixels. Only noCapture means the
    // platform cannot read a window back (anything but an X11 window on
    // Linux); notShown and captureFailed are failures wherever it can.
    struct MeterRest
    {
        enum class Status { noCapture, notShown, captureFailed, read };
        Status status = Status::noCapture;
        int lit = 0, height = 0;
    };
    virtual MeterRest meterRestPixels (StripKind kind, int index,
                                       const std::filesystem::path& ppm) = 0;
    virtual bool openMidiIo (int index) = 0;
    virtual bool clickMidiSelector (int index, int kind) = 0;
    virtual std::string midiSelectorText (int index, int kind) const = 0;
    // The middle of the strip's I/O button ("button"), the left end of its open input
    // settings' title ("title"), or a row's box by control name ("mode", "input",
    // "input_r", "midi_port", "channel", "midi_out"), x then y in the main window's
    // pixels; empty when it is not showing.
    virtual std::vector<int> ioControlPoint (int index, const std::string& control) const = 0;
    // A control of the strip's open hardware insert panel, by hwinsert::controlName,
    // "title", or "focus" for the one the keyboard focus ring is on, with "@<fraction>"
    // for a point at that fraction across it; as ioControlPoint.
    virtual std::vector<int> hardwareInsertPoint (int index, const std::string& control) const = 0;
    // A part of the strip's open freeze panel, by freeze::controlNamed or "focus" for its
    // button while the focus ring is on it; as ioControlPoint.
    virtual std::vector<int> freezePoint (int index, const std::string& control) const = 0;
    // A press on the strip's PRINT, handled at once rather than on a later turn.
    virtual void pressStripPrint (int index) = 0;

    virtual bool groupChipView (int index, std::string& text, int& master, bool& filled) = 0;

    virtual bool canEmbedPluginEditors() const = 0;
    virtual bool nativeWaylandWindow() const = 0;
    virtual bool modalHasSeparateX11Peer() const = 0;
    virtual bool modalStackEmpty() const = 0;
    // Frames the main window has painted so far.
    virtual std::uint64_t windowFramesPainted() const = 0;
    // Moves the pointer, no button held, onto the centre of a showing control in
    // the main window that has a tooltip (true) or onto a point whose control has
    // none (false). False when the window has no such place.
    virtual bool hoverForTooltip (bool withTip) = 0;
    virtual bool tooltipShowing() const = 0;
    virtual int modalCount() const = 0;
    virtual std::string modalText() const = 0;
    virtual bool clickModalButton (const std::string& label) = 0;
    // That button of the top modal, or of the master export's progress, in the main
    // window's pixels; empty while there is none.
    virtual std::vector<int> modalButtonPoint (const std::string& label) const = 0;
    virtual void openAbout() = 0;
    virtual bool shortcutsOpen() const = 0;
    // The open Keyboard Shortcuts panel's width and height, the row height it drew
    // at, its full and its smallest row height, then x, y, width and height of each
    // row in the panel. Empty when closed.
    virtual std::vector<int> shortcutsLayout() const = 0;
    virtual void startMixdown() = 0;
    virtual bool fullScreen() const = 0;
    virtual int activeAuxLane() const = 0;
    virtual bool clickAuxSelector (int index) = 0;
    virtual bool auxLaneLayoutMatches (int index) const = 0;
    virtual bool accessibleControl (const std::string& title, std::string& value, std::string& help) = 0;
    virtual bool setAccessibleValue (const std::string& title, const std::string& value) = 0;
    // The text a titled slider's value box shows, as drawn: "<missing>" when no
    // control carries the title, "<no value box>" when it has none.
    virtual std::string valueBoxText (const std::string& title) = 0;
    // A titled knob's place on its travel, 0 to 1: read, or turned to through
    // the slider's own travel and set as its accessible value. nullopt and
    // false when no slider carries the title.
    virtual std::optional<double> knobTravelPosition (const std::string& title) = 0;
    virtual bool turnKnobTo (const std::string& title, double position) = 0;
    virtual bool clickTitledControl (const std::string& title, bool right) = 0;
    // One pointer edge on a titled control, so a scenario can hold it down.
    virtual bool pressTitledControl (const std::string& title, bool down) = 0;
    virtual bool loadMasteringFile (const std::filesystem::path& path) = 0;
    virtual bool clickMasteringWaveform (float fraction) = 0;
    virtual void openPianoRoll (int track, int region) = 0;
    virtual bool doubleClickMidiRegion (int track, int region) = 0;
    virtual int pianoRollRegion() const = 0;
    virtual bool pianoRollOpen() const = 0;
    // How many notes the open piano roll shows in a pitch's row, counted in the
    // window's pixels as the display server holds them, so a roll that never
    // repainted still shows what it last drew. `scratch` is a file it may write.
    // -1 when the window cannot be read back (no roll, or not Linux).
    virtual int pianoRowOnScreen (int pitch, const std::filesystem::path& scratch) = 0;
    virtual int pianoLaneValueOnScreen (bool cc, std::int64_t tick, const std::filesystem::path& scratch) = 0;
    // The brightest channel value drawn inside a piano-roll toolbar control, so
    // a control that ignores clicks but still draws lit is caught. -1 as above.
    virtual int pianoControlPeakOnScreen (const std::string& control, const std::filesystem::path& scratch) = 0;
    virtual bool clickPianoGrid (std::int64_t tick, int pitch) = 0;
    virtual bool dragPianoVelocity (std::int64_t tick, float fraction) = 0;
    virtual bool resizePianoVelocity (int pixels) = 0;
    virtual bool wheelPianoVelocity (float delta) = 0;
    virtual int pianoVelocityHeight() const = 0;
    virtual bool togglePianoCc() = 0;
    virtual bool dragPianoCc (std::int64_t tick, float fraction) = 0;
    virtual bool resizePianoCc (int pixels) = 0;
    virtual int pianoCcHeight() const = 0;
    virtual void closePianoRoll() = 0;
    virtual bool pressPianoRollKey (const std::string& description) = 0;
    // Queued into the native child; pressPianoRollKey applies edits synchronously.
    virtual bool inputPianoRoll (const std::string& description) = 0;
    virtual bool pianoKeyboardFocus (bool focused) = 0;
    // Includes the deferred close, until the native child is gone.
    virtual bool pianoNativeWindowOpen() const = 0;
    // Whether the native window of "piano-roll" or "virtual-keyboard" drops the
    // system's key auto-repeat: 1 when it does, 0 when held keys reach it as fresh
    // presses, -1 when that panel has no window up.
    virtual int panelKeyRepeat (const std::string& panel) const = 0;
    // Whether the display server stacks that panel's native window topmost at its own
    // centre: 1 when it does, 0 when another window covers it there, -1 when that
    // panel has no window up, -2 when the platform cannot say. "piano-roll",
    // "virtual-keyboard" or the log tag of any other open native panel or DAF editor.
    virtual int panelTopmostAtCentre (const std::string& panel) const = 0;
    // The dim the last frame of the open native panel with this log tag drew over
    // itself for a surface its owner put over it: 0 for none, -1 when no such panel
    // is open. For a plug-in editor, the dim it was last handed.
    virtual float panelCoverDim (const std::string& panel) const = 0;
    virtual bool doubleClickAudioRegion (int track, int region) = 0;
    // Modifiers as pianoNotePointer takes them: 1 Shift, 2 Cmd/Ctrl.
    virtual bool clickAudioRegion (int track, int region, bool right = false, int modifiers = 0) = 0;
    virtual bool clickMidiRegion (int track, int region, bool right = false) = 0;
    // Presses a region's middle and drags it `pixels` to the right.
    virtual bool dragTapeRegion (int track, int region, bool midi, int pixels) = 0;
    virtual std::vector<int> tapeRegionPoint (int track, int region, const std::string& kind) const = 0;
    // Window coordinates; modifiers: 1 Shift, 2 Cmd/Ctrl, 4 right button, 8 Alt.
    virtual bool tapeRegionPointer (int x, int y, bool down, int modifiers = 0) = 0;
    virtual bool tapeRegionDragActive() const = 0;
    // The take-count badge in a track's label cell, as drawn ("3 takes"), and
    // one or more clicks on it. Empty text and false when that track shows no badge.
    virtual std::string tapeTakeBadgeText (int track) const = 0;
    virtual bool clickTapeTakeBadge (int track, int clicks = 1) = 0;
    // A marker pill in the tape ruler: clicked, or dragged to a ruler fraction.
    virtual bool clickTapeMarker (int index, bool right) = 0;
    // Where clickTapeMarker clicks, x then y in the main window's pixels; empty
    // without that marker or with the timeline folded.
    virtual std::vector<int> tapeMarkerPoint (int index) const = 0;
    virtual bool dragTapeMarker (int index, float toFraction) = 0;
    // A track's name in the tape strip's label column, clicked once or
    // double-clicked, with modifiers as pianoNotePointer takes them (1 Shift,
    // 2 Cmd/Ctrl, 4 right button). False when that row is not on screen.
    virtual bool clickTapeTrackName (int track, int clicks, int modifiers = 0) = 0;
    // Where clickTapeTrackName clicks, x then y in the main window's pixels; empty
    // when that row is not on screen.
    virtual std::vector<int> tapeTrackNamePoint (int track) const = 0;
    // The track whose row the open name editor sits on; -1 when none is open.
    virtual int tapeNameEditorTrack() const = 0;
    virtual int tapeSelectedTrack() const = 0;
    // Every track the tape strip lights as selected, ascending.
    virtual std::vector<int> tapeSelectedTracks() const = 0;
    // Where a track's row sits in the window, as a y; -1 when the row is not shown.
    virtual int tapeTrackRowY (int track) const = 0;
    // Presses a track's name and drags it to the gap before the gap-th shown
    // row (the row count is the gap after the last), releasing there unless
    // release is false. False when either point is not on screen.
    virtual bool dragTapeTrackName (int track, int gap, bool release = true) = 0;
    // Lets go of a name drag in the gap-th gap. With that gap off screen it
    // lets go where the drag went down, and returns false.
    virtual bool releaseTapeTrackName (int gap) = 0;
    // A click on a track's name whose pointer drifts `pixels` down while held.
    virtual bool nudgeTapeTrackName (int track, int pixels) = 0;
    // The window y of the line a name drag would drop on; -1 when none shows.
    virtual int tapeMoveLineY() const = 0;
    // The strip carrying the console's focus ring, -1 when none does.
    virtual int consoleFocusedStrip() const = 0;
    // The page of strips the console shows, 0 for the first; -1 with no console.
    virtual int consoleBank() const = 0;
    // Puts back the selected track and the focused strip a click on a strip
    // moved, as tapeSelectedTrack and consoleFocusedStrip read them before it.
    virtual void restoreTrackFocus (int tapeTrack, int consoleStrip) = 0;
    // What a channel strip's input selector shows; empty when it is not built.
    virtual std::string stripInputText (int track) const = 0;
    // The console strips whose insert is not the one the engine runs in their
    // slot, ascending.
    virtual std::vector<int> consoleStripsOffTheirSlot() const = 0;
    virtual bool audioEditorOpen() const = 0;
    virtual int audioEditorRegion() const = 0;
    // The track the open editor edits, -1 when none is open.
    virtual int audioEditorTrack() const = 0;
    virtual bool clickAudioEditorWaveform() = 0;
    virtual void closeAudioEditor() = 0;
    virtual bool pressAudioEditorKey (const std::string& description) = 0;
    virtual bool clickOutsideAudioEditor() = 0;
    // Dismiss the newest modal - the alert a deliberately failing open raised.
    virtual void closeTopModal() = 0;
    // An alert over the main window, the way the engine's own reports raise one.
    virtual void raiseAlert (const std::string& title, const std::string& message) = 0;

    // One tick of the autosave heartbeat, as its timer runs it.
    virtual void autosaveTick() = 0;
    virtual bool autosaveRunning() const = 0;
    // The latch a quit's Save sets while it holds the audio callback off.
    virtual bool engineDetached() const = 0;
    // Drops a quit or a startup pick still waiting on a dialog that was closed
    // without an answer, which then never hears back: the audio and the autosave
    // the quit held come back, and the pick stops waiting to bring the startup
    // dialog back.
    virtual void abandonPendingFlows() = 0;
    // Whether the session was opened from or saved to its folder, which is
    // what lets Save write in place rather than ask where.
    virtual bool sessionOnDisk() const = 0;
    // Closing the notepad after typing text into it, without the native editor.
    // False when the notes could not be saved.
    virtual bool closeNotepadAfterTyping (const std::string& text) = 0;
    // A fresh never-saved session in the folder launch would pick under parent.
    virtual void startUnsavedSessionIn (const std::filesystem::path& parent) = 0;
    // The titlebar X, which commits a take still recording before it decides.
    // False, with nothing asked, when there are no unsaved changes: that quit
    // would end the run.
    virtual bool requestQuit() = 0;
    // The unsaved-changes question every prompt asks, answered with nothing
    // stopped first and no prompt raised.
    virtual bool sessionDirty() = 0;
    virtual bool mixdownRunning() const = 0;
    // Whether any modal's render is still running: bounce, mixdown, master export or freeze.
    virtual bool renderRunning() const = 0;
    // The renders hostedRenders lists, a freeze whose panel has gone included.
    virtual int hostedRenderCount() const = 0;
    virtual std::string statusMessage() const = 0;
    // The status bar's tooltip, the full path of the file a message names.
    virtual std::string statusTooltip() const = 0;
    virtual void requestSessionSwitch (const std::filesystem::path& sessionJson) = 0;
    // Opens a session the way File > Open does: a newer autosave beside it
    // raises the recovery prompt instead of loading.
    virtual bool openSession (const std::filesystem::path& sessionJson) = 0;
    // Answers the recovery prompt; false when none is up.
    enum class Recovery { Recover, LoadSaved, Cancel };
    virtual bool answerRecovery (Recovery) = 0;

    // Takes the main window's present place and size as the ones it launched with.
    virtual void rememberLaunchWindow() = 0;

    // Every way the window now differs from how it launched, one readable line
    // each. Empty means clean. The suite runner reads this between scenarios,
    // so a case that leaves the window changed is named by the run rather than
    // breaking whichever case happens to follow it.
    virtual std::vector<std::string> launchStateDiff() const = 0;

    // Put the window back the way it launched: modals down, editors closed,
    // transport stopped, stage / scale / timeline / console back to their
    // launch values. What a scenario owns - its regions, its loaded plug-ins -
    // is left alone; launchStateDiff() names those instead.
    virtual void resetForScenario() = 0;

    // The log tags of the native panels and DAF editors whose close is still in
    // progress. Each keeps whatever it put over the window until its closed
    // callback, so the runner waits for this to empty before the next case.
    virtual std::vector<std::string> nativePanelsClosing() const = 0;

    // The log tags of the shown native panels that have not yet drawn what they show
    // now. Their controls are still where the last frame put them, so the runner waits
    // for this to empty before the next case reads one.
    virtual std::vector<std::string> nativePanelsBehind() const = 0;

    // What an autosave tick does to the session before it writes, under the
    // same guard.
    virtual void publishAsAutosave() = 0;
};

// Whether every native panel has drawn the pointer, key and text input the host
// queued on it. A panel takes that input a frame at a time, so a case that reads
// the result straight after sending it is reading a race with the renderer.
bool panelInputSeen();
// Whether every native panel shows what it should or has drawn since `since`. Controls
// are found where the last frame put them.
bool panelsDrawnSince (std::chrono::steady_clock::time_point since);
} // namespace duskstudio::scenario
