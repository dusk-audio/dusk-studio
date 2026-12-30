#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "EmbeddedModal.h"
#include "DuskMenuBar.h"
#include "DuskStudioLookAndFeel.h"
#include "ConsoleView.h"
#include "MiniTimelineStrip.h"
#include "MultiImportTargetPicker.h"
#include "AppConfig.h"
#include "../engine/AudioEngine.h"
#include "../engine/BounceEngine.h"
#include "../foundation/MessageThread.h"
#include "../session/Session.h"
#include "../session/SessionSerializer.h"
#include "../session/SessionTemplates.h"

namespace duskstudio
{
namespace dp { struct SongScan; }
class NativeNotepadWindow;

namespace imgui
{
class DuskPanelWindow;
class DuskPanelView;
class PanelCover;
class StartupView;
class AudioEditorView;
class PianoRollView;
struct RecentSession;
}

class MainComponent final : public NativeChildHost,
                             public juce::MenuBarModel,
                             private dusk::Timer
{
public:
    MainComponent();
    ~MainComponent() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;
    bool keyStateChanged (bool isKeyDown) override;
    void parentHierarchyChanged() override;
    void visibilityChanged() override;
    void focusGained (FocusChangeType cause) override;

    // Capture tail for the views that render into a framework child, which the
    // snapshot path cannot reach. Runs from the live message loop and quits when
    // the last one is written.
    void captureNativePanels (std::string outDir);

    // Scenario harness (DUSKSTUDIO_RUN_SCENARIOS=gui[:<terms>]). Steps the GUI
    // cases through the live message loop and sets the return value + quits when
    // the last one reports. Defined in GuiScenarios.cpp; never called on a
    // normal run.
    void runGuiScenarios (std::string spec);

    // Screenshot-capture harness (DUSKSTUDIO_CAPTURE_DIR). Synthesises a
    // small demo session, drives each documented stage / strip / modal,
    // writes PNGs into outDir, then quits the app. Defined in
    // ScreenshotCapture.cpp. No-op effect on normal runs (never called).
    void captureScreenshots (const juce::File& outDir);

    juce::StringArray getMenuBarNames() override;
    juce::PopupMenu   getMenuForIndex (int topLevelMenuIndex,
                                         const juce::String& menuName) override;
    void              menuItemSelected (int menuItemID,
                                          int topLevelMenuIndex) override;

    // MainWindow's close-confirm dialog calls this. Save-to-current if
    // session.json exists, else opens Save As. onComplete fires on the
    // message thread: at once when nothing asks, else once the Save As
    // browser or the plug-in capture-failure prompt is answered.
    void saveSessionAndThen (std::function<void(bool)> onComplete);

    // Industry-standard dirty-only prompt. If autosave is newer than
    // session.json, shows Save / Don't Save / Cancel; otherwise quits.
    void requestQuit();

    // Sequenced shutdown - destroy-notify storm of a hard quit races
    // the compositor on Linux/Wayland (Mutter) and has been observed
    // to take down the whole session.
    //
    // Order: stop autosave -> stop transport (drain + commit) -> detach
    // audio callback -> drop every plugin editor window -> sync
    // windowing -> hide main window -> sync again -> post quit.
    void beginSafeShutdown();

    // True once beginSafeShutdown has been entered. The sequence posts a quit
    // of its own at the end, and that must not be mistaken for a new request.
    bool isShuttingDown() const noexcept { return shutdownInProgress; }

    // Process-shutdown only. Drops plugin instance ownership without
    // destructing. See AudioEngine::leakAllPluginInstancesForShutdown.
    void leakAllPluginInstancesForShutdown();

    // Open a session from a path (a session.json file or a session directory
    // containing one) - used for command-line / file-manager "open with" and
    // the second-instance handoff. No-op if the path resolves to nothing.
    void openSessionPath (const juce::File& path);

    // Public for the same reason captureScreenshots is: the application shell
    // drives it, and DUSKSTUDIO_OPEN_NOTEPAD opens the notepad on a test box
    // where clicking the toolbar by coordinate is not dependable.
    void toggleNotepad();

private:
    // The GUI scenarios' view of this window. Nested so GuiScenarios.cpp can
    // reach the views and the engine without opening either up to the rest of
    // the app; defined there and nowhere else.
    struct ScenarioGuiHost;
    struct GuiRun;
    struct GuiRunDeleter
    {
        void operator() (GuiRun*) const;
    };
    std::unique_ptr<GuiRun, GuiRunDeleter> guiRun;
    bool guiScenarioPointerInput = false;
    void restoreUiScaleForScenario (float scale);
    struct ScenarioStripHandle;
    struct ScenarioAuxLaneHandle;
    // The file Settings > Quickstart would hand to the desktop, empty when the
    // entry is greyed out.
    static std::filesystem::path quickstartDocumentForScenario();
    // Presses a button on the open autosave recovery prompt: 0 Recover,
    // 1 Load saved session, 2 Cancel. False when no prompt is up.
    bool answerRecoveryPrompt (int choice);

    enum class SettingsStart { remembered, audio };
    void openAudioSettings (SettingsStart start = SettingsStart::remembered);
    void closeAudioSettings();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // A JUCE modal opened over the native settings panel would land behind it, so the
    // panel steps down first and `showModal` runs once its child is off the screen.
    // Each of those modals brings the panel back when it dismisses.
    void handOffAudioSettings (std::function<void()> showModal);
   #endif
    // Screenshot-harness only: open the panel and ask it to read its own steady frame
    // back into `capturePath`. False when the panel did not open to take the request.
    bool openAudioSettingsForCapture (const std::string& capturePath);
    // What the user has answered to the questions before a bounce of the session.
    // What each is about can change while another is up: a soundfont finishes loading
    // or a device drops one, a control surface unmutes a track or switches an insert
    // on, another program writes a file. So every answer starts the bounce over with
    // the ones so far, and it renders in the turn that finds nothing left to ask.
    struct BounceAnswers
    {
        std::vector<int> withoutSoundfont;          // tracks to leave silent, their soundfont offline
        std::optional<bool> realtime;
        std::vector<RenderDestination> replacing;   // the files to replace, as they were then

        bool mayReplace (const RenderDestination& destination) const;
    };
    void openBounceDialog();
    // Renders the master mix to `named`, or to a .wav of that name in realtime.
    void bounceMix (const std::filesystem::path& named, BounceEngine::Format format, const BounceAnswers& answers = {});
    void openBounceStemsDialog();
    // Renders the stems named after `base`.
    void bounceStems (const std::filesystem::path& base, const BounceAnswers& answers = {});
    bool toggleFullScreen();
    // Asks what every bounce asks and `answers` leaves open, and returns true, or false
    // when nothing is. Soundfonts can miss files (askAboutMissingSoundfontFiles).
    // Hardware inserts print dry offline; when the session has any, ask whether to
    // bounce in realtime instead. `again` gets the answers with the new one.
    bool askBeforeBounce (const BounceAnswers& answers, std::function<void (const BounceAnswers&)> again);
    void cleanOutUnreferencedFiles();
    // Alerts and answers true when Clean out must not run now.
    bool refuseCleanOut();
    void launchStartupDialog();
    void switchToStage (AudioEngine::Stage);

    // Show / hide the tape strip (timeline) and reflow. Shared by the Cmd+\
    // toggle and the TransportBar TIMELINE button.
    void setTimelineVisible (bool show);

    // Visibility / view construction / strip mode / toggle buttons.
    // Called by switchToStage AND by session-load so a rebuilt
    // consoleView lands in the right mode even when engine stage
    // didn't change.
    void syncStageUi (AudioEngine::Stage);
    // Construct the (heavy) AuxView lazily, hidden, if it doesn't exist yet. Returns
    // the live view. syncStageUi shows it; the post-load pre-warm leaves it hidden so
    // a session with aux inserts builds the plugin editors off the first-switch path.
    class AuxView* ensureAuxView();
    void doMixdown (const BounceAnswers& answers = {});
    void releaseMasteringMixFor (const std::filesystem::path& target);
    bool masteringMixReleased = false;   // by the render that is running
    void reloadMasteringMixAfterRender (const std::filesystem::path& target);

    // Every Save, Save As and prompt Save runs through here. onComplete hears
    // once whether the session was saved, after the user answers the prompt a
    // failed plug-in capture raises, or with false when that prompt goes away
    // unanswered.
    void saveSessionTo (const std::filesystem::path& sessionDir, std::function<void (bool saved)> onComplete = {});
    // keepFrom: the failed preparation whose listed slots keep their last-known
    // state. attempt receives this Save's preparation. captureError names the
    // slots that stopped the Save, and is empty when something else did.
    bool writeSessionTo (const juce::File& sessionDir, const AudioEngine::PreparedPluginState* keepFrom,
                         AudioEngine::PreparedPluginState& attempt, std::string& captureError);
    struct PromptReply;
    // The Save failed prompt for the slots a capture could not read; Save
    // anyway saves with exactly those slots kept, and asks again if another fails.
    void askToSaveAnyway (const std::filesystem::path& sessionDir,
                          std::shared_ptr<AudioEngine::PreparedPluginState> failed,
                          const std::string& captureError, std::shared_ptr<PromptReply> reply);
    // True, with a status line, while a render from any modal or a DP import is
    // unfinished.
    bool refusedWhileBusy (const char* refusal);
    bool refusedWhileRendering (const char* refusal);
    void saveAsPrompt();
    // Whether this session has been opened from or saved to its folder. The
    // launch session's folder can hold a session someone saved under that
    // name, so a session.json there does not make it this session's file.
    bool sessionOnDisk = false;
    std::filesystem::path ownedMidiRecoveryDir;
    bool saveGoesInPlace() const;
    // onComplete runs once, after the load attempt and the user's answer to any
    // recovery prompt or failure alert, with whether a session loaded. The
    // return value only says the attempt was accepted when the recovery prompt
    // is up, and is false for a file that did not open even when the alert
    // then opens something in its place.
    bool loadSessionFromJson (const juce::File& sessionJson,
                              std::function<void (bool loaded)> onComplete = {});
    // Tail-half called either directly (no autosave) or from the
    // recovery prompt callback. failure, when given, says what was wrong with
    // a file that did not load; it stays None when the load stopped before
    // reading it, after raising an alert of its own.
    bool finishLoadingSessionFrom (const juce::File& sessionJson,
                                    const juce::File& sessionDir,
                                    SessionLoadError* failure = nullptr);
    // What has failed to open since the user asked for a session, carried
    // from each failure alert to the next: the oldest backup that failed, and
    // whether the autosave did.
    struct FailedOpens
    {
        std::filesystem::path oldestBackup;
        bool autosave = false;
    };
    struct OpenOffer
    {
        std::weak_ptr<char> outgoing;
        std::string json;
        AudioEngine::PluginNormalizationBaseline normalization;
        AudioEngine::PluginStateBaseline plugins;
    };
    std::weak_ptr<OpenOffer> sameFolderRecovery;
    std::weak_ptr<char> protectedAutosaveSession;
    std::shared_ptr<OpenOffer> captureOpenOffer();
    bool unchangedSinceOffer (OpenOffer&);
    bool acceptSessionBrowser (OpenOffer&);
    std::function<void (const std::filesystem::path&)> openAfterOffer (
        const std::filesystem::path& dir, std::function<void (bool)> answer, FailedOpens failed, bool hasAutosave);
    // finishLoadingSessionFrom, then for a file that did not open the alert
    // that says why and offers what could open instead. onComplete runs once,
    // when a load succeeds or the user has answered the last alert.
    bool finishOpening (const std::filesystem::path& sessionJson, const std::filesystem::path& sessionDir,
                        std::function<void (bool loaded)> onComplete, FailedOpens failedBefore);
    void showOpenFailure (const std::filesystem::path& failedJson, const std::filesystem::path& sessionDir,
                          const SessionLoadError& error, std::function<void (bool loaded)> onComplete,
                          FailedOpens failedBefore);
    // A failure alert is up, or one of its offers is about to load.
    bool openFailurePending() const { return openFailureModal.isOpen() || offerLoadsPending > 0; }
    int offerLoadsPending = 0;
    // onResolved runs once with whether a session opened: false when the user
    // backs out of the unsaved-changes prompt, the browser or the recovery prompt,
    // or the chosen session fails to load.
    void openFromFilePrompt (std::function<void (bool opened)> onResolved = {});
    // Runs `proceed` immediately if the session is clean, otherwise shows the
    // Save / Don't Save / Cancel prompt and runs `proceed` only after a
    // successful Save or an explicit Don't Save, and `onCancelled` after Cancel
    // or a Save that does not complete.
    // Shared by New / Open / Open Recent / New-from-Template so none of them
    // silently discards unsaved work.
    void guardUnsavedThen (const juce::String& title, const juce::String& message,
                            std::function<void()> proceed,
                            std::function<void()> onCancelled = {});
    // Commit any in-flight take and silence both transports.
    void stopTransportForSessionSwitch();
    // The front half of every session switch: refuses while a bounce or another
    // prompt is up (running `onCancelled`), parks the transport, then runs
    // guardUnsavedThen. Reaching for guardUnsavedThen directly on a switch path
    // leaves the dirty check reading a session that is missing the take still
    // being recorded.
    void guardSessionSwitchThen (const char* title, const char* message,
                                   std::function<void()> proceed,
                                   std::function<void()> onCancelled = {},
                                   OpenOffer* offer = nullptr);
    // Give the canvas keyboard focus. Every route that opens without the
    // startup picker has to call this; the picker's dismissal does it itself.
    void focusMainCanvas();
    void takePendingCanvasFocus();
    bool canvasFocusPending = false;
    // A late hand-back of the keyboard: to the newest open modal while there
    // is one, as EmbeddedModal::close does, otherwise to the canvas.
    void focusCanvasOrTopModal();
    // onResolved runs once with whether the new session was created and loaded:
    // false when the user backs out of the unsaved-changes prompt or the browser,
    // or the create fails.
    void newSessionPrompt (SessionTemplate tmpl = SessionTemplate::Blank,
                           std::function<void (bool opened)> onResolved = {});
    // The folder-pick + create half of newSessionPrompt - runs only once any
    // unsaved-changes prompt has been resolved.
    void promptNewSessionLocation (SessionTemplate tmpl, std::function<void (bool opened)> onResolved);
    void publishSessionForComparison();
    // True if the live session diverges from the last manual save / autosave.
    // Drives the unsaved-changes prompt on quit and on New Session.
    bool currentSessionDirty();
    // The quit's front half: takes the window back from the notepad unsaved,
    // commits any take still recording, then answers whether quitting would
    // discard anything.
    bool quitWouldLoseChanges();
    // Polls until no modal render is running, then takes the quit up again.
    void resumeQuitAfterRender();
    // Reset to a clean default session in `dir` (NOT the current session saved
    // under a new name) and open it through the normal load path. True only
    // once the new session has loaded.
    bool createNewSessionAt (const juce::File& dir, SessionTemplate tmpl, OpenOffer& offer);

    // FileChooser -> ImportTargetPicker (24 tracks, smart-sort +
    // recommendation) -> FileImporter on commit. Flips track.mode if
    // needed.
    void importPrompt();

    // DP song-folder import: folder picker -> DpImporter::scanSongFolder ->
    // DpImportDialog confirmation -> runDpImport spins the background job
    // (alignment + every fragment decode) behind a progress modal;
    // finishDpImport applies the outcomes to the session on the message
    // thread. The job is held type-erased (the concrete DpImportJob lives in
    // MainComponent.cpp's anonymous namespace).
    void importDpSongPrompt();
    void runDpImport (const dp::SongScan& scan, bool importMixer, bool importTimeline);
    void finishDpImport();
    std::unique_ptr<juce::Thread> dpImportJob;
    bool dpImportWantMixer = false;
    EmbeddedModal dpImportProgressModal;

    // Shared between File-menu prompts and TapeStrip drag-drop.
    // trackHint >= 0 biases the recommendation when the file matches.
    void runAudioImportFlow (const juce::File& source,
                              std::int64_t timelineStart,
                              int trackHint);
    void runMidiImportFlow  (const juce::File& source,
                              std::int64_t timelineStart,
                              int trackHint);

    // Two batch flows:
    //  enqueueImports: per-file picker chain. Each onCommit pops next
    //    via kickNextImport; onCancel clears the queue. Sequential
    //    commits bump per-file hint to lastCommitted+1.
    //  openMultiImportPicker + enqueueImportsWithTargets: one modal
    //    with a row per file; commit dispatches the batch.
    void enqueueImports (juce::Array<juce::File> files,
                          std::int64_t timelineStart,
                          int trackHint);
    void openMultiImportPicker (juce::Array<juce::File> files,
                                  std::int64_t timelineStart);
    void enqueueImportsWithTargets (std::vector<MultiImportTargetPicker::Assignment> assignments,
                                       std::int64_t timelineStart);
    void kickNextImport();
    void commitImportNoModal (const MultiImportTargetPicker::Assignment& a,
                                std::int64_t timelineStart);
    void cancelImportChain();

    struct PendingImport
    {
        juce::File file;
        int        trackIndex = -1;   // -1 = needs picker; >=0 pre-assigned
        bool       isMidi     = false;
        Track::Mode mode      = Track::Mode::Mono;   // pre-assigned only
    };
    std::vector<PendingImport> pendingImportQueue;
    std::int64_t pendingImportTimelineStart = 0;
    int  pendingImportInitialHint   = -1;
    int  pendingImportLastCommitted = -2;

    // Autosave to session.json.autosave on the configured cadence (atomic temp+rename). On
    // load, if newer than session.json, prompt to recover. Manual save
    // deletes the autosave.
    void timerCallback() override;
    void writeAutosave();
    void discardWrittenAutosave();
    juce::File getAutosaveFileFor (const juce::File& sessionDir) const;
    bool autosaveIsNewerThan (const juce::File& sessionJson, const std::filesystem::path& sessionDir) const;
    void deleteAutosaveFor   (const juce::File& sessionDir) const;
    // Don't Save: the changes since the last save go, and the autosave with them. One
    // that was opened and could not be saved yet stays, as nothing else holds that work.
    void discardAutosave() const;
    // The folder writeAutosave and saveNotepadNow write into (see
    // savecheck::sidecarFolder). Empty when there is nowhere safe.
    std::filesystem::path sidecarFolder() const;
    std::filesystem::path prepareMidiRecoveryFolder() const;
    std::filesystem::path prepareMidiJournalFolder();
    // Hands the private journal folder back to the engine, which removes it
    // once nothing is left in it.
    void releaseMidiJournalFolder();
    void showMidiRecoveryFailure (int trackNumber, const std::filesystem::path& path, std::error_code error);
    // <Music>/Dusk Studio, the parent a launch session starts in (see
    // dusk::fs::appMusicDir). Empty when there is no home folder.
    static std::filesystem::path defaultSessionsFolder();
    void startUnsavedSessionIn (const std::filesystem::path& parent);

    // A Save that had to happen and did not: a failed plug-in capture, or the
    // save that puts a recovered autosave on disk. The session stays dirty and
    // keeps its recovery file until a save or load succeeds.
    bool saveIncomplete = false;
    // False while a failed recovery save leaves the recovered work, which the
    // saved baseline holds, on disk only as the autosave or the backup it came
    // from. session.json is then still the file that this save would replace.
    bool savedBaselineOnDisk = true;
    // Renewed by every session load, so that a prompt raised for one session can
    // tell that another has replaced it, or that the window is gone.
    std::shared_ptr<char> loadedSession = std::make_shared<char>();
    juce::String lastSavedSessionJson;
    juce::String lastWrittenAutosaveJson;
    std::string lastWrittenAutosaveComparisonJson;
    AudioEngine::PluginNormalizationBaseline savedPluginNormalizationBaseline;
    // The plug-in state the last successful Save, Open, New or Recover left the
    // session model holding. Opaque plug-in state reaches the session JSON only
    // at a Save, so these tokens, not the JSON, show a plug-in-only edit.
    AudioEngine::PluginStateBaseline savedPluginStateBaseline;
    AudioEngine::PluginNormalizationBaseline autosavePluginNormalizationBaseline;
    std::filesystem::path lastWrittenAutosavePath;
    // Hashes filter repeated autosaves; matching hashes still require an exact
    // comparison of JSON with volatile state stripped.
    std::uint32_t lastSavedSessionStrippedHash    { 0 };
    std::uint32_t lastWrittenAutosaveStrippedHash { 0 };
    void setLastSavedSessionJson (const juce::String& json);
    void setLastWrittenAutosaveJson (const juce::String& json, const std::filesystem::path& path);
    void normalizePluginBaselines();

    Session session;
    AudioEngine engine { session, appconfig::resolveWorkerCount() };

    DuskStudioLookAndFeel lookAndFeel;

    // JUCE only shows setTooltip() text when a TooltipWindow exists in
    // the tree. One here means every child gets tooltips without
    // wiring its own.
    juce::TooltipWindow tooltipWindow { this, 600 };

    // Dusk-native menu bar - same MenuBarModel API as juce::MenuBarComponent
    // but popups render via showContextMenu (in-window EmbeddedModal)
    // instead of native PopupMenu. Fixes XWayland popup flash / focus drop.
    DuskMenuBar menuBar;

    juce::TextButton recordingStageBtn { "RECORDING" };
    juce::TextButton mixingStageBtn    { "MIXING" };
    juce::TextButton auxStageBtn       { "AUX" };
    juce::TextButton masteringStageBtn { "MASTERING" };

    // Rebuilt by syncBankButtons to match ConsoleView::numBanks() (1..8).
    // All hidden when console shows every track at once (numBanks==1).
    // Lives here (not in ConsoleView) so the row sits below the stage
    // selector and freed vertical space inside the console goes to
    // channel-strip faders.
    std::vector<std::unique_ptr<juce::TextButton>> bankButtons;
    void syncBankButtons (int numBanks);

    // Pinned to the header row between the rightmost bank tab and the
    // tuner button. Forwards into TapeStrip's helpers; no-op when
    // TapeStrip is collapsed.
    juce::TextButton hdrZoomOutBtn { "-"    };
    juce::TextButton hdrZoomInBtn  { "+"    };
    juce::TextButton hdrZoomFitBtn { "Fit"  };
    // Tape-strip grid snap: on/off toggle + resolution picker. Write
    // session.snapToGrid / snapResolution, which the SnapHelpers gate every
    // region / marker / loop / tempo drag on.
    juce::TextButton hdrSnapBtn    { "Snap" };
    juce::TextButton hdrSnapResBtn { {}     };
    // Chase: scroll the tape strip to keep the playhead in view during
    // playback. Live toggle; its launch default comes from AppConfig.
    juce::TextButton hdrChaseBtn   { "Chase" };
    void showSnapResolutionMenu();
    void refreshSnapUi();

    // Every dialog opens via DuskFileBrowser (in-window EmbeddedModal)
    // which owns its own lifetime - no caller-side keep-alive. Standalone
    // juce::FileChooser had X11/Wayland positioning + stacking issues.
    std::array<int, 4> masteringBounds {};
    std::array<int, 4> nativeChildArea() const override { return masteringBounds; }
    std::unique_ptr<class MasteringView> masteringView;
    struct MasteringShell makeMasteringShell();
    // x, y, width and height of the page in this component; zero while it has none.
    std::array<int, 4> masteringPageArea() const;
    bool masteringPageShowing() const;
    std::unique_ptr<class AuxView>       auxView;

   #if DUSKSTUDIO_HAS_NATIVE_UI
    // The audio settings panel is native: a framework child over the window with a dim
    // sibling behind it. Explicitly torn down in our dtor BEFORE AudioEngine destructs
    // - its view listens to the device manager and the engine.
    std::unique_ptr<imgui::DuskPanelWindow> audioSettingsWindow;
    std::unique_ptr<DimOverlay> audioSettingsDim;
    PluginEditorHider audioSettingsHider;
    // The app-wide scale the panel opened at. The panel is the control surface for the
    // UI-scale preview, so it stays the physical size it opened with while everything
    // behind it rescales - what the JUCE panel's inverse body transform did.
    double audioSettingsReferenceScale = 1.0;
    int audioSettingsTab = 0;
    // Run once the panel's child is off the screen: the JUCE modal it stepped down for.
    std::function<void()> audioSettingsHandOff;
   #endif
    // Both open over the settings panel, and both are JUCE modals, so the panel hands
    // the window to them and comes back on dismissal.
    EmbeddedModal midiBindingsModal;
    EmbeddedModal selfTestModal;
    EmbeddedModal mixdownModal;
    EmbeddedModal bounceModal;
    EmbeddedModal quitModal;
    // Replaces juce::AlertWindow so styling matches the rest of the app.
    EmbeddedModal recoveryModal;
    // Session won't open, and Session needs a newer Dusk Studio.
    EmbeddedModal openFailureModal;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // The virtual keyboard is native: a framework child over the window with a dim
    // sibling behind it, the shape every ported panel takes. Built on first open.
    std::unique_ptr<imgui::DuskPanelWindow> virtualKeyboardWindow;
    imgui::DuskPanelView* virtualKeyboardView = nullptr;
    std::unique_ptr<DimOverlay> virtualKeyboardDim;
    PluginEditorHider virtualKeyboardHider;
   #endif
    void closeVirtualKeyboard();
    // Screenshot-harness only: open the virtual keyboard and ask it to read its own
    // steady frame back into `capturePath`. False when it did not open to take the request.
    bool openVirtualKeyboardForCapture (const std::string& capturePath);
    EmbeddedModal importTargetModal;
    EmbeddedModal scanModal;
    EmbeddedModal shortcutsModal;
    EmbeddedModal supportersModal;
    void openShortcuts();

    // Scan-on-startup runs asynchronously behind a progress modal. Triggered
    // from the first resized() (the window is sized + on screen by then),
    // guarded so it fires exactly once.
    bool startupScanTriggered = false;
    // Set synchronously in the ctor when a startup dialog will be shown, so the
    // resized()-driven scan defers instead of stacking a second modal over it.
    // dismissStartupDialog() clears it and re-invokes the scan, unless a startup
    // pick is still in flight: then the pick's resolution does.
    bool startupDialogPending = false;
    // The startup pick in flight, 0 for none. It holds the gate so the scan's
    // modal cannot open over the file browser or a prompt the pick brought up.
    // Numbered so a pick that a handed-over session ended does nothing when its
    // browser or prompt finally resolves.
    int startupPickInFlight = 0;
    int startupPickSerial = 0;
    // Set when the user picks Quit from the startup dialog: the dialog still
    // dismisses (tearing down the dim backdrop), but dismissStartupDialog must
    // NOT kick the deferred plugin scan into a process that's shutting down.
    bool startupQuitRequested = false;
    void maybeStartStartupPluginScan();

    void toggleVirtualKeyboard();

    // Session notepad (lyrics/notes). The editor is a native DAF/DGL + Dear
    // ImGui child window embedded in the DAW. The JUCE shell owns the dimmed,
    // click-to-dismiss backdrop beneath that native child, so the editor stays
    // independent of the host's modal/dismissal UI. The live text mirrors the
    // editor callback; notepad.md is written on dismiss and on every session
    // save. The sidecar is invisible to serialize(), so its own dirty flag
    // participates explicitly in quit/load protection.
    void dismissNotepad (bool saveChanges);
    bool saveNotepadNow();
    // Close the notepad when something else needs the window: an embedded
    // modal (which would otherwise centre inside the native child), a stage
    // switch, or the quit prompt. No-op when the notepad isn't open.
    // saveChanges=false leaves the sidecar for a decision still pending.
    void yieldNotepadWindow (bool saveChanges = true);
    void reclaimFocusFromNotepad();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    std::unique_ptr<NativeNotepadWindow> notepadWindow;
    std::unique_ptr<class DimOverlay> notepadDim;
    PluginEditorHider notepadEditorHider;
   #endif
    juce::String notepadText;
    bool notepadDirty = false;

    // True once the audio callback is removed for shutdown - makes
    // detach idempotent.
    bool engineDetached = false;
    bool tearingDown = false;

    // Latched on entry to beginSafeShutdown. The sequence spans message-loop
    // ticks and any of them can deliver a second quit (titlebar X, a queued
    // callback, systemRequestedQuit); re-running the phases over a tree that
    // is already half torn down is a crash, not a second shutdown.
    bool shutdownInProgress = false;
    // Set while a quit waits for the render it cancelled to stop.
    bool quitWaitsForRender = false;
    // The latest quit whose Save is waiting on its browser. A second quit's Save
    // cancels the first one's browser, and the first then has nothing to give back.
    int quitSaveSerial = 0;

    // One-shot latch so the session-vs-device sample-rate warning fires once
    // per mismatch, not on every autosave tick. Reset on load and when the
    // rates come back into agreement.
    bool warnedSampleRateMismatch = false;
    juce::Label statusLabel;

    // Helper for the top-bar status. Short label (session-dir name +
    // state suffix) with the full path attached as tooltip. Replaces
    // direct setText("Loaded: " + fullPath) calls that bloated the bar.
    // isAutosave appends "(autosave)" so the user can tell.
    void setStatusForPath (const juce::String& prefix,
                              const juce::File& path,
                              bool isAutosave = false);
    // Same bar, for a message that names no file: clears the path tooltip
    // rather than leaving the previous action's path hanging off it.
    void setStatusText (const char* text);
    std::unique_ptr<ConsoleView> consoleView;
    std::unique_ptr<class TransportBar>      transportBar;
    std::unique_ptr<class TapeStrip>         tapeStrip;
    std::unique_ptr<class MiniTimelineStrip> miniTimeline;   // song map shown when the tape strip is collapsed
    std::unique_ptr<class SystemStatusBar>  systemStatusBar;
    bool tapeStripExpanded = false;

    // Embedded modal so it appears centered on the main UI with a dim
    // backdrop. Both torn down together via dismissStartupDialog.
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // The decoded app icon, RGBA, kept alive for as long as the view can draw it.
    // Declared ahead of the window so it outlives the view that points into it,
    // which reverse-order destruction would otherwise reverse.
    std::vector<unsigned char> startupBrandRgba;
    int startupBrandWidth = 0;
    int startupBrandHeight = 0;
    std::unique_ptr<imgui::DuskPanelWindow> startupWindow;
    // The window owns the view; this reaches it to raise the update banner when the
    // async tag check answers. Only read while the window is open.
    imgui::StartupView* startupView = nullptr;
   #endif
    std::unique_ptr<class DimOverlay>    startupDim;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // Dims the native panels along with startupDim, which paints only around them.
    std::unique_ptr<imgui::PanelCover> startupCover;
   #endif
    // onDone runs AFTER the async teardown completes, so a caller can open the
    // next UI (e.g. a session-load recovery prompt) without stacking it over
    // the still-present startup dialog.
    void dismissStartupDialog (std::function<void()> onDone = {});
    // Decodes the app icon into startupBrandRgba once; the panel draws it from the
    // font atlas, which the framework side cannot fill from a PNG on its own.
    void loadStartupBrandImage();
    // Reads what the startup panel was dismissed with and runs it once the panel is
    // down. Called from the panel's dismissed callback, while its view is alive.
    void runStartupChoice();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    bool openStartupPanel (std::vector<imgui::RecentSession> recents);
    // Brings the startup dialog back after a pick backs out or fails, once no
    // dialog is left for it to hide.
    void returnToStartupDialog (int pick);
   #endif
    // A GUI scenario's one-shot hold on the startup choice: returning true takes the
    // choice instead of running it, so a scenario can press Quit without ending the run.
    std::function<bool()> startupChoiceForScenario;
    // Screenshot-harness only: open the startup panel and read its own steady frame
    // back into `capturePath`. False when the panel did not open to take the request.
    bool openStartupForCapture (const std::string& capturePath);

    // Cross-OS cursor overlay - paints Grab / Cut / Draw glyphs at the
    // mouse position via a 60 Hz JUCE timer, bypassing the platform
    // cursor pipeline entirely. See CursorOverlay.h for the design.
    std::unique_ptr<class CursorOverlay> cursorOverlay;

    // Constructed on demand on MidiRegion click; dismissed by clicking
    // backdrop or Esc. The roll is the single visible exception to
    // "no tabs / no hidden panels" per docs/DuskStudio.md. Tracked indices
    // let the tape-strip click handler toggle (same region) vs swap
    // (different region).
    imgui::PianoRollView* pianoRoll = nullptr;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    std::unique_ptr<imgui::DuskPanelWindow> pianoRollWindow;
    std::unique_ptr<class DimOverlay> pianoRollDim;
    PluginEditorHider pianoRollHider;
    bool pianoRollClosing = false;
    bool pianoRollForwardingKey = false;
    std::uint64_t pianoRollGeneration = 0;
    void finishPianoRollClose();
    void closeNativePanelsForModal (bool keepPianoRoll = false);
    void closeConsoleEditors();
   #endif
    int pianoRollTrackIdx  = -1;
    int pianoRollRegionIdx = -1;
    void openPianoRoll  (int trackIdx, int regionIdx);
    void closePianoRoll();
    void destroyPianoRoll();
    bool pianoRollShowing() const noexcept;

    // Mutually exclusive with the piano roll (opening one closes the other). A native
    // panel: a framework child over the window with a dim sibling behind it.
   #if DUSKSTUDIO_HAS_NATIVE_UI
    std::unique_ptr<imgui::DuskPanelWindow> audioEditorWindow;
    // The window owns the view; this reaches it for the geometry and the scenario
    // accessors. Null once the window has closed.
    imgui::AudioEditorView* audioEditorView = nullptr;
    std::unique_ptr<DimOverlay> audioEditorDim;
    // A badge click opens the editor on its press, so the second press of a
    // double-click lands on the new dim; the dim ignores presses until then.
    std::chrono::steady_clock::time_point audioEditorDimArmedAt {};
    PluginEditorHider audioEditorHider;
    // Set between close() and the window's closed callback, while the child is still
    // mapped: a reopen in that window replaces it rather than reading as a toggle.
    bool audioEditorClosing = false;
    void finishAudioEditorClose();
    // The last key the shell offered the editor and when, cleared by its release: an
    // auto-repeat arrives as another press with no release between.
    std::string editorKeyHeld;
    std::chrono::steady_clock::time_point editorKeyHeldAt {};
   #endif
    int audioEditorTrackIdx  = -1;
    int audioEditorRegionIdx = -1;
    void openAudioEditor  (int trackIdx, int regionIdx);
    // The editor on a track's take lanes, focused on the track's first region, or on
    // none when only takes are left. Already open on the track, it keeps its region
    // and scrolls to the lanes.
    void openAudioEditorOnTakes (int trackIdx);
    // Deferred: the child comes down over the next two event-pump ticks.
    void closeAudioEditor();
    // Immediate, for a swap to another region or to the piano roll. Never from inside
    // the editor's own frame.
    void destroyAudioEditor();
    // True while the editor is up and not on its way down.
    bool audioEditorShowing() const noexcept;
    // True from open until the child has finished coming down.
    bool audioEditorOpen() const noexcept;
    // Screenshot-harness only: ask the open editor to read its own steady frame back
    // into `capturePath`. False when no editor is showing to take the request.
    bool captureAudioEditorTo (const std::string& capturePath);

    // The edit tool (session.editMode) is global, but a modal editor changing
    // it (e.g. picking scissors in the audio editor) should not leak back to
    // the tapestrip. Snapshot the mode when the first modal opens, restore it
    // once the last modal closes. Restore is async so a swap / region-navigate
    // (close-then-open in one call stack) is seen as "still in a modal" and
    // skipped. modalEditModeSaved guards so swaps don't re-snapshot the
    // modal's tool. editMode is no longer persisted (SessionSerializer), so a
    // fresh launch is always the Grab default, not a stale Cut.
    EditMode savedEditMode      = EditMode::Grab;
    bool     modalEditModeSaved = false;
    void snapshotEditModeForModal();
    void scheduleEditModeRestore();
    void restoreEditModeIfModalClosed();

    // 30 Hz timer polls Session::tuneLatestHz / Level into the overlay.
    // onDismiss closes the modal AND clears tuneTrackIndex so the
    // audio thread stops running the detector.
    std::unique_ptr<class DimOverlay>    tunerDim;
    std::unique_ptr<class TunerOverlay>  tuner;
    std::unique_ptr<dusk::Timer>         tunerPoller;
    PluginEditorHider                    tunerHider;
    void toggleTuner();
    void closeTuner();

    // A name dropped on another row of the tape strip. Refused with an alert,
    // or committed and the console paged to the dragged track.
    void dropTrackMove (const TrackMovePlan& plan, int draggedTrack);
    // The engine's hooks around every track move, undo and redo included.
    // Neither may perform an undoable action: both run inside one.
    void closeForTrackMove (const TrackMovePlan& plan);
    void followTrackMove (const TrackMovePlan& plan);
    // Undo, or redo when redo is true: the edit keys and the region editors'
    // undo buttons and keys. A track move's undo is refused, with the reason,
    // while a render's dialog is open or the engine refuses it.
    void undoOrRedo (bool redo);
    // The import pickers count what each track holds and say which tracks an import
    // would switch, so they follow an undo, a redo or a take landing under them.
    void refreshImportPickers();
    // What the render dialog on screen is called; empty when none is up.
    std::string openRenderDialog() const;

    // Snapshot of the recent-sessions list captured when the File menu
    // opens, so menuItemSelected can resolve an "Open Recent" pick by
    // index without re-reading the file (and risking a different order
    // if a save fired between menu-open and click).
    juce::Array<juce::File> menuRecentSessions;
};
} // namespace duskstudio
