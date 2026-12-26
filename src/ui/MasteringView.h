#pragma once

#include "RepaintGate.h"
#include "console/ShellServices.h"
#include "imgui/ShellShortcut.h"
#include "mastering/MasteringPageModel.h"
#include "../dsp/PhaseAnalyzer.h"
#include "../engine/audiofile/WaveformPeaks.h"
#include "../foundation/MenuModel.h"
#include "../foundation/MessageThread.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio
{
class AudioEngine;
class Session;
struct RenderDestination;
namespace mastering { class MasterExport; }

namespace imgui
{
class DuskPanelWindow;
class MasteringPageView;
} // namespace imgui

// What the MASTERING page needs from the window around it. The host fills these in;
// the page and its modules use nothing else of the shell. Rectangles and points are
// the page's own logical pixels from its top-left. Message thread only.
struct MasteringShell
{
    // Width and height; zero while the page is not laid out.
    std::function<std::array<int, 2>()> size;
    struct Placement
    {
        console::ChildGeometry bounds;
        std::uintptr_t parent = 0;
    };
    // Where a rectangle of the page belongs in the shell's native window.
    std::function<Placement (const mastering::Rect&)> geometry;
    // In a shown window, a minimised one included.
    std::function<bool()> shown;
    // Not stepped aside for a surface the shell put over the page.
    std::function<bool()> uncovered;
    std::function<bool()> windowFocused;
    // A key the page does not keep, described as parseKeyDescription reads one.
    std::function<void (const std::string& description)> forwardKey;
    std::function<void (imgui::ShellShortcut)> shortcut;
    std::function<void (dusk::MenuModel menu, float x, float y)> showMenu;
    // The pointer went down on the page or in a module: the shell closes the lists
    // and menus it has open.
    std::function<void()> pressed;
    // A module's window has closed: whatever covers the page takes the keyboard back.
    std::function<void()> panelClosed;
    std::function<std::filesystem::path()> sessionDirectory;
    // The mix the session names for mastering.
    std::function<std::filesystem::path()> source;
    std::function<void (const std::filesystem::path&)> setSource;
};

// The MASTERING stage. Loads a stereo mix (typically the freshest mixdown), plays it
// through the MasteringChain (digital EQ -> multiband comp -> brickwall limiter) and
// shows its loudness, dynamics and phase. The page's own controls are one native
// window filling the page, and the EQ, the compressor, the limiter and Phase each a
// native window of their own over it.
class MasteringView final : private dusk::Timer
{
public:
    MasteringView (Session& session, AudioEngine& engine, MasteringShell shell);
    ~MasteringView() override;

    MasteringView (const MasteringView&) = delete;
    MasteringView& operator= (const MasteringView&) = delete;

    // The page was laid out again, shown, hidden or covered.
    void shellChanged();
    bool exporting() const;
    bool clickExportForScenario (const std::string& label);
    // That button of the export dialog, in the page's pixels.
    std::optional<std::array<float, 2>> exportControlForScenario (const std::string& label) const;
    // Closes the export dialog whatever it shows, cancelling a render under it. The
    // cancelled render does not give the audio callback back.
    void dropExportForScenario();

    // Loads the session's mastering source into the player, or unloads the player when
    // the session names none; false when the named file would not load. Needs no view:
    // an open page follows the player on its timer and a new one starts from it, so
    // session switches call this directly.
    static bool loadSessionSource (AudioEngine& engine, const std::filesystem::path& source);

    bool loadFile (const std::filesystem::path& file);
    // Shows what the player holds now rather than on the next timer tick.
    void followSource();
    // Another session was loaded or started: the multiband picker reads
    // "Select preset..." again.
    void sessionReplaced();
    // Mono monitoring belongs to PHASE: off, it is released.
    void releaseMonoWithPhaseOff();
    // A key the shell received, for whichever native panel captures the keyboard.
    bool offerPanelKey (const std::string& description, std::uint32_t character);

    std::string sourceTextForScenario() const { return sourceLine; }
    std::filesystem::path waveformFileForScenario() const { return shownFile; }
    bool refreshRunningForScenario() const noexcept { return isTimerRunning(); }
    std::string targetTextForScenario() const;
    void restoreTargetForScenario (int index);
    std::string loudnessTextForScenario (bool peak) const;
    std::uint32_t loudnessColourForScenario (bool peak) const;
    bool compactModuleShownForScenario() const;
    int compactModuleIndexForScenario() const noexcept { return compactModule; }
    void restoreCompactModuleForScenario (int index);
    int compPresetForScenario() const noexcept { return compPresetChoice; }
    void restoreCompPresetForScenario (int choice) { compPresetChoice = choice; }

    // A control of the page by its name (imgui::MasteringPageView::controlName), worked
    // as the pointer works it, while the page shows; input that comes before its window
    // takes the pointer is held until it does.
    bool clickPageControlForScenario (const std::string& control);
    bool pagePointerForScenario (const std::string& control, float position, bool pressed);
    // Where the last frame drew it, in the page's pixels; empty while it did not.
    std::optional<std::array<float, 2>> pageControlForScenario (const std::string& control,
                                                                float position = 0.5f) const;
    bool pageOpenForScenario() const;

    bool compDoubleClickForScenario (const std::string& control);
    // The panel with this log tag ("mastering-eq", "mastering-comp",
    // "mastering-limiter", "mastering-phase"), worked as the pointer works it.
    bool panelPointerForScenario (const std::string& panel, const std::string& control, float position,
                                  bool pressed, int modifiers);
    bool panelCapturesKeyboardForScenario (const std::string& panel) const;
    // Where the panel with this log tag sits in the page, whether or not it shows:
    // x, y, width, height; empty for an unknown tag.
    std::vector<int> panelAreaForScenario (const std::string& panel) const;
    // x and y of the control in the last frame of the panel with this log tag, while it
    // drew all of it clear of the others and the panel is shown and takes pointer input
    // (DuskPanelWindow::takesPointerForScenario); empty otherwise. The pointer calls
    // above reach no panel before that either.
    std::optional<std::array<float, 2>> controlForScenario (const std::string& panel, const std::string& control,
                                                            float position) const;
    bool compTypeForScenario (const std::string& text);
    bool compCapturesKeyboardForScenario() const;
    // How many of the four module windows are up, or -1 when this build has no native
    // panels to open.
    int nativePanelsOpenForScenario() const;
    // How many the page shows side by side in this build, or -1 without any.
    static int nativePanelsExpectedForScenario();
    // What a press on the page outside the modules, or the window losing the
    // keyboard, does to them. False while the page is hidden.
    bool closePanelListsForScenario();
    // A key as the display server would hand it to whichever module holds the
    // keyboard; false when none does.
    bool panelKeyForScenario (const std::string& description);
    bool phaseCapturesKeyboardForScenario() const;
    bool phaseHasKeyboardForScenario() const;
    bool phaseTypeForScenario (const std::string& text);
    void resetPhasePanelForScenario();
    bool phasePointerForScenario (const std::string& control, float position, bool pressed, int modifiers = 0);
    const PhaseAnalyzer::Report& phaseReportForScenario() const { return phaseAnalyzer.report(); }

    // Screenshot harness only. Each window that shows reads its own steady frame back
    // into `dir`, and reports where it belongs in the page for the caller to paste it
    // into the figure: the page first, then the modules over it.
    struct NativePanelCapture
    {
        mastering::Rect bounds;
        std::filesystem::path file;
    };
    std::vector<NativePanelCapture> captureNativePanels (const std::filesystem::path& dir);
    // False while a window the layout shows is not open yet.
    bool nativePanelsOpenForCapture() const;

private:
    struct Module;

    void timerCallback() override;
    // The 30 Hz refresh is for what the page shows, so it rests while the page is
    // hidden and starts again, with a tick at once, when it shows.
    void showStateChanged();
    bool shown() const;
    bool uncovered() const;
    MasteringShell::Placement geometryFor (const mastering::Rect& area) const;
    mastering::PageLayout currentLayout() const;
    bool moduleWanted (int index, const mastering::PageLayout& layout) const;
    void updatePhaseAnalysis();
    void updateLabels (const std::string& rejectedPick = {});
    void followPlayer();
    void publishAccessibility();
    void wakePage();
    bool queuePageInput (std::function<bool()> input);
    void flushPageInput();
    void dropPageInput();
    // Runs after the frame that asked for it, unless the page has gone by then.
    void later (std::function<void()> work);

    // A press anywhere on the page, or in another module, or the window losing the
    // keyboard, closes a list left open in a module, which would otherwise keep the
    // keyboard from the shell.
    void closePanelLists (const imgui::DuskPanelWindow* pressed = nullptr);

    // Open, place or close the windows to match the page. Coalesced onto the next
    // message-loop tick, because the change that asks for one can arrive from inside
    // an EmbeddedModal teardown, which is no place to build a GL context.
    void scheduleSync();
    void sync();
    void syncPage (const MasteringShell::Placement& placement, bool laidOut, bool wanted);
    void openPage (const MasteringShell::Placement& placement);
    imgui::DuskPanelWindow* shownPanel (const std::string& panel) const;

    void doLoadPrompt();
    void doLoadLatestMixdown();
    void doExport (float x, float y);
    void openExportBrowser (int preset);
    void beginExport (const RenderDestination& destination, int preset);
   #if DUSKSTUDIO_HAS_NATIVE_UI
    mastering::Rect exportArea() const;
   #endif

    Session& session;
    AudioEngine& engine;
    MasteringShell shell;

    MeterTimerCount timerCount;
    bool catchUpTick = false;
    std::uint64_t labelSourceGeneration = 0;
    std::string sourceLine = mastering::kNoMixLoaded;
    int compactModule = 0;

    dusk::audio::WaveformSource waveformSource { dusk::audio::WaveformSource::Use::OverviewOnly };
    dusk::audio::WaveformSource::Snapshot waveformSnapshot;
    std::uint64_t shownSourceGeneration = 0;
    std::filesystem::path shownFile;

    PhaseAnalyzer phaseAnalyzer;
    std::array<float, 4096> phaseLeft {}, phaseRight {};
    std::uint64_t phaseSourceGeneration = 0, phaseFeedGeneration = 0, phaseNextSequence = 0;
    bool phaseActive = false, phaseStreamValid = false;

   #if DUSKSTUDIO_HAS_NATIVE_UI
    std::unique_ptr<imgui::DuskPanelWindow> page;
    std::unique_ptr<mastering::MasterExport> exportPanel;
    dusk::MenuModel targetMenu;
    int targetAnchorX = 0, pendingTargetX = 0;
   #endif
    imgui::MasteringPageView* pageView = nullptr;
    std::uintptr_t pageParent = 0, shellParent = 0;
    bool pageClosing = false;
    std::uint64_t pageGeneration = 0;
    std::string publishedTree;
    std::vector<std::unique_ptr<Module>> modules;
    std::vector<std::function<bool()>> pendingPageInput;
    bool syncPending = false;

    // The multiband preset last picked, 0 for none: the picker keeps showing its name
    // until another session loads, however often the panel's window reopens.
    int compPresetChoice = 0;
    bool windowFocused = false, uncoveredAtSync = false;

    std::shared_ptr<char> alive = std::make_shared<char>();
    // Renewed when a session is loaded: Replace, asked in the one before it, then does nothing.
    std::shared_ptr<char> loadedSession = std::make_shared<char>();
};
} // namespace duskstudio
