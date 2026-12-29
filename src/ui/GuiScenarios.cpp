#include "MainComponent.h"
#include "BounceDialog.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "console/ConsoleSurface.h"
 #include "imgui/AudioEditorView.h"
 #include "imgui/CompEditorHost.h"
 #include "imgui/PianoRollView.h"
 #include "imgui/DuskPanelWindow.h"
 #include "imgui/DuskTheme.h"
 #include "imgui/StartupView.h"
 #include "a11y/AccessibilityFixture.h"
#endif
#if defined (_WIN32) && DUSKSTUDIO_HAS_NATIVE_UI
 #include "NativeWindowVisibilityProbe.h"
#endif

#include "AuxLaneComponent.h"
#include "DimOverlay.h"
#include "AuxView.h"
#include "PianoRollEdit.h"
#include "PluginPickerHelpers.h"
#include "TapeStrip.h"
#include "ChannelStripComponent.h"
#include "ConsoleView.h"
#include "EmbeddedModal.h"
#include "MidiBindingsPanel.h"
#include "DuskContextMenu.h"
#include "DuskFileBrowser.h"
#include "DpImportDialog.h"
#include "ImportTargetPicker.h"
#include "MultiImportTargetPicker.h"
#include "Alerts.h"
#include "MiniTimelineStrip.h"
#include "GuiHost.h"
#include "MasteringView.h"
#include "RepaintGate.h"
#include "PlatformWindowing.h"
#include "NativeEditorEmbedScale.h"
#include "SystemStatusBar.h"
#include "TransportBar.h"
#include "SaveTargetChecks.h"
#include "ShortcutsPanel.h"
#include "AuxSendText.h"
#include "EqKnobTravel.h"
#include "IoConfigModel.h"
#include "console/AuxLaneModel.h"
#include "console/ConsoleAccessibility.h"
#include "../engine/scenario/ScenarioContext.h"
#include "../engine/scenario/SuiteRunner.h"
#include "../session/TrackMove.h"
#include "../foundation/Fs.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// The GUI half of the scenario suite: the live window, presented to the cases
// as scenario::GuiHost. Only a MainComponent member reaches the console, the aux
// view, the session and the engine at once, so the implementation lives here
// rather than beside the other scenario code.
namespace duskstudio
{
namespace
{
// The engine's plug-in loaders take JUCE's File and String.
constexpr std::array kStripModuleEditors { console::EditorKind::channelEq, console::EditorKind::channelComp,
                                           console::EditorKind::channelSends };

struct ScenarioInputScope
{
    explicit ScenarioInputScope (bool& value) : flag (value), previous (std::exchange (value, true)) {}
    ~ScenarioInputScope() { flag = previous; }
    bool& flag;
    bool previous;
};

juce::File hostFile (const std::filesystem::path& path)
{
    return juce::File (juce::String::fromUTF8 (path.u8string().c_str()));
}

const char* stageName (AudioEngine::Stage stage)
{
    switch (stage)
    {
        case AudioEngine::Stage::Recording: return "Recording";
        case AudioEngine::Stage::Mixing:    return "Mixing";
        case AudioEngine::Stage::Aux:       return "Aux";
        case AudioEngine::Stage::Mastering: return "Mastering";
    }
    return "unknown";
}
template <typename Owner>
bool dispatchKey (Owner& owner, bool (Owner::*handler) (const juce::KeyPress&),
                  const std::string& description, char text)
{
    const juce::KeyPress key = juce::KeyPress::createFromDescription (juce::String (description.c_str()));
    return (owner.*handler) (juce::KeyPress (key.getKeyCode(), key.getModifiers(), text));
}

void dispatchMouseButton (juce::ComponentPeer& peer, float x, float y, bool down, std::int64_t time,
                          int modifiers = 0)
{
    const int flags = (down ? ((modifiers & 4) != 0 ? juce::ModifierKeys::rightButtonModifier
                                                    : juce::ModifierKeys::leftButtonModifier) : 0)
                    | ((modifiers & 1) != 0 ? juce::ModifierKeys::shiftModifier : 0)
                    | ((modifiers & 2) != 0 ? juce::ModifierKeys::commandModifier : 0)
                    | ((modifiers & 8) != 0 ? juce::ModifierKeys::altModifier : 0);
    const juce::ModifierKeys saved = juce::ModifierKeys::currentModifiers;
    juce::ModifierKeys::currentModifiers = juce::ModifierKeys (flags);
    peer.handleMouseEvent (juce::MouseInputSource::InputSourceType::mouse,
                           juce::Point<float> (x, y) * peer.getComponent().getDesktopScaleFactor(),
                           juce::ModifierKeys (flags), 1.0f, 0.0f, time, {}, 0);
    juce::ModifierKeys::currentModifiers = saved;
}

void dispatchMouseWheel (juce::ComponentPeer& peer, float x, float y, float delta, bool command, bool shift,
                         bool smooth, std::int64_t time)
{
    const juce::Point<float> point = juce::Point<float> (x, y) * peer.getComponent().getDesktopScaleFactor();
    const int flags = (command ? juce::ModifierKeys::commandModifier : 0)
                    | (shift ? juce::ModifierKeys::shiftModifier : 0);
    const juce::ModifierKeys saved = juce::ModifierKeys::currentModifiers;
    juce::ModifierKeys::currentModifiers = juce::ModifierKeys (flags);
    peer.handleMouseEvent (juce::MouseInputSource::InputSourceType::mouse, point, juce::ModifierKeys (flags),
                           1.0f, 0.0f, time, {}, 0);
    peer.handleMouseWheel (juce::MouseInputSource::InputSourceType::mouse, point, time,
                           juce::MouseWheelDetails { 0.0f, delta, false, smooth, false }, 0);
    juce::ModifierKeys::currentModifiers = saved;
}

juce::StringArray dropNames (const std::vector<std::filesystem::path>& files)
{
    juce::StringArray names;
    for (const auto& path : files) names.add (juce::String::fromUTF8 (path.u8string().c_str()));
    return names;
}

bool dispatchFileDrop (TapeStrip& tape, const std::vector<std::filesystem::path>& files, int x, int y)
{
    const juce::StringArray names = dropNames (files);
    if (! tape.isInterestedInFileDrag (names)) return false;
    tape.fileDragEnter (names, x, y);
    tape.filesDropped (names, x, y);
    return true;
}

// Enters the drag, reads what it shows, and leaves without dropping.
template <typename Read>
auto dispatchFileHover (TapeStrip& tape, const std::vector<std::filesystem::path>& files, int x, int y, Read read)
{
    const juce::StringArray names = dropNames (files);
    tape.fileDragEnter (names, x, y);
    const auto shown = read();
    tape.fileDragExit (names);
    return shown;
}

// Enters the drag and leaves the files held there, until dispatchFileLeave.
void dispatchFileHold (TapeStrip& tape, const std::vector<std::filesystem::path>& files, int x, int y)
{
    tape.fileDragEnter (dropNames (files), x, y);
}

void dispatchFileLeave (TapeStrip& tape)
{
    tape.fileDragExit (juce::StringArray {});
}

#if DUSKSTUDIO_HAS_NATIVE_UI
imgui::DuskPanelWindow* scenarioConsolePointerWindow (const ConsoleView* view, const std::string& control,
                                                     bool allowCovered = false)
{
    auto* window = imgui::DuskPanelWindow::openForScenario ("console");
    if (view == nullptr || window == nullptr || ! window->isShown() || ! window->takesPointerForScenario()
        || (! allowCovered && view->consoleCoverForScenario() > 0.0f))
        return nullptr;
    const auto point = window->controlAtForScenario (control);
    return point && point->x >= 0.0f && point->y >= 0.0f ? window : nullptr;
}

const console::ConsoleSurfaceHost* observeScenarioConsoleDraws (const ConsoleView* view)
{
    const auto* window = imgui::DuskPanelWindow::openForScenario ("console");
    if (view == nullptr || window == nullptr || ! window->isShown()) return nullptr;
    auto* surface = view->consoleSurfaceForScenario();
    if (surface != nullptr) surface->observeDrawnStateForScenario();
    return surface;
}
#endif

} // namespace

struct MainComponent::ScenarioStripHandle final : scenario::StripHandle
{
    ScenarioStripHandle (MainComponent& ownerIn, int indexIn)
        : owner (ownerIn), index (indexIn) {}

    // A native slot's load and unload free the instance a DSP worker can be
    // inside on a live device, so they run behind the engine's process gate,
    // as the strip's own controls do.
    struct ProcessGate
    {
        explicit ProcessGate (AudioEngine& engineIn) : engine (engineIn) { engine.suspendProcessing(); }
        ~ProcessGate() { engine.resumeProcessing(); }
        ProcessGate (const ProcessGate&) = delete;
        ProcessGate& operator= (const ProcessGate&) = delete;
        AudioEngine& engine;
    };

    bool loadNativeClap (const std::filesystem::path& file, const std::string& pluginId,
                         std::string& errorOut) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_CLAP
        const ProcessGate gate (owner.engine);
        return owner.engine.getChannelStrip (index)
            .loadNativeClap (file, errorOut, pluginId);
       #else
        (void) file; (void) pluginId;
        errorOut = "built without native CLAP hosting";
        return false;
       #endif
    }

    bool loadNativeLv2 (const std::filesystem::path& file, const std::string& pluginId,
                        std::string& errorOut) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_LV2
        const ProcessGate gate (owner.engine);
        return owner.engine.getChannelStrip (index)
            .loadNativeLv2 (hostFile (file), errorOut, juce::String (pluginId.c_str()));
       #else
        (void) file; (void) pluginId;
        errorOut = "built without native LV2 hosting";
        return false;
       #endif
    }

    bool loadNativeVst3 (const std::filesystem::path& file, const std::string& pluginId,
                         std::string& errorOut) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_VST3
        const ProcessGate gate (owner.engine);
        return owner.engine.getChannelStrip (index)
            .loadNativeVst3 (file, errorOut, pluginId);
       #else
        (void) file; (void) pluginId;
        errorOut = "built without native VST3 hosting";
        return false;
       #endif
    }

    void unloadNativePlugins() override
    {
        {
            const ProcessGate gate (owner.engine);
            auto& strip = owner.engine.getChannelStrip (index);
            strip.unloadNativeClap();
            strip.unloadNativeLv2();
            strip.unloadNativeVst3();
        }

        auto& track = owner.session.track (index);
        track.nativeClapPath.clear();
        track.nativeClapPluginId.clear();
        track.nativeClapStateBase64.clear();
        track.nativeLv2Path.clear();
        track.nativeLv2PluginId.clear();
        track.nativeLv2StateBase64.clear();
        track.nativeVst3Path.clear();
        track.nativeVst3PluginId.clear();
        track.nativeVst3StateBase64.clear();
    }

    void refreshInsertButton() override
    {
        if (auto* component = insert()) component->refreshInsertButtonForCapture();
    }

    std::string insertLabel() const override
    {
        auto* component = insert();
        return component != nullptr ? component->insertLabelForScenario() : std::string();
    }

    bool openEditor() override
    {
        auto* component = insert();
        return component != nullptr && component->openPluginEditorForScenario();
    }

    void closeEditor() override
    {
        if (auto* component = insert()) component->closePluginEditorForScenario();
    }

    bool hasOpenEditor() const override
    {
        auto* component = insert();
        return component != nullptr && component->hasOpenPluginEditorForScenario();
    }

    bool hasOpenBuiltinEditor() const override
    {
        return owner.consoleView != nullptr
            && owner.consoleView->editorOpen ({ console::EditorKind::channelUnit, index });
    }

   #if defined (_WIN32) && DUSKSTUDIO_HAS_NATIVE_UI
    std::function<bool()> captureBuiltinEditorHiddenProbe() const override
    {
        if (owner.consoleView == nullptr) return {};
        const auto& editors = owner.consoleView->moduleEditorsForScenario();
        const auto* panel = editors.unitPanelForScenario (index);
        const auto* plugin = editors.unitPluginEditorForScenario (index);
        const auto panelWindow = panel != nullptr ? panel->nativeWindowHandleForScenario() : 0;
        const auto pluginWindow = plugin != nullptr ? plugin->nativeWindow() : 0;
        if ((panel != nullptr && panel->isOpen() && panelWindow == 0)
            || (plugin != nullptr && plugin->isOpen() && pluginWindow == 0)) return {};
        return platform::captureNativeWindowsHiddenProbe ({ panelWindow, pluginWindow });
    }

    bool builtinEditorDisposed() const override
    {
        const console::EditorRef unit { console::EditorKind::channelUnit, index };
        return owner.consoleView != nullptr && ! owner.consoleView->editorOpen (unit)
            && ! owner.consoleView->coveredForScenario (unit);
    }
   #endif

    bool pluginWindowMissing() const override
    {
        auto* component = insert();
        return component != nullptr && component->pluginWindowMissingForScenario();
    }

    std::uint64_t remoteEditorReportedWindow() const override
    {
        auto* component = insert();
        return component != nullptr ? component->remoteEditorReportedWindowForScenario() : 0;
    }

    bool remoteEditorWindowEmbedded() const override
    {
        auto* component = insert();
        return component != nullptr && component->remoteEditorWindowEmbeddedForScenario();
    }

    bool readEditorControl (const std::string& name, double& valueOut) const override
    {
        // The native LV2 editor drives the very instance the slot owns, so what
        // the plug-in's UI is bound to is that instance's port value.
        if (! hasOpenEditor()) return false;
       #if DUSKSTUDIO_HAS_NATIVE_LV2
        auto& strip = owner.engine.getChannelStrip (index);
        if (! strip.isNativeLv2Loaded()) return false;
        auto& slot = strip.getNativeLv2Slot();
        for (int i = 0; i < slot.paramCount(); ++i)
            if (const auto* info = slot.paramInfo (i); info != nullptr && info->name == name)
                return slot.getParamValue (info->id, valueOut);
       #else
        (void) name; (void) valueOut;
       #endif
        return false;
    }

    void clickMute() override
    {
        if (usesNativeConsole()) clickDrawnControl (".mute");
    }

    void clickSolo() override
    {
        if (usesNativeConsole()) clickDrawnControl (".solo");
    }

    bool clickArm() override
    {
        return usesNativeConsole() && clickDrawnControl (".arm");
    }

    bool armLit() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (usesNativeConsole())
        {
            const auto* drawn = drawnState();
            return drawn != nullptr && drawn->armLit;
        }
       #endif
        return false;
    }

    bool clickPrint() override
    {
        return usesNativeConsole() && clickDrawnControl (".print");
    }

    std::string printButton() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (usesNativeConsole())
            if (const auto* drawn = drawnState()) return drawn->printText;
       #endif
        return {};
    }

    bool inputSettingsOpen() const override
    {
        return owner.consoleView != nullptr && owner.consoleView->editorOpen ({ console::EditorKind::channelInput, index });
    }

    bool inputSettingsShown() const override
    {
        if (! inputSettingsOpen()) return false;
        const auto* window = owner.consoleView->ioPanelForScenario().windowForScenario();
        return window != nullptr && window->isShown();
    }

    bool openInputSettings (int mode) override
    {
        return owner.consoleView != nullptr && owner.consoleView->openInputSettingsForScenario (index, mode);
    }

    bool openHardwareInsert() override
    {
        return owner.consoleView != nullptr && owner.consoleView->openHardwareInsertForScenario (index);
    }

    bool hardwareInsertOpen() const override
    {
        return owner.consoleView != nullptr
            && owner.consoleView->editorOpen ({ console::EditorKind::channelHardwareInsert, index });
    }

    void loadBuiltin (const std::string& id) override
    {
        if (auto* component = insert()) component->loadBuiltinForScenario (id);
    }

    bool midiActivityVisible() const override
    {
        return inputSettingsOpen() && owner.consoleView->ioPanelForScenario().activityVisibleForScenario();
    }
    bool midiActivityLit() const override
    {
        return owner.consoleView != nullptr && owner.consoleView->ioPanelForScenario().activityLitForScenario (index);
    }

    void clickMonitor() override
    {
        if (usesNativeConsole()) clickDrawnControl (".monitor");
    }
    void clickAutomationMode() override
    {
        if (usesNativeConsole()) clickDrawnControl (".automation");
    }

    void restoreTrackMode (int mode) override
    {
        if (owner.consoleView != nullptr) owner.consoleView->ioPanelForScenario().chooseMode (index, mode);
    }

    bool instrumentControlsMatch (int input, bool monitor) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (usesNativeConsole())
        {
            const auto* drawn = drawnState();
            return drawn != nullptr && drawn->monitorLit == monitor
                && owner.session.track (index).midiInputIndex.load (std::memory_order_relaxed) == input
                && drawnModeMatches (*drawn, static_cast<int> (Track::Mode::Midi));
        }
       #endif
        (void) input; (void) monitor;
        return false;
    }

    bool modeControlsMatch (int mode) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (usesNativeConsole())
        {
            const auto* drawn = drawnState();
            return drawn != nullptr && drawnModeMatches (*drawn, mode);
        }
       #endif
        (void) mode;
        return false;
    }


    console::InsertHosting* insert() const
    {
        return owner.consoleView != nullptr ? owner.consoleView->insertHosting (index) : nullptr;
    }

    bool usesNativeConsole() const noexcept
    {
        return owner.consoleView != nullptr;
    }

   #if DUSKSTUDIO_HAS_NATIVE_UI
    const console::ChannelDrawnState* drawnState() const
    {
        const auto* surface = observeScenarioConsoleDraws (owner.consoleView.get());
        return surface != nullptr ? surface->channelDrawnStateForScenario (index) : nullptr;
    }

    bool drawnModeMatches (const console::ChannelDrawnState& drawn, int mode) const
    {
        return owner.consoleView != nullptr && ! drawn.ioText.empty()
            && drawn.ioText == owner.consoleView->ioPanelForScenario().summary (index)
            && owner.session.track (index).mode.load (std::memory_order_relaxed) == mode;
    }
   #endif

    bool clickDrawnControl (const char* suffix)
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto control = "track." + std::to_string (index) + suffix;
        auto* window = scenarioConsolePointerWindow (owner.consoleView.get(), control);
        return window != nullptr && window->clickControlForScenario (control);
       #else
        (void) suffix;
        return false;
       #endif
    }

    MainComponent& owner;
    const int index;
};

struct MainComponent::ScenarioAuxLaneHandle final : scenario::AuxLaneHandle
{
    ScenarioAuxLaneHandle (MainComponent& ownerIn, int laneIn)
        : owner (ownerIn), lane (laneIn) {}

    bool loadNativeClap (int slot, const std::filesystem::path& file,
                         const std::string& pluginId) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_CLAP
        auto* component = laneComponent();
        return component != nullptr
            && component->loadNativeClapForSlotForScenario (slot, file, pluginId);
       #else
        (void) slot; (void) file; (void) pluginId;
        return false;
       #endif
    }

    // The lane's own remove path: it detaches the editors and suspends audio
    // around the teardown, clears the slot's references and rebuilds, one
    // message-loop tick later.
    void unloadSlot (int slot) override
    {
        if (slot < 0 || slot >= AuxLaneParams::kMaxLanePlugins) return;
        if (auto* component = laneComponent()) component->unloadSlotForScenario (slot);
    }

    bool loadBuiltin (int slot, const std::string& unitId) override
    {
        if (slot < 0 || slot >= AuxLaneParams::kMaxLanePlugins) return false;
        auto* component = laneComponent();
        return component != nullptr
            && component->loadBuiltinForSlotForScenario (slot, unitId);
    }

    std::string builtinEditorUnit (int slot) const override
    {
        auto* component = laneComponent();
        return component != nullptr ? component->builtinEditorUnitForScenario (slot)
                                    : std::string();
    }

    std::vector<int> builtinEditorBounds (int slot) const override
    {
        auto* component = laneComponent();
        return component != nullptr ? component->builtinEditorBoundsForScenario (slot) : std::vector<int> {};
    }

    void openHardwareInsert (int slot) override
    {
        if (slot < 0 || slot >= AuxLaneParams::kMaxLanePlugins) return;
        if (auto* component = laneComponent()) component->openHardwareInsertForScenario (slot);
    }

    std::vector<int> hardwareInsertPoint (int slot, const std::string& control) const override
    {
        auto* component = laneComponent();
        return component != nullptr ? component->hardwareInsertPointForScenario (slot, control)
                                    : std::vector<int> {};
    }

    std::vector<int> returnPoint (const std::string& control) const override
    {
        auto* component = laneComponent();
        return component != nullptr ? component->returnPointForScenario (control) : std::vector<int> {};
    }

    void rebuildSlots() override
    {
        if (auto* component = laneComponent()) component->rebuildSlotsForScenario();
    }

    bool attachEditor (int slot) override
    {
        auto* component = laneComponent();
        return component != nullptr && component->attachEditorForSlotForScenario (slot);
    }

    void refreshSlot (int slot) override
    {
        if (auto* component = laneComponent()) component->refreshSlotForScenario (slot);
    }

    std::string slotLabel (int slot) const override
    {
        auto* component = laneComponent();
        return component != nullptr ? component->slotLabelForScenario (slot) : std::string();
    }

    bool captureSources (bool enabled) override
    {
        auto* component = laneComponent();
        return component != nullptr && component->captureSourcesForScenario (enabled);
    }

    std::vector<std::string> sourceRows() const override
    {
        auto* component = laneComponent();
        return component != nullptr ? component->sourceRowsForScenario() : std::vector<std::string>();
    }

    std::array<int, 2> metersDrawn (int track) const override
    {
        auto* component = laneComponent();
        return component != nullptr ? component->metersDrawnForScenario (track) : std::array<int, 2> { -1, -1 };
    }

    AuxLaneComponent* laneComponent() const
    {
        return owner.auxView != nullptr ? owner.auxView->getLaneComponent (lane) : nullptr;
    }

    MainComponent& owner;
    const int lane;
};

struct MainComponent::ScenarioGuiHost final : scenario::GuiHost
{
    explicit ScenarioGuiHost (MainComponent& ownerIn) : owner (ownerIn)
    {
        const auto check = [this] (bool passed, const char* error)
        {
            if (! passed) startupErrors.emplace_back (error);
        };
        // Launch picks the first free Untitled folder under the sessions
        // folder, which a harness run keeps out of the user's Music folder.
        const auto parent = MainComponent::defaultSessionsFolder().lexically_normal();
        const auto launchDir = scenario::currentSessionDirectory (owner.session).lexically_normal();
        check (! parent.empty() && launchDir == savecheck::unsavedSessionFolder (parent),
               "first launch did not start in the first free Untitled folder of its sessions folder");
        const auto userMusic = dusk::fs::userMusicDir().lexically_normal();
        const auto underUserMusic = userMusic.empty() ? std::filesystem::path() : parent.lexically_relative (userMusic);
        check (underUserMusic.empty() || *underUserMusic.begin() == "..",
               "first launch put its session in the user's own Music folder");
        check (timelineViewMatches (false), "the first-launch tape strip was not collapsed");
        check (stageViewMatches (Stage::Recording), "first launch did not show Recording");
        check (owner.engine.getTransport().isStopped(), "first launch started the transport");
        for (int index = 0; index < Session::kNumTracks; ++index)
        {
            const auto& track = owner.session.track (index);
            check (track.regions.empty() && track.midiRegions.current().empty(),
                   "first launch contained an audio or MIDI region");
            check (! track.recordArmed.load(), "first launch armed a track");
            check (strip (index) != nullptr, "first launch omitted a channel strip");
            launch.trackMode[(std::size_t) index] = track.mode.load();
            launch.stripOrder[(std::size_t) index] = &owner.engine.getChannelStrip (index);
        }

        launch.uiScale = uiScale();
        launch.tapeExpanded = owner.tapeStripExpanded;
        launch.sessionDir = scenario::currentSessionDirectory (owner.session);
        launch.sessionOnDisk = owner.sessionOnDisk;
        launch.midiRecoveryDir = owner.ownedMidiRecoveryDir;
        launch.masterMute = owner.session.master().mute.load();
        launch.masteringSource = owner.session.mastering().sourceFile.getFullPathName().toStdString();
        if (owner.tapeStrip != nullptr)
        {
            launch.tapeChase = owner.tapeStrip->isChaseEnabled();
            launch.tapeShowAll = owner.tapeStrip->showsAllTracksForScenario();
            launch.tapeSelectedTrack = owner.tapeStrip->getSelectedTrack();
            const auto view = owner.tapeStrip->viewForScenario();
            launch.tapeZoom = view[0];
            launch.tapeScroll = view[1];
            launch.tapeRowScroll = view[2];
            launch.tapeRowHeight = view[3];
        }
        if (owner.consoleView != nullptr)
        {
            launch.consoleBank = owner.consoleView->getBank();
            launch.consoleFocus = owner.consoleView->getFocusedStrip();
        }
    }

    const std::vector<std::string>& firstLaunchErrors() const override { return startupErrors; }

    bool pressKey (const std::string& description, char text) override
    {
        if (owner.masteringView != nullptr && owner.masteringView->panelKeyForScenario (description))
            return true;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.pianoRollShowing() && owner.pianoRoll->capturesKeyboard()
            && owner.pianoRollWindow->hasKeyboardForScenario())
            return owner.pianoRollWindow->inputForScenario (description);
       #endif
        const bool handled = dispatchKey (owner, &MainComponent::keyPressed, description, text);
        owner.keyStateChanged (false);
        expectAudioEditorShellKey();
        return handled;
    }

    // The shell hands the editor's child the keys it is not focused to take.
    void expectAudioEditorShellKey()
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.audioEditorShowing())
            owner.audioEditorWindow->expectInputForScenario();
        if (owner.pianoRollShowing())
            owner.pianoRollWindow->expectInputForScenario();
       #endif
    }

    std::function<void()> preserveKeyboardFocus() override
    {
        const int focus = owner.consoleView->getFocusedStrip();
        const int page = owner.consoleView->getBank();
        const int selection = owner.tapeStrip->getSelectedTrack();
        return [this, focus, page, selection]
        {
            owner.consoleView->restoreFocusForScenario (focus);
            owner.consoleView->setBank (page);
            owner.tapeStrip->setSelectedTrack (selection);
        };
    }

    bool builtinPointer (int track, const std::string& control, float position, bool pressed) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.consoleView != nullptr
            && owner.consoleView->moduleEditorsForScenario().unitPointerForScenario (track, control, position, pressed);
       #else
        (void) track; (void) control; (void) position; (void) pressed;
        return false;
       #endif
    }
    void closeBuiltin (int track) override
    {
        if (owner.consoleView == nullptr) return;
        owner.consoleView->closeEditor ({ console::EditorKind::sfzLibrary, track });
        owner.consoleView->closeEditor ({ console::EditorKind::channelUnit, track });
    }
    bool openSfzLibrary (int track) override
    {
        return owner.consoleView != nullptr
            && owner.consoleView->openEditor ({ console::EditorKind::sfzLibrary, track });
    }
    void closeSfzLibrary (int track) override
    {
        if (owner.consoleView != nullptr) owner.consoleView->closeEditor ({ console::EditorKind::sfzLibrary, track });
    }
    bool sfzLibraryOpen (int track) const override
    {
        return owner.consoleView != nullptr
            && owner.consoleView->editorOpen ({ console::EditorKind::sfzLibrary, track });
    }
    bool sfzLibraryPointer (int track, const std::string& control, float position, bool pressed) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.consoleView != nullptr
            && owner.consoleView->moduleEditorsForScenario().sfzLibraryPointerForScenario (track, control, position,
                                                                                          pressed);
       #else
        (void) track; (void) control; (void) position; (void) pressed;
        return false;
       #endif
    }
    bool sfzLibraryInput (int track, const std::string& input) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.consoleView != nullptr
            && owner.consoleView->moduleEditorsForScenario().sfzLibraryInputForScenario (track, input);
       #else
        (void) track; (void) input;
        return false;
       #endif
    }
    void captureSfzLibrary (int track, const std::filesystem::path& path) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.consoleView != nullptr)
            owner.consoleView->moduleEditorsForScenario().captureSfzLibraryForScenario (track, path.string());
       #else
        (void) track; (void) path;
       #endif
    }
    void captureSfzSources (int track, bool enabled) override
    {
        if (track < 0 || track >= Session::kNumTracks) return;
        auto* strip = owner.consoleView->insertHosting (track);
        if (strip == nullptr) return;
        auto& requests = sfzSources[static_cast<std::size_t> (track)];
        if (! enabled)
        {
            strip->setSfzSourceOpenForScenario ({});
            requests.reset();
            return;
        }
        requests = std::make_shared<std::vector<std::string>>();
        strip->setSfzSourceOpenForScenario ([requests] (std::string url)
        { requests->push_back (std::move (url)); });
    }
    std::vector<std::string> sfzSourceRequests (int track) const override
    {
        if (track < 0 || track >= Session::kNumTracks) return {};
        const auto& requests = sfzSources[static_cast<std::size_t> (track)];
        return requests ? *requests : std::vector<std::string> {};
    }
    bool pressEscapeThroughDisplayServer() override
    {
        juce::ComponentPeer* peer = owner.getPeer();
        return peer != nullptr
            && platform::sendEscapeThroughDisplayServer (reinterpret_cast<std::uintptr_t> (peer->getNativeHandle()));
    }
    bool clickBuiltinEditorDim (int track) override
    {
        if (! owner.consoleView->editorOpen ({ console::EditorKind::channelUnit, track })) return false;
        const auto corner = owner.getTopLevelComponent()->getLocalBounds().getTopLeft().translated (4, 4).toFloat();
        return clickAt (corner.x, corner.y, 1);
    }
    bool openAudioEditor (int track, int region) override
    {
        if (owner.audioEditorOpen() || owner.pianoRoll != nullptr) return false;
        owner.openAudioEditor (track, region);
        return owner.audioEditorOpen();
    }
    // Immediate, so a scenario cleanup leaves no child behind for the next case.
    void closeAudioEditor() override { owner.destroyAudioEditor(); }
    std::vector<double> audioEditorView() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.audioEditorShowing() && owner.audioEditorView != nullptr)
            return owner.audioEditorView->viewForScenario();
       #endif
        return {};
    }
    std::vector<double> audioEditorRuler() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.audioEditorShowing() && owner.audioEditorView != nullptr)
            return owner.audioEditorView->rulerForScenario();
       #endif
        return {};
    }
    // The editor names its controls, and "sample:<n>", "waveform" and "at:<x>,<y>"
    // address points on it; see AudioEditorView::controlPointForScenario.
    bool clickAudioEditorControl (const std::string& control)
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.audioEditorShowing() && owner.audioEditorWindow->clickControlForScenario (control);
       #else
        (void) control;
        return false;
       #endif
    }
    bool clickAudioEditorButton (const std::string& name) override { return clickAudioEditorControl (name); }
    bool doubleClickAudioEditorButton (const std::string& name) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.audioEditorShowing() && owner.audioEditorWindow->doubleClickControlForScenario (name);
       #else
        (void) name;
        return false;
       #endif
    }
    bool clickAudioEditorSample (std::int64_t sample) override
    { return clickAudioEditorControl ("sample:" + std::to_string (sample)); }
    // In design pixels from the editor body's top-left, the frame audioEditorPointer takes.
    std::vector<int> audioEditorPoint (const std::string& kind, std::int64_t sample) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        ImVec2 point;
        if (owner.audioEditorShowing() && owner.audioEditorView != nullptr
            && owner.audioEditorView->gesturePointForScenario (kind, sample, point))
            return { static_cast<int> (std::lround (point.x)), static_cast<int> (std::lround (point.y)) };
       #else
        (void) kind;
        (void) sample;
       #endif
        return {};
    }
    std::vector<std::int64_t> audioEditorSelection() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.audioEditorShowing() && owner.audioEditorView != nullptr)
            return owner.audioEditorView->selectionForScenario();
       #endif
        return {};
    }
    bool audioEditorPointer (int x, int y, bool down, int modifiers) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.audioEditorShowing()
            && owner.audioEditorWindow->pointerControlForScenario (
                   "at:" + std::to_string (x) + "," + std::to_string (y), 0.5f, down, modifiers);
       #else
        (void) x;
        (void) y;
        (void) down;
        (void) modifiers;
        return false;
       #endif
    }
    std::vector<int> audioAutomationPoint (std::int64_t sample, float value) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        ImVec2 point;
        if (owner.audioEditorShowing() && owner.audioEditorView != nullptr
            && owner.audioEditorView->automationPointForScenario (sample, value, point))
            return { static_cast<int> (std::lround (point.x)), static_cast<int> (std::lround (point.y)) };
       #else
        (void) sample;
        (void) value;
       #endif
        return {};
    }
    bool openAudioEditorOnTakes (int track) override
    {
        if (owner.pianoRoll != nullptr) return false;
        owner.openAudioEditorOnTakes (track);
        return owner.audioEditorShowing();
    }
    std::vector<std::uint64_t> audioEditorTakeLanes() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.audioEditorShowing() && owner.audioEditorView != nullptr)
            return owner.audioEditorView->takeLanesForScenario();
       #endif
        return {};
    }
    std::uint64_t audioEditorCompletedFrames() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.audioEditorShowing())
            return owner.audioEditorWindow->completedFramesForScenario();
       #endif
        return 0;
    }
    std::vector<int> audioEditorTakePoint (const std::string& kind, std::uint64_t take,
                                           std::int64_t sample) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        ImVec2 point;
        if (owner.audioEditorShowing() && owner.audioEditorView != nullptr
            && owner.audioEditorView->takePointForScenario (kind, take, sample, point))
            return { static_cast<int> (std::lround (point.x)), static_cast<int> (std::lround (point.y)) };
       #else
        (void) kind;
        (void) take;
        (void) sample;
       #endif
        return {};
    }
    bool revealAudioEditorTake (std::uint64_t take) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! owner.audioEditorShowing() || owner.audioEditorView == nullptr) return false;
        owner.audioEditorView->revealTakes (take);
        return true;
       #else
        (void) take;
        return false;
       #endif
    }
    std::vector<std::int64_t> audioEditorTakeState() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.audioEditorShowing() && owner.audioEditorView != nullptr)
            return owner.audioEditorView->takeStateForScenario();
       #endif
        return {};
    }
    std::string audioEditorTakeNotice() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.audioEditorShowing() && owner.audioEditorView != nullptr)
            return owner.audioEditorView->takeNoticeForScenario();
       #endif
        return {};
    }
    bool typeInAudioEditor (const std::string& text) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.audioEditorShowing() && owner.audioEditorWindow->typeForScenario (text);
       #else
        (void) text;
        return false;
       #endif
    }
    std::string audioEditorTakeCaption() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.audioEditorShowing() && owner.audioEditorView != nullptr)
            return owner.audioEditorView->takeCaptionForScenario();
       #endif
        return {};
    }
    bool audioEditorKeyboardFocus (bool focused) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.audioEditorShowing() && owner.audioEditorWindow->keyboardFocusForScenario (focused);
       #else
        (void) focused;
        return false;
       #endif
    }
    int audioEditorKeyboardRequests() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.audioEditorWindow != nullptr ? owner.audioEditorWindow->keyboardRequestsForScenario() : 0;
       #else
        return 0;
       #endif
    }
    bool openPiano (int track, int region) override
    {
        if (owner.pianoRoll != nullptr) return false;
        owner.openPianoRoll (track, region);
        return owner.pianoRollShowing();
    }
    void closePiano() override { owner.destroyPianoRoll(); }
    bool pressPeerKey (const std::string& description, char text) override
    {
        const bool handled = holdPeerKey (description, text);
        releasePeerKey();
        return handled;
    }
    bool holdPeerKey (const std::string& description, char text) override
    {
        if (owner.masteringView != nullptr && owner.masteringView->panelKeyForScenario (description))
            return true;
        if (alertKeyForScenario (description, text))
            return true;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.pianoRollShowing() && owner.pianoRoll->capturesKeyboard()
            && owner.pianoRollWindow->hasKeyboardForScenario())
            return owner.pianoRollWindow->inputForScenario (description);
       #endif
        juce::ComponentPeer* peer = owner.getPeer();
        if (peer == nullptr) return false;
        const bool handled = dispatchKey (*peer, &juce::ComponentPeer::handleKeyPress, description, text);
        expectAudioEditorShellKey();
        return handled;
    }
    void releasePeerKey() override
    {
        if (juce::ComponentPeer* peer = owner.getPeer())
            peer->handleKeyUpOrDown (false);
    }
    std::function<void()> unfocusWindow() override
    {
        if (auto* top = owner.getTopLevelComponent())
            top->giveAwayKeyboardFocus();
        return [this] { owner.focusCanvasOrTopModal(); };
    }
    void notePointerButton (bool down)
    {
        heldPointerPress = down;
        if (! down) heldTapePress.reset();
    }
    bool pointerAt (float x, float y, bool down, int modifiers = 0)
    {
        const ScenarioInputScope input (owner.guiScenarioPointerInput);
        juce::ComponentPeer* peer = owner.getPeer();
        if (peer == nullptr) return false;
        const auto time = std::chrono::duration_cast<std::chrono::milliseconds> (
            std::chrono::system_clock::now().time_since_epoch()).count();
        dispatchMouseButton (*peer, x, y, down, time, modifiers);
        notePointerButton (down);
        return true;
    }
    bool pianoPointer (float x, float y, bool down, int modifiers = 0)
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! owner.pianoRollShowing() || owner.pianoRoll == nullptr) return false;
        const auto point = owner.pianoRoll->bodyPointForScenario ({ x, y });
        return owner.pianoRollWindow->pointerControlForScenario (
            "at:" + std::to_string (point.x) + "," + std::to_string (point.y), 0.5f, down, modifiers);
       #else
        (void) x; (void) y; (void) down; (void) modifiers; return false;
       #endif
    }
    bool clickPianoControl (const std::string& name) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.pianoRollShowing() && owner.pianoRollWindow->clickControlForScenario (name);
       #else
        (void) name;
        return false;
       #endif
    }
   #if DUSKSTUDIO_HAS_NATIVE_UI
    bool capturePianoPixels (const std::filesystem::path& scratch, int& width, int& height,
                             std::vector<unsigned char>& pixels)
    {
        if (! owner.pianoRollShowing() || owner.pianoRoll == nullptr) return false;
        const auto file = scratch.string();
        if (! platform::captureNativeWindowToPpm (owner.pianoRollWindow->nativeWindowHandleForScenario(), file))
            return false;
        std::FILE* in = std::fopen (file.c_str(), "rb");
        if (in == nullptr) return false;
        int maxValue = 0;
        const bool header = std::fscanf (in, "P6 %d %d %d", &width, &height, &maxValue) == 3
                         && std::fgetc (in) != EOF && width > 0 && height > 0 && maxValue == 255;
        pixels.resize (header ? (std::size_t) width * (std::size_t) height * 3 : 0);
        const bool read = header && std::fread (pixels.data(), 1, pixels.size(), in) == pixels.size();
        std::fclose (in);
        return read;
    }
    bool pianoDrag (ImVec2 start, ImVec2 end)
    {
        return pianoPointer (start.x, start.y, true) && pianoPointer (end.x, end.y, true)
            && pianoPointer (end.x, end.y, false);
    }
   #endif
    bool setTimelineShown (bool shown) override
    {
        const bool original = owner.tapeStripExpanded;
        owner.setTimelineVisible (shown);
        return original;
    }
    std::vector<double> tapeView() const override
    {
        if (owner.tapeStrip == nullptr) return {};
        const auto v = owner.tapeStrip->viewForScenario();
        return { v[0], v[1], v[2], owner.tapeStripExpanded ? 1.0 : 0.0, v[3], v[4], v[5] };
    }
    void restoreTapeView (const std::vector<double>& view) override
    {
        if (owner.tapeStrip == nullptr || view.size() != 7) return;
        // Through the header button so the strip and the lit toggle agree.
        if (owner.hdrChaseBtn.getToggleState() != (view[6] > 0.5)) owner.hdrChaseBtn.triggerClick();
        owner.tapeStrip->restoreViewForScenario (view);
    }
    bool tapeWheel (float fraction, float delta, bool command, bool shift) override
    {
        auto* tape = owner.tapeStrip.get();
        juce::ComponentPeer* peer = owner.getPeer();
        if (tape == nullptr || peer == nullptr || ! tape->isShowing()) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (tape, tape->rulerPointForScenario (fraction)).toFloat();
        const auto time = std::chrono::duration_cast<std::chrono::milliseconds> (
            std::chrono::system_clock::now().time_since_epoch()).count();
        dispatchMouseWheel (*peer, point.x, point.y, delta, command, shift, false, time);
        notePointerButton (false);
        return true;
    }
    bool tapeRulerPointer (float fraction, bool down, int modifiers) override
    {
        auto* tape = owner.tapeStrip.get();
        if (tape == nullptr || ! tape->isShowing()) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (tape, tape->rulerPointForScenario (fraction)).toFloat();
        return pointerAt (point.x, point.y, down, modifiers);
    }
    std::int64_t tapeRulerSample (float fraction) const override
    {
        return owner.tapeStrip != nullptr ? owner.tapeStrip->rulerSampleForScenario (fraction) : -1;
    }
    TapeWaveforms tapeWaveforms() const override
    {
        if (owner.tapeStrip == nullptr) return {};
        return { owner.tapeStrip->waveformsReadForScenario(), owner.tapeStrip->regionsPaintedUnreadForScenario() };
    }
    bool dropFilesOnTrack (int track, const std::vector<std::filesystem::path>& files) override
    {
        auto* tape = owner.tapeStrip.get();
        if (tape == nullptr || ! tape->isShowing()) return false;
        const auto point = tape->dropPointForScenario (track);
        if (! tape->getLocalBounds().contains (point)) return false;
        return dispatchFileDrop (*tape, files, point.x, point.y);
    }
    std::vector<int> tapeDropHover (int track, const std::vector<std::filesystem::path>& files) override
    {
        auto* tape = owner.tapeStrip.get();
        if (tape == nullptr || ! tape->isShowing()) return {};
        const auto point = tape->dropPointForScenario (track);
        if (! tape->getLocalBounds().contains (point)) return {};
        const int line = dispatchFileHover (*tape, files, point.x, point.y,
                                            [tape] { return tape->dropLineXForScenario(); });
        return { line, point.x };
    }
    std::vector<int> tapeDropHold (int track, const std::vector<std::filesystem::path>& files) override
    {
        auto* tape = owner.tapeStrip.get();
        if (tape == nullptr || ! tape->isShowing()) return {};
        const auto point = tape->dropPointForScenario (track);
        if (! tape->getLocalBounds().contains (point)) return {};
        dispatchFileHold (*tape, files, point.x, point.y);
        return { tape->dropLineXForScenario(), point.x };
    }
    int tapeDropLine() const override
    {
        return owner.tapeStrip != nullptr ? owner.tapeStrip->dropLineXForScenario() : -1;
    }
    void tapeDropLeave() override
    {
        if (owner.tapeStrip != nullptr) dispatchFileLeave (*owner.tapeStrip);
    }
    int tapePaints() const override
    {
        return owner.tapeStrip != nullptr ? owner.tapeStrip->paintsForScenario() : -1;
    }
    bool tapePlayheadOnVBlank() const override
    {
        return owner.tapeStrip != nullptr && owner.tapeStrip->playheadOnVBlankForScenario();
    }
    std::int64_t tapeDropPointSample (int track) const override
    {
        return owner.tapeStrip != nullptr ? owner.tapeStrip->dropPointSampleForScenario (track) : -1;
    }
    int tapeXForSample (std::int64_t sample) const override
    {
        return owner.tapeStrip != nullptr ? owner.tapeStrip->xForSampleForScenario (sample) : -1;
    }
    void forceDropAtMouse (std::optional<bool> atMouse) override
    {
        if (owner.tapeStrip != nullptr) owner.tapeStrip->setDropAtMouseForScenario (atMouse);
    }
    std::vector<std::string> confirmationText() const override { return confirmationTextForScenario(); }
    bool captureMiniMarkers (bool enabled) override
    {
        if (owner.miniTimeline == nullptr) return false;
        owner.miniTimeline->captureMarkerPaintForScenario (enabled);
        return true;
    }
    std::vector<scenario::MiniMarkerPaint> miniMarkerPaint() const override
    {
        return owner.miniTimeline != nullptr ? owner.miniTimeline->markerPaintForScenario()
                                            : std::vector<scenario::MiniMarkerPaint> {};
    }
    std::int64_t miniTimelineEnd() const override
    {
        return owner.miniTimeline != nullptr ? owner.miniTimeline->shownEndForScenario() : -1;
    }
    bool clickMiniSample (std::int64_t sample) override
    {
        return owner.miniTimeline != nullptr && owner.miniTimeline->clickSampleForScenario (sample);
    }
    std::string miniTimelineTooltip() const override
    {
        return owner.miniTimeline != nullptr ? owner.miniTimeline->shellTooltipForScenario() : std::string {};
    }
    bool clickMiniMarker (int index) override
    {
        return owner.miniTimeline != nullptr && owner.miniTimeline->clickMarkerForScenario (index);
    }
    bool pressMiniKey (const std::string& description) override
    {
        return owner.miniTimeline != nullptr && owner.miniTimeline->pressKeyForScenario (description);
    }
    void panelFramesOnDemand (bool onDemand, bool floor) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        imgui::DuskPanelWindow::framesOnDemandForScenario (onDemand, floor);
       #else
        (void) onDemand; (void) floor;
       #endif
    }
    bool pausePanelFrames (const std::string& logTag, bool paused) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* window = imgui::DuskPanelWindow::openForScenario (logTag);
        if (window == nullptr) return false;
        window->pauseFramesForScenario (paused);
        return true;
       #else
        (void) logTag; (void) paused; return false;
       #endif
    }
    std::optional<std::uint64_t> panelFrames (const std::string& logTag) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (const auto* window = imgui::DuskPanelWindow::openForScenario (logTag))
            return window->completedFramesForScenario();
       #else
        (void) logTag;
       #endif
        return std::nullopt;
    }
    std::vector<std::string> nativePanelsClosing() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto tags = imgui::DuskPanelWindow::closingForScenario();
        for (auto& tag : imgui::DafEditorHost::closingForScenario())
            tags.push_back (std::move (tag));
        return tags;
       #else
        return {};
       #endif
    }
    std::vector<std::string> nativePanelsBehind() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return imgui::DuskPanelWindow::behindForScenario();
       #else
        return {};
       #endif
    }
    std::optional<std::uint64_t> dafEditorFrames (const std::string& logTag) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto* editor = imgui::DafEditorHost::openForScenario (logTag);
        const auto frames = editor != nullptr ? editor->completedFramesForScenario() : 0;
        return frames > 0 ? std::optional<std::uint64_t> (frames) : std::nullopt;
       #else
        (void) logTag;
        return std::nullopt;
       #endif
    }
    std::optional<std::uint64_t> dafEditorPressesHeld (const std::string& logTag) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (const auto* editor = imgui::DafEditorHost::openForScenario (logTag))
            return editor->pressesHeldForScenario();
       #else
        (void) logTag;
       #endif
        return std::nullopt;
    }
    std::uint64_t observePanelFrames (const std::string& logTag) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (auto* window = imgui::DuskPanelWindow::openForScenario (logTag))
            return window->observeFramesForScenario();
       #else
        (void) logTag;
       #endif
        return 0;
    }
    std::uint64_t panelSystemRepaints (const std::string& logTag) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (const auto* window = imgui::DuskPanelWindow::openForScenario (logTag))
            return window->systemRepaintsForScenario();
       #else
        (void) logTag;
       #endif
        return 0;
    }
    std::string panelFrameCauses (const std::string& logTag) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (const auto* window = imgui::DuskPanelWindow::openForScenario (logTag))
            return window->frameCausesForScenario();
       #else
        (void) logTag;
       #endif
        return {};
    }
    std::optional<float> panelClockAfterRest (const std::string& logTag) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (auto* window = imgui::DuskPanelWindow::openForScenario (logTag))
            return window->takeClockAfterRestForScenario();
       #else
        (void) logTag;
       #endif
        return std::nullopt;
    }
    bool panelInput (const std::string& logTag, const std::string& input) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* window = imgui::DuskPanelWindow::openForScenario (logTag);
        return window != nullptr && window->inputForScenario (input);
       #else
        (void) logTag; (void) input; return false;
       #endif
    }
    bool panelClick (const std::string& logTag, const std::string& control) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* window = imgui::DuskPanelWindow::openForScenario (logTag);
        return window != nullptr && window->clickControlForScenario (control);
       #else
        (void) logTag; (void) control; return false;
       #endif
    }
    bool panelDoubleClick (const std::string& logTag, const std::string& control) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* window = imgui::DuskPanelWindow::openForScenario (logTag);
        return window != nullptr && window->doubleClickControlForScenario (control);
       #else
        (void) logTag; (void) control; return false;
       #endif
    }
    bool panelDrag (const std::string& logTag, const std::string& control, int pixelsUp) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* window = imgui::DuskPanelWindow::openForScenario (logTag);
        return window != nullptr && window->dragControlForScenario (control, pixelsUp);
       #else
        (void) logTag; (void) control; (void) pixelsUp; return false;
       #endif
    }
    bool panelRightClick (const std::string& logTag, const std::string& control) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        using Window = imgui::DuskPanelWindow;
        auto* window = Window::openForScenario (logTag);
        return window != nullptr && window->focusForScenario()
            && window->pointerControlForScenario (control, 0.5f, true, Window::scenarioRightButton)
            && window->pointerControlForScenario (control, 0.5f, false, Window::scenarioRightButton);
       #else
        (void) logTag; (void) control; return false;
       #endif
    }
    bool panelAltClickAsFocusLeaves (const std::string& logTag, const std::string& control) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        using Window = imgui::DuskPanelWindow;
        auto* window = Window::openForScenario (logTag);
        return window != nullptr && window->focusForScenario()
            && window->pointerControlForScenario (control, 0.5f, true, Window::scenarioAlt)
            && window->keyboardFocusForScenario (false)
            && window->pointerControlForScenario (control, 0.5f, false);
       #else
        (void) logTag; (void) control; return false;
       #endif
    }
    bool panelKeyAsFocusLeaves (const std::string& logTag, const std::string& key) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* window = imgui::DuskPanelWindow::openForScenario (logTag);
        return window != nullptr && window->focusForScenario() && window->inputForScenario (key)
            && window->keyboardFocusForScenario (false);
       #else
        (void) logTag; (void) key; return false;
       #endif
    }
    bool panelPointer (const std::string& logTag, const std::string& control, float position, bool pressed) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* window = imgui::DuskPanelWindow::openForScenario (logTag);
        return window != nullptr && window->focusForScenario()
            && window->pointerControlForScenario (control, position, pressed);
       #else
        (void) logTag; (void) control; (void) position; (void) pressed; return false;
       #endif
    }
    bool panelType (const std::string& logTag, const std::string& text) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* window = imgui::DuskPanelWindow::openForScenario (logTag);
        return window != nullptr && window->typeForScenario (text);
       #else
        (void) logTag; (void) text; return false;
       #endif
    }
    int panelShown (const std::string& logTag) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto* window = imgui::DuskPanelWindow::openForScenario (logTag);
        return window == nullptr ? -1 : window->isShown() ? 1 : 0;
       #else
        (void) logTag; return -1;
       #endif
    }
    bool panelCapturesKeyboard (const std::string& logTag) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto* window = imgui::DuskPanelWindow::openForScenario (logTag);
        return window != nullptr && window->capturesKeyboardForScenario();
       #else
        (void) logTag; return false;
       #endif
    }
    bool panelHasKeyboard (const std::string& logTag) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto* window = imgui::DuskPanelWindow::openForScenario (logTag);
        return window != nullptr && window->hasKeyboardForScenario();
       #else
        (void) logTag; return false;
       #endif
    }
    bool panelKeyboardFocus (const std::string& logTag, bool focused) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* window = imgui::DuskPanelWindow::openForScenario (logTag);
        return window != nullptr && window->keyboardFocusForScenario (focused);
       #else
        (void) logTag; (void) focused; return false;
       #endif
    }
    std::optional<bool> focusWindowUnderPanelPointer (const std::string& logTag) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI && defined (__linux__)
        if (nativeWaylandWindow()) return std::nullopt;
        const auto* window = imgui::DuskPanelWindow::openForScenario (logTag);
        return window != nullptr
            && platform::focusParentUnderPointerThroughDisplayServer (window->nativeWindowHandleForScenario());
       #else
        (void) logTag; return std::nullopt;
       #endif
    }
    bool openAccessibilityFixture (const std::filesystem::path& directory) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_ACCESSKIT
        closeAccessibilityFixture();
        auto* const topLevel = owner.getTopLevelComponent();
        const auto parentHandle = topLevel != nullptr ? embedscale::nativeParentHandle (*topLevel) : 0;
        if (parentHandle == 0)
            return false;
        auto fixture = std::make_unique<a11y::AccessibilityFixture> (directory);
        const auto geometryNow = [this, fixtureAt = fixture.get()]
        {
            auto* const top = owner.getTopLevelComponent();
            if (top == nullptr)
                return imgui::DuskPanelWindow::Geometry {};
            const auto plate = fixtureAt->plateSize();
            const auto g = embedscale::childGeometryFor (
                *top, embedscale::centredChildBounds (*top, plate.width, plate.height));
            return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scale };
        };
        if (! fixture->open (parentHandle, geometryNow(), geometryNow))
            return false;
        accessibilityFixture = std::move (fixture);
        return true;
       #else
        (void) directory;
        return false;
       #endif
    }
    void closeAccessibilityFixture() override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        accessibilityFixture.reset();
       #endif
    }
    bool accessibilityFixtureReady() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return accessibilityFixture != nullptr && accessibilityFixture->attached();
       #else
        return false;
       #endif
    }
    bool accessibilityProbeFinished() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return accessibilityFixture != nullptr && accessibilityFixture->probeFinished();
       #else
        return false;
       #endif
    }
    std::vector<std::string> accessibilityFixtureActions() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (accessibilityFixture != nullptr)
            return accessibilityFixture->actions();
       #endif
        return {};
    }
    void refreshMasteringSource() override
    {
        if (owner.masteringView != nullptr) owner.masteringView->followSource();
    }
    bool clickMasteringButton (const std::string& label) override
    {
        static const std::pair<const char*, const char*> controls[] = {
            { "Load mix...", "load" }, { "Load latest mixdown", "load-latest" }, { "Export master...", "export" },
            { "|<<", "rewind" }, { "Play", "play" }, { "Stop", "stop" }, { "Reset I", "reset-loudness" }
        };
        if (owner.masteringView == nullptr || ! owner.masteringPageShowing()) return false;
        for (const auto& control : controls)
            if (label == control.first)
                return owner.masteringView->clickPageControlForScenario (control.second);
        return false;
    }
    bool clickFileMenu() override
    {
        if (! owner.menuBar.isShowing()) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (&owner.menuBar,
            owner.menuBar.getLocalBounds().getTopLeft().translated (20, owner.menuBar.getHeight() / 2)).toFloat();
        return pointerAt (point.x, point.y, true) && pointerAt (point.x, point.y, false);
    }
    bool clickMenuBar (const std::string& name) override
    {
        int x = 0, y = 0;
        if (! owner.menuBar.menuPointForScenario (name, x, y)) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (&owner.menuBar,
            owner.menuBar.getLocalBounds().getTopLeft().translated (x, y)).toFloat();
        return pointerAt (point.x, point.y, true) && pointerAt (point.x, point.y, false);
    }
    bool contextMenuItemEnabled (const std::string& text) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        ImVec2 point;
        if (owner.pianoRollShowing() && owner.pianoRoll->controlPointForScenario ("menu:" + text, point, 0.5f))
            return true;
       #endif
        return contextMenuItemEnabledForScenario (text);
    }
    std::filesystem::path quickstartDocument() const override
    {
        return MainComponent::quickstartDocumentForScenario();
    }
    std::filesystem::path executableDirectory() const override
    {
        return platform::executableDirectory();
    }
    bool clickFileBrowserControl (bool path) override
    {
        return clickFileBrowserChild ([path] (const juce::Component& child)
        { return path ? child.getName() == "path" : child.getTitle() == "Files"; }, true);
    }
    bool clickFileBrowserUp() override
    {
        return clickFileBrowserChild ([] (const juce::Component& child) { return child.getName() == "up"; }, false);
    }
    bool clickFileBrowserFileField() override
    {
        return clickFileBrowserChild ([] (const juce::Component& child)
                                      { return dynamic_cast<const juce::TextEditor*> (&child) != nullptr; }, false);
    }
    std::string fileBrowserFocus() const override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty() || stack.back()->getBody() == nullptr) return {};
        for (auto* child : stack.back()->getBody()->getChildren())
        {
            if (! child->hasKeyboardFocus (true)) continue;
            for (auto* inner : child->getChildren())
            {
                if (! inner->hasKeyboardFocus (true)) continue;
                if (inner->getName() == "path") return "path";
                if (inner->getName() == "up") return "up";
                if (inner->getTitle() == "Files") return "Files";
                if (dynamic_cast<const juce::TextEditor*> (inner) != nullptr) return "file";
                return "other";
            }
            if (const auto* button = dynamic_cast<const juce::TextButton*> (child))
                return button->getButtonText().toStdString();
            return "other";
        }
        return {};
    }
    template <typename Matches>
    bool clickFileBrowserChild (Matches matches, bool nearLeftEdge)
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty() || stack.back()->getBody() == nullptr) return false;
        for (auto* container : stack.back()->getBody()->getChildren())
            for (auto* child : container->getChildren())
                if (child->isShowing() && matches (*child))
                {
                    auto centre = child->getLocalBounds().getCentre();
                    if (nearLeftEdge) centre = centre.withX (20);
                    const auto point = owner.getTopLevelComponent()->getLocalPoint (child, centre).toFloat();
                    return pointerAt (point.x, point.y, true) && pointerAt (point.x, point.y, false);
                }
        return false;
    }
    // The newest modal's showing, enabled button reading `label`, or null.
    juce::TextButton* modalButtonLabelled (const std::string& label) const
    {
        juce::TextButton* found = nullptr;
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty() || stack.back()->getBody() == nullptr) return found;
        for (auto* child : stack.back()->getBody()->getChildren())
            if (auto* button = dynamic_cast<juce::TextButton*> (child);
                button != nullptr && button->isShowing() && button->isEnabled()
                && button->getButtonText().toStdString() == label)
                return button;
        return found;
    }
    std::vector<int> modalButtonPoint (const std::string& label) const override
    {
        if (EmbeddedModal::activeModalStack().empty() && owner.masteringView != nullptr)
        {
            const auto at = owner.masteringView->exportControlForScenario (label);
            if (! at) return {};
            const auto page = owner.masteringPageArea();
            return { page[0] + (int) std::lround ((*at)[0]), page[1] + (int) std::lround ((*at)[1]) };
        }
        auto* button = modalButtonLabelled (label);
        if (button == nullptr) return {};
        const auto point = owner.getTopLevelComponent()->getLocalPoint (button, button->getLocalBounds().getCentre());
        return { point.x, point.y };
    }
    bool clickModalButton (const std::string& label) override
    {
        if (clickAlertButtonForScenario (label)) return true;
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty())
            return owner.masteringView && owner.masteringView->clickExportForScenario (label);
        if (stack.back()->getBody() == nullptr) return false;
        auto* button = modalButtonLabelled (label);
        if (button == nullptr) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (
            button, button->getLocalBounds().getCentre()).toFloat();
        return pointerAt (point.x, point.y, true) && pointerAt (point.x, point.y, false);
    }
    std::vector<std::string> multiImportRows() const override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty()) return {};
        const auto* picker = dynamic_cast<const MultiImportTargetPicker*> (stack.back()->getBody());
        return picker != nullptr ? picker->rowsForScenario() : std::vector<std::string> {};
    }
    std::vector<std::string> multiImportTargetText() const override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty()) return {};
        const auto* picker = dynamic_cast<const MultiImportTargetPicker*> (stack.back()->getBody());
        return picker != nullptr ? picker->targetTextForScenario() : std::vector<std::string> {};
    }
    std::vector<std::string> importTargetRows() const override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty()) return {};
        const auto* picker = dynamic_cast<const ImportTargetPicker*> (stack.back()->getBody());
        return picker != nullptr ? picker->rowsForScenario() : std::vector<std::string> {};
    }
    bool clickMultiImportTarget (int row) override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty()) return false;
        const auto* picker = dynamic_cast<const MultiImportTargetPicker*> (stack.back()->getBody());
        int x = 0, y = 0;
        if (picker == nullptr || ! picker->targetPointForScenario (row, x, y)) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (picker,
            picker->getLocalBounds().getTopLeft().translated (x, y)).toFloat();
        return pointerAt (point.x, point.y, true) && pointerAt (point.x, point.y, false);
    }
    std::vector<std::string> dpImportSummary() const override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty()) return {};
        const auto* dialog = dynamic_cast<const DpImportDialog*> (stack.back()->getBody());
        return dialog != nullptr ? dialog->summaryForScenario() : std::vector<std::string> {};
    }
    bool clickPianoCcToggle() override
    {
        return clickPianoControl ("toggle-cc");
    }
    bool pianoCcPointer (std::int64_t tick, int value, bool down) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! owner.pianoRollShowing()) return false;
        ImVec2 point;
        if (! owner.pianoRoll->notePointForScenario (tick, 60, point)) return false;
        const auto lane = owner.pianoRoll->laneBoundsForScenario (true);
        if (lane[3] <= 0) return false;
        point.y = static_cast<float> (lane[1] + lane[3] - static_cast<double> (value) / 127 * lane[3]);
        return pianoPointer (point.x, point.y, down);
       #else
        (void) tick; (void) value; (void) down; return false;
       #endif
    }
    bool pianoNotePointer (std::int64_t tick, int pitch, bool down, int modifiers) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        ImVec2 point;
        return owner.pianoRollShowing() && owner.pianoRoll->notePointForScenario (tick, pitch, point)
            && pianoPointer (point.x, point.y, down, modifiers);
       #else
        (void) tick; (void) pitch; (void) down; (void) modifiers; return false;
       #endif
    }
    bool pianoKeyPointer (int pitch, bool down) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        ImVec2 point;
        return owner.pianoRollShowing() && owner.pianoRoll->keyPointForScenario (pitch, point)
            && pianoPointer (point.x, point.y, down);
       #else
        (void) pitch; (void) down; return false;
       #endif
    }
    bool pausePianoFrames (bool paused) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! owner.pianoRollShowing()) return false;
        owner.pianoRollWindow->pauseFramesForScenario (paused);
        return true;
       #else
        (void) paused; return false;
       #endif
    }
    std::uint64_t pianoCompletedFrames() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.pianoRollShowing() ? owner.pianoRollWindow->completedFramesForScenario() : 0;
       #else
        return 0;
       #endif
    }
    std::vector<int> pianoSelection() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.pianoRollShowing() ? owner.pianoRoll->selectionForScenario() : std::vector<int> {};
       #else
        return {};
       #endif
    }
    std::int64_t pianoEditCursor() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.pianoRollShowing() ? owner.pianoRoll->editCursorForScenario() : -1;
       #else
        return -1;
       #endif
    }
    int pianoCcController() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.pianoRollShowing() ? owner.pianoRoll->optionsForScenario()[2] : -1;
       #else
        return -1;
       #endif
    }

    bool clickTimeFormat() override
    {
        return owner.transportBar != nullptr && owner.transportBar->clickTimeFormatForScenario();
    }
    bool clickRecord() override
    { return owner.transportBar != nullptr && owner.transportBar->clickRecordForScenario(); }
    bool clickMidiMerge() override
    { return owner.transportBar != nullptr && owner.transportBar->clickMidiMergeForScenario(); }

    std::vector<std::string> midiMergeObstructions() const override
    {
        if (owner.transportBar == nullptr) return { "there is no transport bar" };
        const auto& toggle = owner.transportBar->midiMergeButtonForScenario();
        if (! toggle.isShowing()) return { "the toggle is not showing" };
        std::vector<std::string> found;
        const auto name = [] (const juce::TextButton& button)
        {
            const auto text = button.getButtonText().toStdString();
            return "\"" + (text.empty() ? button.getName().toStdString() : text) + "\"";
        };
        const auto area = owner.getLocalArea (&toggle, toggle.getLocalBounds());
        const auto overlaps = [this, &found, &name, area] (const juce::TextButton& button)
        {
            if (button.isShowing() && owner.getLocalArea (&button, button.getLocalBounds()).intersects (area))
                found.push_back ("the " + name (button) + " button is laid over it");
        };
        for (const auto& bank : owner.bankButtons) overlaps (*bank);
        for (const juce::TextButton* button : { &owner.hdrSnapBtn, &owner.hdrSnapResBtn, &owner.hdrZoomOutBtn,
                                    &owner.hdrZoomInBtn, &owner.hdrZoomFitBtn, &owner.hdrChaseBtn,
                                    &owner.recordingStageBtn, &owner.mixingStageBtn,
                                    &owner.masteringStageBtn, &owner.auxStageBtn })
            overlaps (*button);
        auto* top = owner.getTopLevelComponent();
        const auto centre = top->getLocalPoint (&toggle, toggle.getLocalBounds().getCentre());
        const auto* shown = top->getComponentAt (centre);
        if (shown != &toggle)
        {
            const auto* button = dynamic_cast<const juce::TextButton*> (shown);
            found.push_back ("a click on its centre lands on "
                             + (shown == nullptr ? std::string ("nothing")
                                : button != nullptr ? "the " + name (*button) + " button"
                                : "\"" + shown->getName().toStdString() + "\""));
        }
        return found;
    }
    std::uint32_t midiMergePaint() override
    {
        return owner.transportBar != nullptr ? owner.transportBar->midiMergePaintForScenario() : 0;
    }

    bool clickPianoMidiMerge() override
    {
        return clickPianoControl ("midi-merge");
    }
    std::array<int, 4> midiMergeControls() const override
    {
        std::array<int, 4> states { -1, -1, -1, -1 };
        const auto inspect = [&states, this] (const juce::Component* parent, std::size_t offset, int minimumWidth)
        {
            if (parent == nullptr) return;
            for (const auto* child : parent->getChildren())
                if (const auto* button = dynamic_cast<const juce::TextButton*> (child);
                    button != nullptr && button->getButtonText() == "MIDI Merge")
                {
                    if (! button->isShowing() || button->getWidth() < minimumWidth
                        || ! parent->getLocalBounds().contains (button->getBounds())) return;
                    states[offset] = button->getToggleState() ? 1 : 0;
                    states[offset + 1] = button->isEnabled() ? 1 : 0;
                    return;
                }
        };
        inspect (owner.transportBar.get(), 0, 64);
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.pianoRollShowing())
        {
            const auto piano = owner.pianoRoll->mergeStateForScenario();
            states[2] = piano[0];
            states[3] = piano[1];
        }
       #endif
        return states;
    }

    std::string dspReadout() const override
    {
        return owner.systemStatusBar != nullptr ? owner.systemStatusBar->dspReadoutForScenario()
                                                : std::string();
    }

    bool doubleClickDspReadout() override
    {
        auto* bar = owner.systemStatusBar.get();
        if (bar == nullptr || ! bar->isShowing()) return false;
        const auto point = owner.getTopLevelComponent()
                               ->getLocalPoint (bar, bar->dspSegmentBounds().getCentre()).toFloat();
        return clickAt (point.x, point.y, 2);
    }

    bool pinDspReadings (std::optional<DspReadings> readings) override
    {
        if (owner.systemStatusBar == nullptr) return false;
        owner.systemStatusBar->pinReadingsForScenario (readings);
        return true;
    }

    std::uint32_t dspReadoutPaint() override
    {
        return owner.systemStatusBar != nullptr ? owner.systemStatusBar->dspPaintForScenario() : 0;
    }

    bool dspReadoutFits() const override
    {
        return owner.systemStatusBar != nullptr && owner.systemStatusBar->dspReadoutFitsForScenario();
    }

    int consolePageCount() const override { return owner.consoleView->numBanks(); }
    bool consolePageMatches (int index) const override
    {
        auto* view = owner.consoleView.get();
        if (view == nullptr || ! view->isShowing() || view->getBank() != index) return false;
        const auto range = view->rangeForBank (index);
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (nativeConsoleActive())
        {
            const auto* surface = observeConsoleDraws();
            if (surface == nullptr || surface->drawnPageForScenario() != index) return false;
            const bool allTracks = view->consoleModelForScenario().showsAllTracks();
            for (int track = 0; track < Session::kNumTracks; ++track)
            {
                const bool expected = allTracks || (track + 1 >= range.first && track + 1 <= range.second);
                if ((surface->channelDrawnStateForScenario (track) != nullptr) != expected) return false;
            }
            return true;
        }
       #endif
        return false;
    }

    bool timelineViewMatches (bool expanded) const override
    {
        return owner.tapeStrip != nullptr && owner.tapeStripExpanded == expanded
            && owner.tapeStrip->isShowing() == expanded;
    }

    MoveResizeProbe captureConsoleMoveResize() const override
    {
       #if defined (__linux__) && DUSKSTUDIO_HAS_NATIVE_UI
        if (! nativeWaylandWindow())
            if (const auto* window = imgui::DuskPanelWindow::openForScenario ("console"))
                return platform::captureX11MoveResize (window->nativeWindowHandleForScenario());
       #endif
        return {};
    }

    bool stripCompact (int index) const override
    {
        if (nativeConsoleActive())
            return owner.consoleView != nullptr && index >= 0 && index < Session::kNumTracks
                && owner.consoleView->consoleModelForScenario().compact();
        return false;
    }

    bool grMetersShown() const override
    {
        auto* console = owner.consoleView.get();
        if (console == nullptr) return false;
        if (nativeConsoleActive())
        {
            for (int track = 0; track < Session::kNumTracks; ++track)
                if (consoleDrew ("strip:" + std::to_string (track))
                    && ! consoleDrew ("track." + std::to_string (track) + ".gr"))
                    return false;
            for (int bus = 0; bus < Session::kNumBuses; ++bus)
                if (! consoleDrew ("bus." + std::to_string (bus) + ".gr")) return false;
            return consoleDrew ("master.gr");
        }
        return false;
    }

    std::string stripSendLabel (int track, int send) const override
    {
        if (nativeConsoleActive())
        {
            if (owner.consoleView == nullptr || track < 0 || track >= Session::kNumTracks || send < 0
                || send >= ChannelStripParams::kNumAuxSends)
                return {};
            const auto db = owner.consoleView->consoleModelForScenario().channel (track).auxSendDb[(std::size_t) send];
            return auxSendCaption (db, owner.session.track (track).strip.auxSendPreFader[(std::size_t) send].load());
        }
        return {};
    }

    std::optional<std::string> stripFilterText (int track, bool highPass) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (nativeConsoleActive())
        {
            const auto* surface = observeConsoleDraws();
            const auto* drawn = surface != nullptr ? surface->channelDrawnStateForScenario (track) : nullptr;
            if (drawn == nullptr) return std::nullopt;
            const auto& text = highPass ? drawn->highPassText : drawn->lowPassText;
            return text.empty() ? std::nullopt : std::optional<std::string> (text);
        }
       #endif
        return std::nullopt;
    }

    std::string clockText() const override
    {
        return owner.transportBar != nullptr ? owner.transportBar->clockTextForScenario() : std::string {};
    }
    std::int64_t lastTapMs() const override
    {
        return owner.transportBar != nullptr ? owner.transportBar->lastTapForScenario() : -1;
    }

    void switchToStage (Stage stage) override
    {
        switch (stage)
        {
            case Stage::Recording: owner.switchToStage (AudioEngine::Stage::Recording); break;
            case Stage::Mixing: owner.switchToStage (AudioEngine::Stage::Mixing); break;
            case Stage::Aux: owner.switchToStage (AudioEngine::Stage::Aux); break;
            case Stage::Mastering: owner.switchToStage (AudioEngine::Stage::Mastering); break;
        }
    }

    bool clickStage (Stage stage) override
    {
        auto* button = &owner.recordingStageBtn;
        switch (stage)
        {
            case Stage::Recording: break;
            case Stage::Mixing: button = &owner.mixingStageBtn; break;
            case Stage::Aux: button = &owner.auxStageBtn; break;
            case Stage::Mastering: button = &owner.masteringStageBtn; break;
        }
        if (! button->isShowing()) return false;
        button->triggerClick();
        return true;
    }

    bool stageViewMatches (Stage stage) const override
    {
        const auto showing = [] (const auto& component)
        { return component != nullptr && component->isShowing(); };
        const bool console = stage == Stage::Recording || stage == Stage::Mixing;
        return showing (owner.consoleView) == console
            && showing (owner.transportBar) == console
            && showing (owner.auxView) == (stage == Stage::Aux)
            && owner.masteringPageShowing() == (stage == Stage::Mastering)
            && owner.recordingStageBtn.getToggleState() == (stage == Stage::Recording)
            && owner.mixingStageBtn.getToggleState() == (stage == Stage::Mixing)
            && owner.auxStageBtn.getToggleState() == (stage == Stage::Aux)
            && owner.masteringStageBtn.getToggleState() == (stage == Stage::Mastering);
    }

    bool stripStageControlsMatch (int index, bool mixing) const override
    {
        auto* console = owner.consoleView.get();
        if (console == nullptr || index < 0 || index >= Session::kNumTracks) return false;
        if (nativeConsoleActive())
        {
            // The layout the strip gets wherever its page is, as the JUCE path pages to it.
            const auto& model = console->consoleModelForScenario();
            const auto layout = console->channelLayoutForScenario (index);
            if (! consoleShown() || ! layout || model.mixing != mixing) return false;
            for (const auto* rect : { &layout->ioConfig, &layout->monitor, &layout->arm, &layout->print })
                if (rect->isEmpty() != mixing) return false;
            if (model.compact()) return ! layout->auxCompactPill.isEmpty();
            return std::none_of (layout->auxKnob.begin(), layout->auxKnob.end(),
                                 [] (const auto& knob) { return knob.isEmpty(); });
        }
        return false;
    }

    scenario::StripHandle* strip (int index) override
    {
        if (index < 0 || index >= Session::kNumTracks) return nullptr;
        auto& handle = strips[(std::size_t) index];
        if (handle == nullptr)
            handle = std::make_unique<ScenarioStripHandle> (owner, index);
        return handle->insert() != nullptr ? handle.get() : nullptr;
    }

    scenario::AuxLaneHandle* auxLane (int index) override
    {
        if (index < 0 || index >= Session::kNumAuxLanes) return nullptr;
        auto& handle = lanes[(std::size_t) index];
        if (handle == nullptr)
            handle = std::make_unique<ScenarioAuxLaneHandle> (owner, index);
        return handle->laneComponent() != nullptr ? handle.get() : nullptr;
    }

    bool automationView (StripKind kind, int index,
                         std::string& label, bool& faderEnabled) override
    {
        const auto read = [&label, &faderEnabled] (const auto* component)
        {
            if (component == nullptr) return false;
            label = component->autoModeLabelForScenario();
            faderEnabled = component->faderEnabledForScenario();
            return true;
        };
        if (nativeConsoleActive() && kind != StripKind::Aux)
        {
            const auto id = kind == StripKind::Channel ? "track." + std::to_string (index)
                          : kind == StripKind::Bus ? "bus." + std::to_string (index) : std::string ("master");
            const auto mode = consoleNodeById (id + ".automation");
            const auto fader = consoleNodeById (id + ".fader");
            if (! mode || ! fader) return false;
            label = console::auxlane::automationLabel ((int) mode->value);
            faderEnabled = fader->enabled;
            return true;
        }
        switch (kind)
        {
            case StripKind::Channel:
            case StripKind::Bus:
            case StripKind::Master:
                return false;
            case StripKind::Aux:
                return read (owner.auxView != nullptr ? owner.auxView->getLaneComponent (index) : nullptr);
        }
        return false;
    }

    bool clickContextMenuItem (const std::string& text) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.audioEditorShowing() && clickAudioEditorControl ("menu:" + text))
            return true;
        if (clickPianoControl ("menu:" + text)) return true;
       #endif
        return clickContextMenuItemForScenario (text);
    }
    bool contextMenuKey (const std::string& description) override
    {
        return contextMenuKeyForScenario (description);
    }
    bool closeContextMenuWindow() override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (auto* window = openPanel ("context-menu"))
        {
            window->close();
            return true;
        }
       #endif
        return false;
    }
    bool contextMenuNative() const override { return contextMenuNativeForScenario(); }
    int contextMenusOpened() const override { return contextMenusOpenedForScenario(); }
    std::vector<int> contextMenuItemPoint (const std::string& text) const override
    {
        int x = 0, y = 0;
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty() || ! contextMenuItemPointForScenario (text, x, y)) return {};
        auto* body = stack.back()->getBody();
        const auto at = owner.getTopLevelComponent()->getLocalPoint (body, body->getLocalBounds().getTopLeft().translated (x, y));
        return { at.x, at.y };
    }

    bool alertNative() const override { return alertNativeForScenario(); }
    std::vector<int> alertControlPoint (const std::string& control) const override
    {
        int x = 0, y = 0;
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty() || ! alertControlPointForScenario (control, x, y)) return {};
        auto* body = stack.back()->getBody();
        const auto at = owner.getTopLevelComponent()->getLocalPoint (body, body->getLocalBounds().getTopLeft().translated (x, y));
        return { at.x, at.y };
    }

    std::vector<std::string> midiBindingRows() const override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty()) return {};
        const auto* panel = dynamic_cast<const MidiBindingsPanel*> (stack.back()->getBody());
        return panel != nullptr ? panel->rowsForScenario() : std::vector<std::string> {};
    }

    bool clickMidiBindingRemove (int row) override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty()) return false;
        auto* panel = dynamic_cast<MidiBindingsPanel*> (stack.back()->getBody());
        auto* button = panel != nullptr ? panel->removeButtonForScenario (row) : nullptr;
        if (button == nullptr || ! button->isShowing()) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (button, button->getLocalBounds().getCentre()).toFloat();
        return clickAt (point.x, point.y, 1);
    }

    std::vector<int> modalLayout() const override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty() || stack.back()->getBody() == nullptr) return {};
        const auto area = owner.getLocalArea (stack.back()->getBody(), stack.back()->getBody()->getLocalBounds());
        return { area.getX(), area.getY(), area.getWidth(), area.getHeight(),
                 owner.getWidth(), owner.getHeight(), stack.back()->dimmedForScenario() ? 1 : 0 };
    }

    bool modalHasKeyboardFocus() const override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        auto* body = stack.empty() ? nullptr : stack.back()->getBody();
        return body != nullptr && body->hasKeyboardFocus (true);
    }

    bool modalBodyOnTop() const override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        auto* body = stack.empty() ? nullptr : stack.back()->getBody();
        auto* top = owner.getTopLevelComponent();
        if (body == nullptr || top == nullptr) return false;
        auto* shown = top->getComponentAt (top->getLocalPoint (body, body->getLocalBounds().getCentre()));
        return shown != nullptr && (shown == body || body->isParentOf (shown));
    }

    std::vector<std::string> contextMenuItems() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.pianoRollShowing() && owner.pianoRoll->popupForScenario())
            return owner.pianoRoll->menuItemsForScenario();
       #endif
        return contextMenuItemsForScenario();
    }

    // Just inside the window's top-left corner, which a centred body and its
    // frame leave uncovered.
    bool clickModalBackdrop() override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty() || stack.back()->getBody() == nullptr) return false;
        const auto corner = owner.getLocalBounds().getTopLeft().translated (6, 6);
        const auto body = owner.getLocalArea (stack.back()->getBody(), stack.back()->getBody()->getLocalBounds());
        if (body.expanded (24).contains (corner)) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (&owner, corner).toFloat();
        return clickAt (point.x, point.y, 1);
    }

    bool clickModalAt (float xFraction, float yFraction) override
    {
        if (clickContextMenuAtForScenario (xFraction, yFraction)) return true;
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty() || stack.back()->getBody() == nullptr) return false;
        auto* body = stack.back()->getBody();
        const auto local = body->getLocalBounds().getRelativePoint (xFraction, yFraction);
        const auto point = owner.getTopLevelComponent()->getLocalPoint (body, local).toFloat();
        return clickAt (point.x, point.y, 1);
    }

    bool clickFader (int index, bool readout, bool right) override
    {
        if (nativeConsoleActive())
            return index >= 0 && index < Session::kNumTracks
                && clickConsoleControl ("track." + std::to_string (index) + (readout ? ".fader.value" : ".fader"), 1, right);
        return false;
    }

    bool faderEditing (int index) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (nativeConsoleActive())
        {
            const auto* surface = observeConsoleDraws();
            const auto* drawn = surface != nullptr ? surface->channelDrawnStateForScenario (index) : nullptr;
            return drawn != nullptr && drawn->faderEditing;
        }
       #endif
        return false;
    }
    double faderValue (int index) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (nativeConsoleActive())
        {
            const auto* surface = observeConsoleDraws();
            const auto* drawn = surface != nullptr ? surface->channelDrawnStateForScenario (index) : nullptr;
            return drawn != nullptr ? static_cast<double> (drawn->faderDb) : 0.0;
        }
       #endif
        return 0.0;
    }

    bool virtualKeyboardOpen() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.virtualKeyboardWindow != nullptr && owner.virtualKeyboardWindow->isOpen();
       #else
        return false;
       #endif
    }
    bool tunerOpen() const override { return owner.tuner != nullptr; }

    bool inputVirtualKeyboard (const std::string& key) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return virtualKeyboardOpen() && owner.virtualKeyboardWindow->inputForScenario (key);
       #else
        return false;
       #endif
    }
    void closeVirtualKeyboard() override { owner.closeVirtualKeyboard(); }
    bool clickVirtualKeyboardButton() override
    { return owner.transportBar != nullptr && owner.transportBar->clickKeyboardForScenario(); }
    bool clickVirtualKeyboardDim() override
    {
        if (! virtualKeyboardOpen()) return false;
        const auto corner = owner.getTopLevelComponent()->getLocalBounds().getTopLeft().translated (4, 4).toFloat();
        return clickAt (corner.x, corner.y, 1);
    }
    bool canvasHasKeyboardFocus() const override { return owner.hasKeyboardFocus (false); }

    bool openAudioSettings() override
    {
        const bool wasOpen = audioSettingsOpen();
        owner.openAudioSettings();
        if (! audioSettingsOpen()) return false;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        // Counted as input to draw, so the next step waits for the panel's first
        // frames rather than a delay a slow renderer can outlast.
        if (! wasOpen) owner.audioSettingsWindow->expectInputForScenario();
       #endif
        return true;
    }
    void closeAudioSettings (std::function<void()> afterClose) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (afterClose) owner.handOffAudioSettings (std::move (afterClose));
        else owner.closeAudioSettings();
       #else
        if (afterClose) afterClose();
       #endif
    }
    bool audioSettingsOpen() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.audioSettingsWindow != nullptr && owner.audioSettingsWindow->isOpen();
       #else
        return false;
       #endif
    }
    bool clickAudioSettingsControl (const std::string& control) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return audioSettingsOpen() && owner.audioSettingsWindow->clickControlForScenario (control);
       #else
        (void) control;
        return false;
       #endif
    }
    bool inputAudioSettings (const std::string& input) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return audioSettingsOpen() && owner.audioSettingsWindow->inputForScenario (input);
       #else
        (void) input;
        return false;
       #endif
    }
    bool pointerAudioSettings (const std::string& control, float position, bool pressed) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return audioSettingsOpen()
            && owner.audioSettingsWindow->pointerControlForScenario (control, position, pressed);
       #else
        (void) control;
        (void) position;
        (void) pressed;
        return false;
       #endif
    }
    bool captureAudioSettings (const std::filesystem::path& path) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! audioSettingsOpen()) return false;
        owner.audioSettingsWindow->captureNextFrameTo (path.u8string());
        return true;
       #else
        (void) path;
        return false;
       #endif
    }
    bool openStartupDialog (const std::vector<std::filesystem::path>& sessions, bool runChoice) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.startupWindow != nullptr) return false;
        startupChoiceMade.clear();
        owner.startupChoiceForScenario = [this, runChoice]
        {
            const auto* view = owner.startupView;
            if (view == nullptr) startupChoiceMade = "skip";
            else switch (view->chosenAction())
            {
                case imgui::StartupAction::openRecent: startupChoiceMade = "recent:" + view->chosenPath(); break;
                case imgui::StartupAction::newSession:
                    startupChoiceMade = "new:" + std::to_string (view->chosenTemplate()); break;
                case imgui::StartupAction::openFile:   startupChoiceMade = "open-file"; break;
                case imgui::StartupAction::quit:       startupChoiceMade = "quit"; break;
                case imgui::StartupAction::skip:
                case imgui::StartupAction::none:       startupChoiceMade = "skip"; break;
            }
            return ! runChoice;
        };
        if (owner.openStartupPanel (imgui::scanRecentSessions (sessions))) return true;
        owner.startupChoiceForScenario = {};
        return false;
       #else
        (void) sessions;
        (void) runChoice;
        return false;
       #endif
    }
    bool startupDialogOpen() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.startupWindow != nullptr && owner.startupWindow->isOpen();
       #else
        return false;
       #endif
    }
    bool showStartupUpdate (const std::string& tag) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.startupView == nullptr) return false;
        owner.startupView->setUpdateAvailable (tag);
        return true;
       #else
        (void) tag;
        return false;
       #endif
    }
    void closeStartupDialog() override
    {
        owner.startupChoiceForScenario = {};
       #if DUSKSTUDIO_HAS_NATIVE_UI
        owner.startupView = nullptr;
        owner.startupWindow.reset();
       #endif
        owner.startupDim.reset();
    }
    bool clickStartupControl (const std::string& control) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! startupDialogOpen()) return false;
        if (control == "scroll-down") return owner.startupWindow->inputForScenario (control);
        return owner.startupWindow->clickControlForScenario (control);
       #else
        (void) control;
        return false;
       #endif
    }
    bool doubleClickStartupControl (const std::string& control) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return startupDialogOpen() && owner.startupWindow->doubleClickControlForScenario (control);
       #else
        (void) control;
        return false;
       #endif
    }
    bool scrollStartupList (float wheel) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return startupDialogOpen() && owner.startupWindow->scrollForScenario (wheel);
       #else
        (void) wheel;
        return false;
       #endif
    }
    int startupSelectedRow() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.startupView != nullptr ? owner.startupView->selectedRecent() : -2;
       #else
        return -2;
       #endif
    }
    std::string startupChoice() const override { return startupChoiceMade; }
   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::DuskPanelWindow* openPanel (const std::string& panel) const
    {
        // A window still open while its editor closes is not one these may read.
        if (panel == "audio-editor") return owner.audioEditorShowing() ? owner.audioEditorWindow.get() : nullptr;
        if (panel == "piano-roll") return owner.pianoRollShowing() ? owner.pianoRollWindow.get() : nullptr;
        if (panel == "startup")
            return owner.startupWindow != nullptr && owner.startupWindow->isOpen() ? owner.startupWindow.get() : nullptr;
        if (panel == "settings")
            return owner.audioSettingsWindow != nullptr && owner.audioSettingsWindow->isOpen()
                ? owner.audioSettingsWindow.get() : nullptr;
        return imgui::DuskPanelWindow::openForScenario (panel);
    }
   #endif
    std::array<int, 2> panelNameGlyphs (const std::string& panel) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (const auto* window = openPanel (panel))
            if (const auto names = window->nameGlyphsForScenario())
                return { names->drawn, names->missing };
       #else
        (void) panel;
       #endif
        return { -1, -1 };
    }
    std::string panelNameText (const std::string& panel) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (const auto* window = openPanel (panel))
            if (const auto names = window->nameGlyphsForScenario())
                return names->text;
       #else
        (void) panel;
       #endif
        return {};
    }
    bool capturePanel (const std::string& panel, const std::filesystem::path& path) override
    {
        if (panel == "main")
        {
            juce::ComponentPeer* peer = owner.getTopLevelComponent() != nullptr
                                      ? owner.getTopLevelComponent()->getPeer() : nullptr;
            return peer != nullptr && ! nativeWaylandWindow()
                && platform::captureNativeWindowToPpm (reinterpret_cast<std::uintptr_t> (peer->getNativeHandle()),
                                                       path.u8string());
        }
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto* window = openPanel (panel);
        return window != nullptr
            && platform::captureNativeWindowToPpm (window->nativeWindowHandleForScenario(), path.u8string());
       #else
        (void) panel;
        (void) path;
        return false;
       #endif
    }
    double uiScale() const override { return embedscale::globalScale(); }
    void restoreUiScale (float scale) override { owner.restoreUiScaleForScenario (scale); }
    bool lightAppearance() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return imgui::lightAppearance();
       #else
        return false;
       #endif
    }
    void setLightAppearance (bool light) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        imgui::setLightAppearance (light);
       #else
        (void) light;
       #endif
    }
    std::vector<int> mainWindowBounds() const override
    {
        const auto* window = owner.getTopLevelComponent();
        const juce::ComponentPeer* peer = window != nullptr ? window->getPeer() : nullptr;
        if (peer == nullptr) return {};
        const auto bounds = peer->getBounds();
        return { bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight(), peer->isFullScreen() ? 1 : 0 };
    }
    std::vector<int> pointerInMainWindow() const override
    {
        const auto at = owner.getMouseXYRelative();
        return { at.x, at.y };
    }
    void restoreMainWindowBounds (const std::vector<int>& saved) override
    {
        auto* window = owner.getTopLevelComponent();
        juce::ComponentPeer* peer = window != nullptr ? window->getPeer() : nullptr;
        if (peer == nullptr || saved.size() != 5) return;
        auto bounds = peer->getBounds();
        bounds.setPosition (saved[0], saved[1]);
        bounds.setSize (saved[2], saved[3]);
        peer->setBounds (bounds, saved[4] != 0);
    }
    std::vector<int> mainWindowSize() const override
    {
        auto* window = owner.getTopLevelComponent();
        juce::ComponentPeer* peer = window != nullptr ? window->getPeer() : nullptr;
        auto* limits = peer != nullptr ? peer->getConstrainer() : nullptr;
        if (limits == nullptr) return {};
        return { window->getWidth(), window->getHeight(), limits->getMinimumWidth(), limits->getMinimumHeight() };
    }
    bool resizeMainWindow (int width, int height) override
    {
        auto* window = owner.getTopLevelComponent();
        juce::ComponentPeer* peer = window != nullptr ? window->getPeer() : nullptr;
        if (peer == nullptr) return false;
       #if defined (_WIN32)
        const auto position = peer->getBounds().getPosition();
       #endif
        window->setSize (width, height);
       #if defined (_WIN32)
        // Fractional UI scaling rounds the Component position to logical pixels.
        const auto bounds = peer->getBounds();
        if (bounds.getPosition() != position)
            peer->setBounds (bounds.withPosition (position), peer->isFullScreen());
       #endif
        return window->getWidth() == width && window->getHeight() == height;
    }
    bool setMainWindowMinimumWidth (int width) override
    {
        auto* window = owner.getTopLevelComponent();
        juce::ComponentPeer* peer = window != nullptr ? window->getPeer() : nullptr;
        auto* limits = peer != nullptr ? peer->getConstrainer() : nullptr;
        if (limits == nullptr) return false;
        limits->setMinimumWidth (std::max (1, width));
        return true;
    }
    int tapeExpansionState() const override
    {
        const bool displayed = owner.tapeStrip->isVisible() && ! owner.tapeStrip->getBounds().isEmpty();
        return (owner.tapeStripExpanded ? 2 : 0) + (displayed ? 1 : 0);
    }
    int timelineChaseState() const override
    { return (owner.hdrChaseBtn.getToggleState() ? 2 : 0) + (owner.tapeStrip->isChaseEnabled() ? 1 : 0); }
    bool openRegionEditor (int track, int region, bool midi) override
    {
        if (midi) { owner.openPianoRoll (track, region); return owner.pianoRollShowing(); }
        owner.openAudioEditor (track, region);
        return owner.audioEditorOpen();
    }
    int regionEditorChase() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.pianoRollShowing()) return owner.pianoRoll->chaseEnabled() ? 1 : 0;
        if (owner.audioEditorShowing() && owner.audioEditorView != nullptr)
            return owner.audioEditorView->chaseEnabled() ? 1 : 0;
        return -1;
       #else
        return -1;
       #endif
    }
    bool focusPiano() override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.pianoRollShowing() && owner.pianoRollWindow->focusForScenario();
       #else
        return false;
       #endif
    }
    std::array<int, 4> pianoOptions() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.pianoRollShowing() ? owner.pianoRoll->optionsForScenario() : std::array<int, 4> {};
       #else
        return {};
       #endif
    }
    std::array<double, 4> pianoViewport() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.pianoRollShowing() ? owner.pianoRoll->viewportForScenario() : std::array<double, 4> {};
       #else
        return {};
       #endif
    }
    bool scrollPiano (float delta, bool command, bool shift, bool smooth) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! owner.pianoRollShowing() || ! owner.pianoRoll->wheelForScenario (delta, command, shift, smooth, false)) return false;
        owner.pianoRollWindow->expectInputForScenario();
        return true;
       #else
        (void) delta; (void) command; (void) shift; (void) smooth; return false;
       #endif
    }
    bool clickPianoFit() override
    {
        return clickPianoControl ("zoom-fit");
    }
    void closeRegionEditors() override { owner.destroyPianoRoll(); owner.destroyAudioEditor(); }
    bool setStripCompact (int track, bool compact) override
    {
        if (nativeConsoleActive())
            return track >= 0 && track < Session::kNumTracks
                && owner.consoleView->forceCompactForScenario (compact);
        return false;
    }
    bool clickStripModule (int track, int module, bool label, bool right) override
    {
        if (nativeConsoleActive())
        {
            static constexpr std::array modules { ".eq", ".comp", ".aux" };
            if (track < 0 || track >= Session::kNumTracks || module < 0 || module >= static_cast<int> (modules.size()))
                return false;
            return clickConsoleControl ("track." + std::to_string (track) + modules[static_cast<std::size_t> (module)]
                                        + (label ? ".editor" : ".enabled"), 1, right);
        }
        return false;
    }
    bool stripModuleEditorOpen (int track, int module) const override
    {
        if (nativeConsoleActive() || module != 2)
            return module >= 0 && module < static_cast<int> (kStripModuleEditors.size())
                && owner.consoleView->editorOpen ({ kStripModuleEditors[static_cast<std::size_t> (module)], track });
        return false;
    }
    std::string stripModuleEditorTitle (int track, int module) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (module == 0 && owner.consoleView != nullptr)
            return owner.consoleView->moduleEditorsForScenario().channelEqTitleForScenario (track);
       #else
        (void) track; (void) module;
       #endif
        return {};
    }
    bool stripEqEditorDrawn (int track) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.consoleView != nullptr && owner.consoleView->moduleEditorsForScenario().channelEqDrawnForScenario (track);
       #else
        (void) track; return false;
       #endif
    }
    bool setStripEqGraphShown (int track, bool shown) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.consoleView != nullptr
            && owner.consoleView->moduleEditorsForScenario().showChannelEqGraphForScenario (track, shown);
       #else
        (void) track; (void) shown; return false;
       #endif
    }
    bool stripEqEditorEdit (int track, const std::string& symbol, float value) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.consoleView != nullptr
            && owner.consoleView->moduleEditorsForScenario().channelEqEditForScenario (track, symbol, value);
       #else
        (void) track; (void) symbol; (void) value; return false;
       #endif
    }
    std::optional<float> stripEqEditorShows (int track, const std::string& symbol) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.consoleView != nullptr)
            return owner.consoleView->moduleEditorsForScenario().channelEqShowsForScenario (track, symbol);
       #else
        (void) track; (void) symbol;
       #endif
        return std::nullopt;
    }
    void closeStripModuleEditors (int track) override
    {
        for (const auto kind : kStripModuleEditors)
            owner.consoleView->closeEditor ({ kind, track });
    }
    bool inputStripPanel (int track, const std::string& input) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.consoleView != nullptr
            && owner.consoleView->moduleEditorsForScenario().unitInputForScenario (track, input);
       #else
        (void) track; (void) input;
        return false;
       #endif
    }
    bool panelFrameDrawing() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return imgui::DuskPanelWindow::drawingForScenario();
       #else
        return false;
       #endif
    }
    bool clickMasterTape (bool label) override
    {
        if (nativeConsoleActive())
        {
            const auto* control = label ? "master.tape.editor" : "master.tape.enabled";
            // The covered label receives an outside press that dismisses its editor.
            return clickConsoleControl (control, 1, false, label && masterTapeEditorOpen());
        }
        return false;
    }
    bool masterTapeEditorOpen() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.consoleView != nullptr
            && owner.consoleView->moduleEditorsForScenario().isOpen ({ console::EditorKind::masterTape, 0 });
       #else
        return false;
       #endif
    }
    bool masterTapeEditorDrawn() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.consoleView != nullptr && owner.consoleView->moduleEditorsForScenario().tapeDrawnForScenario();
       #else
        return false;
       #endif
    }
    bool masterTapeEdit (const std::string& paramSymbol, float value) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.consoleView != nullptr
            && owner.consoleView->moduleEditorsForScenario().tapeEditForScenario (paramSymbol, value);
       #else
        (void) paramSymbol; (void) value; return false;
       #endif
    }
    void closeMasterTape() override
    {
        if (owner.consoleView != nullptr) owner.consoleView->closeEditor ({ console::EditorKind::masterTape, 0 });
    }
   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::CompEditorHost* compEditorHost (StripKind kind, int index) const
    {
        if (owner.consoleView == nullptr) return nullptr;
        switch (kind)
        {
            case StripKind::Channel:
                return owner.consoleView->moduleEditorsForScenario().compEditorForScenario (
                    { console::EditorKind::channelComp, index });
            case StripKind::Bus:
                return owner.consoleView->moduleEditorsForScenario().compEditorForScenario (
                    { console::EditorKind::busComp, index });
            case StripKind::Master:
                return owner.consoleView->moduleEditorsForScenario().compEditorForScenario (
                    { console::EditorKind::masterComp, 0 });
            case StripKind::Aux: break;
        }
        return nullptr;
    }
   #endif
    bool toggleConsoleEditor (console::EditorRef editor) override
    {
        return owner.consoleView != nullptr && owner.consoleView->toggleEditor (editor);
    }
    bool consoleEditorOpen (console::EditorRef editor) const override
    {
        return owner.consoleView != nullptr && owner.consoleView->editorOpen (editor);
    }
    float consoleCover() const override
    {
        return owner.consoleView != nullptr ? owner.consoleView->consoleCoverForScenario() : 0.0f;
    }
    bool failConsoleOpens (int count) override
    {
        return owner.consoleView != nullptr && owner.consoleView->failConsoleOpensForScenario (count);
    }
    int consoleOpenAttempts() const override
    {
        return owner.consoleView != nullptr ? owner.consoleView->consoleOpenAttemptsForScenario() : 0;
    }
    std::vector<int> consoleControlPoint (const std::string& control) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto* window = imgui::DuskPanelWindow::openForScenario ("console");
        auto* top = owner.getTopLevelComponent();
        if (window == nullptr || top == nullptr || owner.consoleView == nullptr) return {};
        const auto at = window->controlAtForScenario (control);
        if (! at) return {};
        const auto origin = top->getLocalArea (owner.consoleView.get(), owner.consoleView->getLocalBounds()).getTopLeft();
        return { origin.x + (int) std::lround (at->x), origin.y + (int) std::lround (at->y) };
       #else
        (void) control;
        return {};
       #endif
    }
    std::string consoleControlValue (const std::string& control) const override
    {
        const auto node = consoleNodeById (control);
        return node ? node->valueText : std::string();
    }
    std::vector<int> consolePanelControlPoint (const std::string& control) const override
    {
        return owner.consoleView != nullptr ? owner.consoleView->panelControlPointForScenario (control) : std::vector<int> {};
    }
    bool consoleAccessibleAction (const std::string& id, const std::string& action) override
    {
        return owner.consoleView != nullptr && owner.consoleView->accessibleActionForScenario (id, action);
    }
    bool consoleCapturesKeyboard() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto* window = imgui::DuskPanelWindow::openForScenario ("console");
        return window != nullptr && window->capturesKeyboardForScenario();
       #else
        return false;
       #endif
    }
    bool hoverConsoleControl (const std::string& control) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* window = consolePointerWindow (control);
        return window != nullptr && window->hoverControlForScenario (control);
       #else
        (void) control;
        return false;
       #endif
    }
    std::string consoleTooltip() const override
    {
        return owner.consoleView != nullptr ? owner.consoleView->shellTooltipForScenario() : std::string();
    }
    static std::optional<console::EditorRef> compEditorRef (StripKind kind, int index)
    {
        if (kind == StripKind::Channel && index >= 0 && index < Session::kNumTracks)
            return console::EditorRef { console::EditorKind::channelComp, index };
        if (kind == StripKind::Bus && index >= 0 && index < Session::kNumBuses)
            return console::EditorRef { console::EditorKind::busComp, index };
        if (kind == StripKind::Master)
            return console::EditorRef { console::EditorKind::masterComp, 0 };
        return std::nullopt;
    }
    bool openCompEditor (StripKind kind, int index) override
    {
        if (owner.consoleView == nullptr) return false;
        const auto editor = compEditorRef (kind, index);
        return editor && owner.consoleView->openEditor (*editor);
    }
    bool compEditorOpen (StripKind kind, int index) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* editor = compEditorHost (kind, index);
        return editor != nullptr && editor->isOpen();
       #else
        (void) kind; (void) index;
        return false;
       #endif
    }
    bool compEditorDrawn (StripKind kind, int index) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* editor = compEditorHost (kind, index);
        return editor != nullptr && editor->isOpen() && editor->hasRenderedFrame();
       #else
        (void) kind; (void) index;
        return false;
       #endif
    }
    bool compEditorTyping (StripKind kind, int index) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* editor = compEditorHost (kind, index);
        return editor != nullptr && editor->typingForScenario();
       #else
        (void) kind; (void) index;
        return false;
       #endif
    }
    bool compEditorEdit (StripKind kind, int index, const std::string& paramSymbol, float value) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* editor = compEditorHost (kind, index);
        return editor != nullptr && editor->isOpen() && editor->editForScenario (paramSymbol, value);
       #else
        (void) kind; (void) index; (void) paramSymbol; (void) value;
        return false;
       #endif
    }
    std::optional<float> compEditorShows (StripKind kind, int index, const std::string& paramSymbol) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* editor = compEditorHost (kind, index);
        return editor != nullptr && editor->isOpen() ? editor->shownValueForScenario (paramSymbol) : std::nullopt;
       #else
        (void) kind; (void) index; (void) paramSymbol;
        return std::nullopt;
       #endif
    }
    std::string compEditorButton (StripKind kind, int index) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* editor = compEditorHost (kind, index);
        const auto button = editor != nullptr ? editor->buttonForScenario() : std::nullopt;
        return button ? button->first : std::string();
       #else
        (void) kind; (void) index;
        return {};
       #endif
    }
    bool compEditorButtonLit (StripKind kind, int index) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* editor = compEditorHost (kind, index);
        const auto button = editor != nullptr ? editor->buttonForScenario() : std::nullopt;
        return button && button->second;
       #else
        (void) kind; (void) index;
        return false;
       #endif
    }
    std::vector<int> compEditorBounds (StripKind kind, int index) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* editor = compEditorHost (kind, index);
        const auto g = editor != nullptr ? editor->geometryForScenario() : std::nullopt;
        if (! g || g->scaleFactor <= 0.0) return {};
        const auto px = [&g] (double units) { return (int) std::lround (units / g->scaleFactor); };
        return { px (g->x), px (g->y), px (g->width), px (g->height) };
       #else
        (void) kind; (void) index;
        return {};
       #endif
    }
    const MultiCompStage* compEditorStage (StripKind kind, int index) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* editor = compEditorHost (kind, index);
        return editor != nullptr ? editor->shownStage() : nullptr;
       #else
        (void) kind; (void) index;
        return nullptr;
       #endif
    }
    void closeCompEditor (StripKind kind, int index) override
    {
        if (owner.consoleView == nullptr) return;
        if (const auto editor = compEditorRef (kind, index)) owner.consoleView->closeEditor (*editor);
    }
    bool anyCompEditorOpen() const
    {
        for (int t = 0; t < Session::kNumTracks; ++t)
            if (compEditorOpen (StripKind::Channel, t)) return true;
        for (int b = 0; b < Session::kNumBuses; ++b)
            if (compEditorOpen (StripKind::Bus, b)) return true;
        return compEditorOpen (StripKind::Master, 0);
    }
    std::string stripCompLabel (int track) const override
    {
        if (nativeConsoleActive())
        {
            if (owner.consoleView == nullptr || track < 0 || track >= Session::kNumTracks
                || ! consoleDrew ("track." + std::to_string (track) + ".comp"))
                return {};
            return console::compFaceTitle (owner.consoleView->consoleModelForScenario().channel (track).compFace);
        }
        return {};
    }
    CompDrawing stripCompDrawing (int track) const override
    {
        CompDrawing result;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto* window = openPanel ("console");
        const auto* data = window ? window->drawDataForScenario() : nullptr;
        if (! data) return result;
        const auto prefix = "track." + std::to_string (track) + ".";
        const auto face = window->controlRectForScenario (prefix + "comp");
        const auto gr = window->controlRectForScenario (prefix + "gr");
        const auto editor = window->controlRectForScenario (prefix + "comp.editor");
        const auto mode = window->controlRectForScenario (prefix + "comp.mode");
        if (! face || ! gr || ! editor || ! mode) return result;
        const auto key = window->controlRectForScenario (prefix + "comp.key");
        result.headerFits = editor->z <= mode->x + 1 && mode->z <= (key ? key->x : face->z) + 1
                         && mode->w <= gr->y + 1;
        if (const auto row = window->controlRectForScenario (prefix + "comp.mode.DIGITAL"))
            result.choiceFits = row->z - row->x >= mode->z - mode->x - 1;

        const auto& palette = imgui::consolePalette();
        float left = face->z, right = face->x, top = face->w, bottom = face->y;
        for (int i = 0; i < data->CmdListsCount; ++i)
            for (const auto& vertex : data->CmdLists[i]->VtxBuffer)
            {
                const auto p = vertex.pos;
                if (p.x < face->x - 1 || p.x > face->z + 1 || p.y < face->y - 1 || p.y > face->w + 1) continue;
                if (vertex.col == palette.moduleRim)
                {
                    left = std::min (left, p.x);
                    right = std::max (right, p.x);
                    top = std::min (top, p.y);
                    bottom = std::max (bottom, p.y);
                }
                if (p.x < gr->x || p.x > gr->z || p.y < gr->y || p.y > gr->w) continue;
                const float reach = gr->z - p.x;
                if (vertex.col == palette.widgets.meterLow) result.green = std::max (result.green, reach);
                if (vertex.col == palette.widgets.meterMid) result.yellow = std::max (result.yellow, reach);
                if (vertex.col == palette.widgets.meterHigh) result.red = std::max (result.red, reach);
            }
        result.framed = right - left >= face->z - face->x - 3 && bottom - top >= face->w - face->y - 3;
       #else
        (void) track;
       #endif
        return result;
    }
    static std::string drawnCompControl (StripKind kind, int index, const std::string& control)
    {
        std::string prefix;
        if (kind == StripKind::Channel && index >= 0 && index < Session::kNumTracks)
            prefix = "track." + std::to_string (index);
        else if (kind == StripKind::Bus && index >= 0 && index < Session::kNumBuses)
            prefix = "bus." + std::to_string (index);
        else if (kind == StripKind::Master && index == 0)
            prefix = "master";
        else
            return {};

        static constexpr std::pair<std::string_view, std::string_view> controls[] {
            { "opto_peak_reduction", ".comp.peakReduction" }, { "opto_gain", ".comp.optoGain" },
            { "opto_limit", ".comp.limit" }, { "fet_input", ".comp.fetInput" }, { "bus_threshold", ".comp.threshold" },
            { "fet_attack", ".comp.fetAttack" }, { "vca_output", ".comp.vcaOutput" }, { "bus_attack", ".comp.attack" },
            { "digital_ratio", ".comp.digitalRatio" },
            { "bus_release", ".comp.release" }, { "bus_makeup", ".comp.makeup" }, { "bus_ratio", ".comp.ratio" },
        };
        for (const auto& [symbol, id] : controls)
            if (symbol == control) return prefix.append (id);
        return {};
    }

    bool dragStripComp (StripKind kind, int index, const std::string& control, int pixels) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (nativeConsoleActive())
        {
            const auto id = drawnCompControl (kind, index, control);
            auto* window = consolePointerWindow (id);
            return window != nullptr && window->dragControlForScenario (id, pixels);
        }
       #endif
        return false;
    }
    bool clickStripComp (StripKind kind, int index, const std::string& control, int clicks) override
    {
        if (nativeConsoleActive())
            return clickConsoleControl (drawnCompControl (kind, index, control), clicks, false);
        return false;
    }
    bool clickCompEditorDim() override
    {
        if (! anyCompEditorOpen()) return false;
        const auto corner = owner.getTopLevelComponent()->getLocalBounds().getTopLeft().translated (4, 4).toFloat();
        return clickAt (corner.x, corner.y, 1);
    }
    bool windowDimmed() const override
    {
        const auto dimmed = [] (const juce::Component& parent)
        {
            for (const auto* child : parent.getChildren())
                if (dynamic_cast<const DimOverlay*> (child) != nullptr && child->isVisible())
                    return true;
            return false;
        };
        const auto* top = owner.getTopLevelComponent();
        return (top != nullptr && dimmed (*top)) || dimmed (owner);
    }
    bool clickInsert (int track, bool right) override
    {
        if (nativeConsoleActive())
            return track >= 0 && track < Session::kNumTracks
                && clickConsoleControl ("track." + std::to_string (track) + ".insert", 1, right);
        return false;
    }
    std::vector<std::string> pickerRows (bool headers) const override
    {
        std::vector<std::string> rows;
        if (const auto* picker = pluginpicker::shownPickerForScenario())
            for (const auto& placed : picker->whole())
                if (const auto& entry = picker->shown()[placed.index]; entry.header == headers)
                    rows.push_back (entry.text);
        return rows;
    }
    bool clickPickerRow (const std::string& text) override
    {
        return pluginpicker::shownPickerForScenario() != nullptr && panelClick ("plugin-picker", "row:" + text);
    }
    bool openScrollingPicker (int rows) override
    {
        std::vector<PluginDescriptor> descriptions;
        for (int i = 0; i < rows; ++i)
        {
            PluginDescriptor row;
            row.name = "Wheel Row " + std::to_string (i + 1);
            row.manufacturer = "Scenario Maker";
            row.category = "Fx|EQ";
            row.formatName = "CLAP";
            row.backend = PluginBackend::Native;
            descriptions.push_back (std::move (row));
        }
        return pluginpicker::openStandInPicker (std::move (descriptions));
    }
    std::array<int, 2> pickerScroll() const override
    {
        const auto* picker = pluginpicker::shownPickerForScenario();
        return picker != nullptr ? std::array<int, 2> { picker->scroll(), picker->maxScroll() } : std::array<int, 2> {};
    }
    bool wheelPicker (float units) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        // The window scrolls at its centre, which is over the list.
        auto* window = imgui::DuskPanelWindow::openForScenario ("plugin-picker");
        return pluginpicker::shownPickerForScenario() != nullptr && window != nullptr
            && window->scrollForScenario (units);
       #else
        (void) units; return false;
       #endif
    }
    std::vector<int> pickerPoint (const std::string& control) const override
    {
        return pluginpicker::pickerPointForScenario (control);
    }
    std::string pickerGrouping() const override
    {
        const auto* picker = pluginpicker::shownPickerForScenario();
        return picker != nullptr ? picker->groupingText() : std::string {};
    }
    std::vector<int> insertPoint (int track) const override
    {
        if (nativeConsoleActive())
        {
            if (track < 0 || track >= Session::kNumTracks) return {};
            const auto control = "track." + std::to_string (track) + ".insert";
            return consoleDrew (control) ? consoleControlPoint (control) : std::vector<int> {};
        }
        return {};
    }
    bool focusFileName() override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty() || stack.back()->getBody() == nullptr) return false;
        for (auto* container : stack.back()->getBody()->getChildren())
            for (auto* child : container->getChildren())
                if (auto* editor = dynamic_cast<juce::TextEditor*> (child);
                    editor != nullptr && editor->isShowing() && ! editor->isReadOnly())
                {
                    const auto point = owner.getTopLevelComponent()->getLocalPoint (
                        editor, editor->getLocalBounds().getCentre()).toFloat();
                    return clickAt (point.x, point.y, 1);
                }
        return false;
    }
    std::filesystem::path fileBrowserFolder() const override { return filebrowser::shownFolderForScenario(); }
    bool fileBrowserScanning() const override { return filebrowser::shownFolderScanningForScenario(); }
    int retiredFileBrowserScans() const override { return filebrowser::retiredScansForScenario(); }
    int fileBrowserPanels() const override { return filebrowser::livePanelsForScenario(); }
    void holdFileBrowserFolderChecks (bool held) override { filebrowser::holdFolderChecksForScenario (held); }
    bool midiBindingsOpen() const override { return owner.midiBindingsModal.isOpen(); }

    bool openMidiIo (int index) override
    {
        return owner.consoleView != nullptr
            && owner.consoleView->openInputSettingsForScenario (index, (int) Track::Mode::Midi);
    }
    static ioconfig::Field midiField (int kind)
    {
        return kind == 0 ? ioconfig::Field::midiInput : kind == 1 ? ioconfig::Field::midiChannel
                                                                  : ioconfig::Field::midiOutput;
    }
    bool clickMidiSelector (int index, int kind) override
    {
        return owner.consoleView != nullptr
            && owner.consoleView->editorOpen ({ console::EditorKind::channelInput, index })
            && owner.consoleView->ioPanelForScenario().clickFieldForScenario (midiField (kind));
    }
    std::string midiSelectorText (int index, int kind) const override
    {
        return owner.consoleView != nullptr ? owner.consoleView->ioPanelForScenario().fieldText (index, midiField (kind))
                                            : std::string {};
    }
    std::vector<int> ioControlPoint (int index, const std::string& control) const override
    {
        if (nativeConsoleActive() && control == "button")
        {
            if (index < 0 || index >= Session::kNumTracks) return {};
            const auto id = "track." + std::to_string (index) + ".io";
            return consoleDrew (id) ? consoleControlPoint (id) : std::vector<int> {};
        }
        if (owner.consoleView == nullptr || ! owner.consoleView->editorOpen ({ console::EditorKind::channelInput, index }))
            return {};
        return owner.consoleView->ioPanelForScenario().pointForScenario (control);
    }
    std::vector<int> hardwareInsertPoint (int index, const std::string& control) const override
    {
        if (owner.consoleView == nullptr
            || ! owner.consoleView->editorOpen ({ console::EditorKind::channelHardwareInsert, index }))
            return {};
        return owner.consoleView->hardwareInsertForScenario().pointForScenario (control);
    }
    std::vector<int> freezePoint (int index, const std::string& control) const override
    {
        if (owner.consoleView == nullptr || ! owner.consoleView->editorOpen ({ console::EditorKind::channelFreeze, index }))
            return {};
        return owner.consoleView->freezeForScenario().pointForScenario (control);
    }
    void pressStripPrint (int index) override
    {
        if (owner.consoleView != nullptr && index >= 0 && index < Session::kNumTracks)
            owner.consoleView->pressPrintForScenario (index);
    }

    bool meterClip (int index) override
    {
        if (nativeConsoleActive())
            return index >= 0 && index < Session::kNumTracks && owner.consoleView != nullptr
                && consoleDrew ("track." + std::to_string (index) + ".meter")
                && owner.consoleView->consoleModelForScenario().channel (index).clipLit;
        return false;
    }

    std::uint64_t meterRepaintRequests() const override
    {
        if (nativeConsoleActive())
            owner.consoleView->observeMeterFramesForScenario();
        return gatedRepaintRequests.load (std::memory_order_relaxed);
    }
    int meterTimersRunning() const override
    {
        // The controller samples even when the native console is hidden. Its
        // meter display updates through one shared frame loop while shown.
        const int nativeDisplays = nativeConsoleActive() && consoleShown() ? 1 : 0;
        return runningMeterTimers.load (std::memory_order_relaxed) + nativeDisplays;
    }
    bool viewRefreshRunning (const std::string& view) const override
    {
        if (view == "tape")
            return owner.tapeStrip != nullptr && owner.tapeStrip->refreshRunningForScenario();
        if (view == "mini-timeline")
            return owner.miniTimeline != nullptr && owner.miniTimeline->refreshRunningForScenario();
        if (owner.masteringView == nullptr)
            return false;
        return owner.masteringView->refreshRunningForScenario();
    }
    std::optional<bool> stripMeterTimerRunning (int track) const override
    {
        if (nativeConsoleActive())
        {
            if (track < 0 || track >= Session::kNumTracks) return std::nullopt;
            return consolePageShows (track);
        }
        return std::nullopt;
    }

    MeterRest meterRestPixels (StripKind kind, int index, const std::filesystem::path& ppm) override
    {
        MeterRest rest;
       #if defined (__linux__)
        if (nativeWaylandWindow()) return rest;
        auto* top = owner.getTopLevelComponent();
        juce::ComponentPeer* peer = top != nullptr ? top->getPeer() : nullptr;
        rest.status = MeterRest::Status::notShown;
        if (peer == nullptr || top->getWidth() <= 0) return rest;

        auto window = reinterpret_cast<std::uintptr_t> (peer->getNativeHandle());
        const bool childMeter = kind == StripKind::Channel && nativeConsoleActive();
        std::array<double, 4> meter {};
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (childMeter)
        {
            const auto* panel = imgui::DuskPanelWindow::openForScenario ("console");
            if (panel == nullptr || ! panel->isShown()) return rest;
            const auto rect = panel->controlRectForScenario ("track." + std::to_string (index) + ".meter");
            if (! rect) return rest;
            meter = { rect->x, rect->y, rect->z - rect->x, rect->w - rect->y };
            window = panel->nativeWindowHandleForScenario();
        }
        else
       #endif
        if (kind == StripKind::Channel)
        {
            return rest;
        }
        else if (kind == StripKind::Aux)
        {
            auto* lane = owner.auxView != nullptr ? owner.auxView->getLaneComponent (index) : nullptr;
            if (lane == nullptr || ! lane->isShowing()) return rest;
            const auto bounds = lane->stripMeterBoundsForScenario();
            std::copy (bounds.begin(), bounds.end(), meter.begin());
        }
        else
        {
            return rest;
        }
        rest.height = static_cast<int> (std::lround (meter[3]));
        if (window == 0 || meter[2] <= 4 || meter[3] <= 4) return rest;

        const auto face = readFace (window, ppm);
        if (face.status != FacePixels::Status::read)
        {
            rest.status = MeterRest::Status::captureFailed;
            return rest;
        }
        if (childMeter && (meter[0] < 0 || meter[1] < 0
            || meter[0] + meter[2] > face.width || meter[1] + meter[3] > face.height))
            return rest;

        const double scale = childMeter ? 1.0 : static_cast<double> (face.width) / top->getWidth();
        const auto device = [scale] (double v) { return (int) std::lround (v * scale); };
        rest.height = device (meter[3]);
        // A channel decay ends at the bar's foot, below the clip bar and the
        // scale. The aux meter's 0 and -20 dB ticks are drawn across it, so
        // only the part below the -20 dB tick is read there.
        const double top0 = kind == StripKind::Channel ? meter[1] + meter[3] * 0.6
                                                       : meter[1] + meter[3] * (1.0 - 40.0 / 66.0) + 3.0;
        const int x0 = std::max (0, device (meter[0] + 2.0));
        const int x1 = std::min (face.width, device (meter[0] + meter[2] - 2.0));
        const int y0 = std::max (0, device (top0));
        const int y1 = std::min (face.height, device (meter[1] + meter[3] - 1.0));
        if (x0 >= x1 || y0 >= y1) return rest;
        int lit = 0;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
            {
                const auto* p = &face.rgb[((std::size_t) y * (std::size_t) face.width + (std::size_t) x) * 3];
                const int high = std::max ({ p[0], p[1], p[2] });
                const int low  = std::min ({ p[0], p[1], p[2] });
                // Fills and their glow are saturated; the channel peak line is
                // near white. Backgrounds, outlines and segment gaps are dark
                // greys, and the aux meter's L / R glyphs a mid grey.
                const bool saturated = high - low > 24;
                const bool bright = kind == StripKind::Channel && high > 90;
                if (saturated || bright) ++lit;
            }
        rest.status = MeterRest::Status::read;
        rest.lit = lit;
        return rest;
       #else
        (void) kind; (void) index; (void) ppm;
        return rest;
       #endif
    }

    bool groupChipView (int index, std::string& text, int& master, bool& filled) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (nativeConsoleActive())
        {
            const auto* surface = observeConsoleDraws();
            const auto* drawn = surface != nullptr ? surface->channelDrawnStateForScenario (index) : nullptr;
            if (drawn == nullptr) return false;
            text = drawn->groupLabel;
            master = drawn->groupMaster;
            filled = drawn->groupFilled;
            return true;
        }
       #endif
        return false;
    }

    bool canEmbedPluginEditors() const override
    {
        juce::ComponentPeer* peer = owner.getPeer();
        return peer != nullptr && peer->getNativeHandle() != nullptr
            && platform::hasUsableDisplay();
    }

    bool nativeWaylandWindow() const override
    {
        juce::ComponentPeer* peer = owner.getPeer();
        return peer != nullptr && platform::describeEmbeddedParent (
            reinterpret_cast<std::uintptr_t> (peer->getNativeHandle())).backend
                == platform::NativeEmbeddedParent::Backend::wayland;
    }

    bool modalHasSeparateX11Peer() const override
    {
       #if defined (__linux__)
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty() || ! nativeWaylandWindow()) return false;
        auto* body = stack.back()->getBody();
        juce::ComponentPeer* peer = body != nullptr ? body->getPeer() : nullptr;
        return peer != nullptr && peer != owner.getPeer() && stack.back()->hasSeparatePeer()
            && platform::describeEmbeddedParent (
                reinterpret_cast<std::uintptr_t> (peer->getNativeHandle())).backend
                    == platform::NativeEmbeddedParent::Backend::platform;
       #else
        return false;
       #endif
    }

    std::uint64_t windowFramesPainted() const override
    {
        const juce::ComponentPeer* peer = owner.getPeer();
        return peer != nullptr ? (std::uint64_t) peer->getNumFramesPainted() : 0;
    }
    bool hoverForTooltip (bool withTip) override
    {
        auto& tips = owner.tooltipWindow;
        static constexpr int kStep = 8;
        for (int y = kStep / 2; y < owner.getHeight(); y += kStep)
            for (int x = kStep / 2; x < owner.getWidth(); x += kStep)
            {
                auto* under = owner.getComponentAt (x, y);
                if (under == nullptr || under == &tips || under->getPeer() != owner.getPeer()) continue;
                if (tips.getTipFor (*under).isNotEmpty() != withTip) continue;
                auto point = owner.getLocalBounds().getCentre();
                point.setXY (x, y);
                if (withTip)
                {
                    point = owner.getLocalPoint (under, under->getLocalBounds().getCentre());
                    if (owner.getComponentAt (point) != under) continue;
                }
                const auto onWindow = owner.getTopLevelComponent()->getLocalPoint (&owner, point).toFloat();
                return pointerAt (onWindow.x, onWindow.y, false);
            }
        return false;
    }
    bool tooltipShowing() const override
    {
        return owner.tooltipWindow.isVisible();
    }
    bool modalStackEmpty() const override
    {
        if (owner.masteringView && owner.masteringView->exporting()) return false;
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.pianoRollShowing() && owner.pianoRoll->popupForScenario()) return false;
       #endif
        if (owner.consoleView != nullptr && owner.consoleView->dialogForScenario().has_value()) return false;
        return EmbeddedModal::activeModalStack().empty();
    }
    int modalCount() const override
    {
        int count = static_cast<int> (EmbeddedModal::activeModalStack().size());
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.pianoRollShowing() && owner.pianoRoll->popupForScenario()) ++count;
       #endif
        if (owner.consoleView != nullptr && owner.consoleView->dialogForScenario().has_value()) ++count;
        return count;
    }

    bool clickMasteringTarget() override
    {
        return owner.masteringView != nullptr && owner.masteringPageShowing()
            && owner.masteringView->clickPageControlForScenario ("target");
    }
    bool masteringPhasePointer (const std::string& control, float position, bool pressed, int modifiers) override
    {
        return owner.masteringView != nullptr
            && owner.masteringView->phasePointerForScenario (control, position, pressed, modifiers);
    }
    void resetMasteringPhasePanel() override
    {
        if (owner.masteringView != nullptr) owner.masteringView->resetPhasePanelForScenario();
    }
    bool masteringPhaseCapturesKeyboard() const override
    {
        return owner.masteringView != nullptr && owner.masteringView->phaseCapturesKeyboardForScenario();
    }
    bool masteringPhaseHasKeyboard() const override
    {
        return owner.masteringView != nullptr && owner.masteringView->phaseHasKeyboardForScenario();
    }
    bool typeInMasteringPhase (const std::string& text) override
    {
        return owner.masteringView != nullptr && owner.masteringView->phaseTypeForScenario (text);
    }
    const PhaseAnalyzer::Report* masteringPhaseReport() const override
    {
        return owner.masteringView != nullptr ? &owner.masteringView->phaseReportForScenario() : nullptr;
    }
    bool clickMasteringModulePicker() override
    {
        return owner.masteringView != nullptr && owner.masteringView->compactModuleShownForScenario()
            && owner.masteringView->clickPageControlForScenario ("compact-picker");
    }
    bool masteringModulePickerShown() const override
    {
        return owner.masteringView != nullptr && owner.masteringView->compactModuleShownForScenario();
    }
    int masteringModuleIndex() const override
    {
        return owner.masteringView != nullptr ? owner.masteringView->compactModuleIndexForScenario() : -1;
    }
    void restoreMasteringModule (int index) override
    {
        if (owner.masteringView != nullptr) owner.masteringView->restoreCompactModuleForScenario (index);
    }
    int masteringPanelsOpen() const override
    {
        return owner.masteringView != nullptr ? owner.masteringView->nativePanelsOpenForScenario() : 0;
    }
    int masteringPanelsExpected() const override
    {
        return MasteringView::nativePanelsExpectedForScenario();
    }
    bool closeMasteringPanelLists() override
    {
        return owner.masteringView != nullptr && owner.masteringView->closePanelListsForScenario();
    }
    int masteringSideBySideWidth() const override
    {
        if (owner.masteringView == nullptr) return 0;
        return mastering::sideBySideWindowWidth (owner.getTopLevelComponent()->getWidth()
                                                 - owner.masteringPageArea()[2]);
    }
    bool masteringPanelPointer (const std::string& panel, const std::string& control, float position, bool pressed,
                                int modifiers) override
    {
        return owner.masteringView != nullptr
            && owner.masteringView->panelPointerForScenario (panel, control, position, pressed, modifiers);
    }
    bool masteringPanelCapturesKeyboard (const std::string& panel) const override
    {
        return owner.masteringView != nullptr && owner.masteringView->panelCapturesKeyboardForScenario (panel);
    }
    std::vector<int> masteringPagePoint (const std::string& control) const override
    {
        auto* view = owner.masteringView.get();
        if (view == nullptr || ! owner.masteringPageShowing()) return {};
        const auto point = view->pageControlForScenario (control);
        if (! point) return {};
        const auto page = owner.masteringPageArea();
        return { page[0] + (int) std::lround ((*point)[0]), page[1] + (int) std::lround ((*point)[1]) };
    }
    std::vector<int> masteringPanelArea (const std::string& panel) const override
    {
        if (owner.masteringView == nullptr) return {};
        auto area = owner.masteringView->panelAreaForScenario (panel);
        if (area.size() < 4) return area;
        const auto page = owner.masteringPageArea();
        area[0] += page[0];
        area[1] += page[1];
        return area;
    }
    int masteringCompPreset() const override
    {
        return owner.masteringView != nullptr ? owner.masteringView->compPresetForScenario() : -1;
    }
    void restoreMasteringCompPreset (int choice) override
    {
        if (owner.masteringView != nullptr) owner.masteringView->restoreCompPresetForScenario (choice);
    }
    bool doubleClickMasteringComp (const std::string& control) override
    {
        return owner.masteringView != nullptr && owner.masteringView->compDoubleClickForScenario (control);
    }
    std::optional<std::array<float, 2>> masteringControl (const std::string& panel, const std::string& control,
                                                          float position) const override
    {
        return owner.masteringView != nullptr ? owner.masteringView->controlForScenario (panel, control, position)
                                              : std::nullopt;
    }
    bool typeInMasteringComp (const std::string& text) override
    {
        return owner.masteringView != nullptr && owner.masteringView->compTypeForScenario (text);
    }
    bool masteringCompCapturesKeyboard() const override
    {
        return owner.masteringView != nullptr && owner.masteringView->compCapturesKeyboardForScenario();
    }
    // The window of an open compressor editor, or 0.
    std::uintptr_t compEditorWindow (StripKind kind, int index) const
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* editor = compEditorHost (kind, index);
        return editor != nullptr && editor->isOpen() ? editor->nativeWindow() : 0;
       #else
        (void) kind; (void) index;
        return 0;
       #endif
    }
    FacePixels readFace (std::uintptr_t window, const std::filesystem::path& ppm) const
    {
        FacePixels face;
       #if defined (__linux__)
        if (nativeWaylandWindow()) return face;
        face.status = FacePixels::Status::notShown;
        if (window == 0) return face;
        face.status = FacePixels::Status::captureFailed;
        const auto file = ppm.u8string();
        if (! platform::captureNativeWindowToPpm (window, file)) return face;
        std::FILE* in = std::fopen (file.c_str(), "rb");
        if (in == nullptr) return face;
        int width = 0, height = 0, maxValue = 0;
        const bool header = std::fscanf (in, "P6 %d %d %d", &width, &height, &maxValue) == 3
                         && std::fgetc (in) != EOF && width > 0 && height > 0 && maxValue == 255;
        face.rgb.resize (header ? (std::size_t) width * (std::size_t) height * 3 : 0);
        const bool read = header && std::fread (face.rgb.data(), 1, face.rgb.size(), in) == face.rgb.size();
        std::fclose (in);
        if (! read) return face;
        face.width = width;
        face.height = height;
        face.status = FacePixels::Status::read;
       #else
        (void) window;
        (void) ppm;
       #endif
        return face;
    }
    FacePixels compEditorPixels (StripKind kind, int index, const std::filesystem::path& ppm) override
    {
        return readFace (compEditorWindow (kind, index), ppm);
    }
    bool facePointer (std::uintptr_t window, float x, float y, int button)
    {
       #if defined (__linux__)
        if (window == 0 || nativeWaylandWindow()) return false;
        const bool held = button <= 0 && faceButtonHeld;
        const bool sent = platform::sendPointerThroughDisplayServer (window, (int) std::lround (x),
                                                                     (int) std::lround (y), button, held);
        if (button != 0) faceButtonHeld = button > 0;
        return sent;
       #else
        (void) window; (void) x; (void) y; (void) button;
        return false;
       #endif
    }
    bool compEditorPointer (StripKind kind, int index, float x, float y, int button) override
    {
        return facePointer (compEditorWindow (kind, index), x, y, button);
    }
    std::string masteringTargetText() const override
    {
        return owner.masteringView != nullptr ? owner.masteringView->targetTextForScenario() : std::string();
    }
    std::string masteringSourceText() const override
    {
        return owner.masteringView != nullptr ? owner.masteringView->sourceTextForScenario() : std::string();
    }
    std::filesystem::path masteringWaveformFile() const override
    {
        return owner.masteringView != nullptr ? owner.masteringView->waveformFileForScenario()
                                              : std::filesystem::path();
    }
    std::uint32_t masteringLoudnessColour (bool peak) const override
    {
        return owner.masteringView != nullptr ? owner.masteringView->loudnessColourForScenario (peak) : 0;
    }
    std::string masteringLoudnessText (bool peak) const override
    {
        return owner.masteringView != nullptr ? owner.masteringView->loudnessTextForScenario (peak) : std::string();
    }
    void restoreMasteringTarget (int index) override
    {
        if (owner.masteringView != nullptr) owner.masteringView->restoreTargetForScenario (index);
    }

    std::string modalText() const override
    {
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty()) return {};
        const auto* body = stack.back()->getBody();
        return body == nullptr ? std::string {}
                               : body->getTitle().toStdString() + "\n" + body->getDescription().toStdString();
    }


    void closeTopModal() override
    {
        auto& stack = EmbeddedModal::activeModalStack();
        if (! stack.empty())
        {
            stack.back()->close();
            showWaitingAlertForScenario();
        }
        else if (const auto dialog = owner.consoleView != nullptr ? owner.consoleView->dialogForScenario() : std::nullopt)
            owner.consoleView->closeEditor (*dialog);
        else
            dropMasterExport();
    }

    void dropMasterExport()
    {
        if (owner.masteringView == nullptr || ! owner.masteringView->exporting()) return;
        const bool cutShort = renderRunning();
        owner.masteringView->dropExportForScenario();
        if (! cutShort) return;
        owner.engine.setRenderOversamplingOverride (0);
        owner.engine.reattachAudioCallback();
    }

    void raiseAlert (const std::string& title, const std::string& message) override { alerts::info (title, message); }

    void autosaveTick() override { owner.writeAutosave(); }
    bool autosaveRunning() const override { return owner.isTimerRunning(); }
    bool engineDetached() const override { return owner.engineDetached; }
    void abandonPendingFlows() override
    {
        ++owner.quitSaveSerial;
        owner.startupPickInFlight = 0;
        if (owner.engineDetached)
        {
            owner.engine.reattachAudioCallback();
            owner.engineDetached = false;
        }
        if (! owner.isTimerRunning())
            owner.startTimer (appconfig::getAutosaveIntervalSeconds() * 1000);
    }
    bool sessionOnDisk() const override { return owner.sessionOnDisk; }
    bool closeNotepadAfterTyping (const std::string& text) override
    {
        owner.notepadText = text.c_str();
        owner.notepadDirty = true;
        return owner.saveNotepadNow();
    }
    void startUnsavedSessionIn (const std::filesystem::path& parent) override
    {
        owner.startUnsavedSessionIn (parent);
        owner.sessionOnDisk = false;
    }
    bool requestQuit() override
    {
        if (! owner.quitWouldLoseChanges()) return false;
        owner.requestQuit();
        return true;
    }
    bool sessionDirty() override { return owner.currentSessionDirty(); }
    bool doubleClickTempo() override
    {
        auto* bar = owner.transportBar.get();
        if (bar == nullptr || ! bar->isShowing()) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (bar, bar->bpmPointForScenario()).toFloat();
        return clickAt (point.x, point.y, 2);
    }

    bool rightClickPunch() override
    {
        auto* bar = owner.transportBar.get();
        if (bar == nullptr || ! bar->isShowing()) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (bar, bar->punchPointForScenario()).toFloat();
        return clickAt (point.x, point.y, 1, true);
    }

    bool focusModalTextInput() override
    {
        if (focusAlertTextInputForScenario()) return true;
        const auto& stack = EmbeddedModal::activeModalStack();
        if (stack.empty() || stack.back()->getBody() == nullptr) return false;
        for (auto* child : stack.back()->getBody()->getChildren())
            if (auto* handler = child->getAccessibilityHandler(); handler != nullptr && child->isShowing()
                && handler->getRole() == juce::AccessibilityRole::editableText)
            {
                const auto point = owner.getTopLevelComponent()->getLocalPoint (child, child->getLocalBounds().getCentre()).toFloat();
                return clickAt (point.x, point.y, 1);
            }
        return false;
    }
    void openAbout() override { owner.menuItemSelected (2002, 2); }
    bool shortcutsOpen() const override { return owner.shortcutsModal.isOpen(); }
    std::vector<int> shortcutsLayout() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto* panel = dynamic_cast<const NativeDialogBody*> (owner.shortcutsModal.getBody());
        if (panel == nullptr) return {};
        const int width = panel->getWidth(), height = panel->getHeight();
        const auto placed = ShortcutsPanel().layout (width, height);
        std::vector<int> out { width, height, placed.rowH,
                               ShortcutsPanel::kRowH, ShortcutsPanel::kMinRowH };
        for (const auto& row : placed.rows)
            out.insert (out.end(), { row.x, row.y, row.w, row.h });
        return out;
       #else
        return {};
       #endif
    }
    void startMixdown() override { owner.menuItemSelected (1010, 0); }

    bool fullScreen() const override
    { return owner.getPeer() != nullptr && owner.getPeer()->isFullScreen(); }

    // With the native console up, the JUCE strips stay behind it, hidden: a title
    // found there is not on screen, so the walk leaves them out.
    juce::Component* findTitledControl (juce::Component& root, const std::string& title)
    {
        if (nativeConsoleActive() && &root == owner.consoleView.get()) return nullptr;
        if (root.getTitle().toStdString() == title) return &root;
        for (auto* child : root.getChildren())
            if (auto* found = findTitledControl (*child, title)) return found;
        return nullptr;
    }

    console::ConsoleAccessibility* consoleTree() const
    {
        return owner.consoleView != nullptr ? owner.consoleView->consoleAccessibilityForScenario() : nullptr;
    }

    std::optional<console::SemanticNode> consoleNodeById (const std::string& id) const
    {
        auto* tree = consoleTree();
        return tree != nullptr ? tree->semantics().find (id) : std::nullopt;
    }

    // A native console control by its accessible title. The AUX lanes answer
    // for their own controls, through auxLaneShowing.
    std::optional<console::SemanticNode> consoleNode (const std::string& title) const
    {
        if (! nativeConsoleActive()) return std::nullopt;
        auto* tree = consoleTree();
        auto node = tree != nullptr ? tree->semantics().findByTitle (title) : std::nullopt;
        if (! node || node->id.rfind ("aux.", 0) == 0) return std::nullopt;
        return node;
    }

    std::optional<console::SemanticNode> consolePointerNode (const std::string& title) const
    {
        static constexpr std::string_view expand = " Expand EQ controls", collapse = " Collapse EQ controls";
        const auto suffix = dusk::text::endsWith (title, expand) ? expand : collapse;
        if (! dusk::text::startsWith (title, "Track ") || ! dusk::text::endsWith (title, suffix))
            return consoleNode (title);
        auto node = consoleNode (title.substr (0, title.size() - suffix.size()) + " EQ graph");
        if (node) node->id.replace (node->id.rfind ('.'), std::string::npos, suffix == expand ? ".expand" : ".collapse");
        return node;
    }

   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::DuskPanelWindow* consolePointerWindow (const std::string& control, bool allowCovered = false) const
    {
        return scenarioConsolePointerWindow (owner.consoleView.get(), control, allowCovered);
    }
   #endif

    bool clickConsoleControl (const std::string& control, int clicks, bool right, bool allowCovered = false)
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* window = consolePointerWindow (control, allowCovered);
        if (window == nullptr) return false;
        if (right) return clicks == 1 && panelRightClick ("console", control);
        if (clicks == 1) return window->clickControlForScenario (control);
        if (clicks == 2) return window->doubleClickControlForScenario (control);
       #else
        (void) control; (void) clicks; (void) right; (void) allowCovered;
       #endif
        return false;
    }

    bool consoleAct (const std::string& id, a11y::Action action, double value, const std::string& text)
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* tree = consoleTree();
        return tree != nullptr
            && tree->perform (id, tree->semantics().generation(), action, value, text) == a11y::ActionResult::done;
       #else
        (void) id; (void) action; (void) value; (void) text;
        return false;
       #endif
    }

    bool nativeConsoleActive() const noexcept
    {
        return owner.consoleView != nullptr;
    }

    // The native console's window is up and shown, as it is while its stage is.
    static bool consoleShown()
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto* window = imgui::DuskPanelWindow::openForScenario ("console");
        return window != nullptr && window->isShown();
       #else
        return false;
       #endif
    }

   #if DUSKSTUDIO_HAS_NATIVE_UI
    const console::ConsoleSurfaceHost* observeConsoleDraws() const
    {
        return observeScenarioConsoleDraws (owner.consoleView.get());
    }
   #endif

    // Whether the native console's last frame drew a control, by its
    // ConsoleSemantics id or as "strip:<track>".
    static bool consoleDrew (const std::string& control)
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto* window = imgui::DuskPanelWindow::openForScenario ("console");
        return window != nullptr && window->isShown() && window->controlRectForScenario (control).has_value();
       #else
        (void) control;
        return false;
       #endif
    }

    // A strip on the page the console's model shows, which the native console
    // draws on its next frame.
    bool consolePageShows (int track) const
    {
        auto* view = owner.consoleView.get();
        if (view == nullptr || ! consoleShown()) return false;
        if (view->consoleModelForScenario().showsAllTracks()) return true;
        const auto range = view->rangeForBank (view->getBank());
        return track + 1 >= range.first && track + 1 <= range.second;
    }

    // How a native console knob turns: the channel EQ's band frequency and Q knobs
    // as 4K EQ 2's do. Empty for a control whose travel the harness does not model.
    static std::optional<EqKnobTravel> consoleKnobTravel (const console::SemanticNode& node)
    {
        static constexpr std::array<std::pair<const char*, EqKnob>, 4> kBands {
            { { ".eq.hf.", EqKnob::HfFreq }, { ".eq.hm.", EqKnob::HmFreq },
              { ".eq.lm.", EqKnob::LmFreq }, { ".eq.lf.", EqKnob::LfFreq } } };
        static constexpr std::array<double, 4> kDefaults {
            ChannelStripParams::kHfFreqDefault, ChannelStripParams::kHmFreqDefault,
            ChannelStripParams::kLmFreqDefault, ChannelStripParams::kLfFreqDefault };
        if (node.id.rfind ("track.", 0) != 0) return std::nullopt;
        for (std::size_t band = 0; band < kBands.size(); ++band)
        {
            const auto at = node.id.find (kBands[band].first);
            if (at == std::string::npos) continue;
            const auto control = node.id.substr (at + std::char_traits<char>::length (kBands[band].first));
            if (control == "frequency")
                return EqKnobTravel { kBands[band].second, node.minimum, node.maximum, kDefaults[band] };
            if (control == "q")
                return EqKnobTravel { EqKnob::Q, node.minimum, node.maximum, 1.0 };
        }
        return std::nullopt;
    }

    // A value on the knob's own steps, as the console's knob holds it.
    static double onKnobStep (const console::SemanticNode& node, double value)
    {
        return node.step > 0.0 ? node.minimum + node.step * std::round ((value - node.minimum) / node.step) : value;
    }

    AuxLaneComponent* auxLaneShowing()
    {
        for (int lane = 0; owner.auxView != nullptr && lane < Session::kNumAuxLanes; ++lane)
            if (auto* component = owner.auxView->getLaneComponent (lane); component != nullptr && component->isShowing())
                return component;
        return nullptr;
    }

    bool accessibleControl (const std::string& title, std::string& value, std::string& help) override
    {
        if (auto* lane = auxLaneShowing())
            if (const auto shown = lane->accessibleControlForScenario (title, help))
            {
                value = *shown;
                return true;
            }
        if (const auto node = consoleNode (title))
        {
            value = node->valueText;
            help = node->help;
            return true;
        }
        auto* control = findTitledControl (owner, title);
        auto* handler = control != nullptr ? control->getAccessibilityHandler() : nullptr;
        if (handler == nullptr || handler->getTitle().toStdString() != title) return false;
        help = handler->getHelp().toStdString();
        auto* valueInterface = handler->getValueInterface();
        value = valueInterface != nullptr ? valueInterface->getCurrentValueAsString().toStdString() : std::string {};
        return true;
    }

    bool setAccessibleValue (const std::string& title, const std::string& value) override
    {
        if (auto* lane = auxLaneShowing(); lane != nullptr && lane->setAccessibleValueForScenario (title, value))
            return true;
        if (const auto node = consoleNode (title))
            return consoleAct (node->id, a11y::Action::setValueText, 0.0, value);
        // From the window, as valueBoxText does: an embedded modal's controls
        // hang off it rather than off the main component.
        auto* control = findTitledControl (*owner.getTopLevelComponent(), title);
        auto* handler = control != nullptr ? control->getAccessibilityHandler() : nullptr;
        auto* valueInterface = handler != nullptr ? handler->getValueInterface() : nullptr;
        if (valueInterface == nullptr || valueInterface->isReadOnly()) return false;
        valueInterface->setValueAsString (juce::String (value.c_str()));
        return true;
    }

    std::string valueBoxText (const std::string& title) override
    {
        // A native console knob draws its value text under it.
        if (const auto node = consoleNode (title))
            return node->role == console::Role::slider ? node->valueText : std::string ("<no value box>");
        auto* control = findTitledControl (*owner.getTopLevelComponent(), title);
        if (control == nullptr) return "<missing>";
        for (auto* child : control->getChildren())
            if (auto* box = dynamic_cast<juce::Label*> (child))
                return box->getText().toStdString();
        return "<no value box>";
    }

    juce::Slider* findTitledKnob (const std::string& title)
    {
        return dynamic_cast<juce::Slider*> (findTitledControl (*owner.getTopLevelComponent(), title));
    }

    std::optional<double> knobTravelPosition (const std::string& title) override
    {
        if (const auto node = consoleNode (title))
        {
            const auto travel = consoleKnobTravel (*node);
            return travel ? std::optional<double> (travel->positionOf (onKnobStep (*node, node->value))) : std::nullopt;
        }
        auto* knob = findTitledKnob (title);
        if (knob == nullptr) return std::nullopt;
        return knob->valueToProportionOfLength (knob->getValue());
    }

    bool turnKnobTo (const std::string& title, double position) override
    {
        if (const auto node = consoleNode (title))
        {
            const auto travel = consoleKnobTravel (*node);
            return travel && consoleAct (node->id, a11y::Action::setValue, onKnobStep (*node, travel->valueAt (position)), {});
        }
        auto* knob = findTitledKnob (title);
        auto* handler = knob != nullptr ? knob->getAccessibilityHandler() : nullptr;
        auto* valueInterface = handler != nullptr ? handler->getValueInterface() : nullptr;
        if (valueInterface == nullptr || valueInterface->isReadOnly()) return false;
        valueInterface->setValue (knob->proportionOfLengthToValue (position));
        return true;
    }

    bool clickTitledControl (const std::string& title, bool right) override
    {
        if (const auto node = consolePointerNode (title))
            return node->enabled && clickConsoleControl (node->id, 1, right);
        auto* control = findTitledControl (*owner.getTopLevelComponent(), title);
        if (control == nullptr || ! control->isShowing()) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (control, control->getLocalBounds().getCentre()).toFloat();
        return clickAt (point.x, point.y, 1, right);
    }

    bool pressTitledControl (const std::string& title, bool down) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (const auto node = consolePointerNode (title))
        {
            auto* window = node->enabled ? consolePointerWindow (node->id) : nullptr;
            return window != nullptr && window->focusForScenario()
                && window->pointerControlForScenario (node->id, 0.5f, down);
        }
       #endif
        auto* control = findTitledControl (*owner.getTopLevelComponent(), title);
        if (control == nullptr || ! control->isShowing()) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (control, control->getLocalBounds().getCentre()).toFloat();
        return pointerAt (point.x, point.y, down);
    }

    int activeAuxLane() const override
    { return owner.auxView != nullptr ? owner.auxView->getActiveLane() : -1; }

    bool clickAuxSelector (int index) override
    {
        auto* button = owner.auxView != nullptr ? owner.auxView->selectorForScenario (index) : nullptr;
        if (button == nullptr || ! button->isShowing() || ! button->isEnabled()) return false;
        button->triggerClick();
        return true;
    }

    bool auxLaneLayoutMatches (int index) const override
    {
        auto* view = owner.auxView.get();
        if (view == nullptr || ! view->isShowing() || view->getActiveLane() != index) return false;
        for (int lane = 0; lane < Session::kNumAuxLanes; ++lane)
        {
            auto* body = view->getLaneComponent (lane);
            auto* button = view->selectorForScenario (lane);
            if (body == nullptr || button == nullptr || ! button->isShowing()
                || body->isShowing() != (lane == index) || button->getToggleState() != (lane == index)) return false;
            if (lane == index && (body->getWidth() < view->getWidth() - 24
                                  || body->getHeight() <= 0 || body->getY() < button->getBottom())) return false;
        }
        return true;
    }

    bool clickAt (float x, float y, int count, bool right = false)
    {
        return clickWith (x, y, count, right ? 4 : 0);
    }
    bool clickWith (float x, float y, int count, int modifiers)
    {
        juce::ComponentPeer* peer = owner.getPeer();
        if (peer == nullptr) return false;
        const auto time = std::chrono::duration_cast<std::chrono::milliseconds> (
            std::chrono::system_clock::now().time_since_epoch()).count();
        for (int click = 0; click < count; ++click)
        {
            dispatchMouseButton (*peer, x, y, true, time + click * 40, modifiers);
            dispatchMouseButton (*peer, x, y, false, time + click * 40 + 20, modifiers);
            notePointerButton (false);
        }
        return true;
    }

    bool clickAudioRegion (int track, int region, bool right, int modifiers) override
    {
        if (owner.tapeStrip == nullptr || ! owner.tapeStrip->isShowing()) return false;
        const auto bounds = owner.tapeStrip->audioRegionScreenRect (track, region);
        if (bounds.isEmpty()) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (owner.tapeStrip.get(), bounds.getCentre()).toFloat();
        return clickWith (point.x, point.y, 1, (right ? 4 : 0) | modifiers);
    }

    bool clickStripControl (StripKind kind, int index, const std::string& control, int clicks, bool right) override
    {
        if (nativeConsoleActive() && kind == StripKind::Channel && (control == "name" || control == "print"))
            return index >= 0 && index < Session::kNumTracks
                && clickConsoleControl ("track." + std::to_string (index) + "." + control, clicks, right);
        if (nativeConsoleActive() && kind == StripKind::Channel && control.rfind ("eq-", 0) == 0)
        {
            if (index < 0 || index >= Session::kNumTracks) return false;
            const auto prefix = "track." + std::to_string (index) + ".eq.";
            if (control == "eq-graph") return clickConsoleControl (prefix + "preview", clicks, right);
            static constexpr std::array bands { "HF", "HM", "LM", "LF" };
            const bool shape = dusk::text::startsWith (control, "eq-shape-");
            const std::string_view action = shape ? "eq-shape-" : "eq-tab-";
            if (! dusk::text::startsWith (control, action)) return false;
            const auto band = std::find (bands.begin(), bands.end(), std::string_view (control).substr (action.size()));
            if (band == bands.end()) return false;
            return clickConsoleControl (prefix + dusk::text::toLowerCase (*band) + (shape ? ".shape" : ".tab"),
                                        clicks, right);
        }
        if (nativeConsoleActive() && kind == StripKind::Bus && (control == "eq" || control == "comp"))
            return index >= 0 && index < Session::kNumBuses
                && clickConsoleControl ("bus." + std::to_string (index) + "." + control + ".editor", clicks, right);
        if (nativeConsoleActive() && kind == StripKind::Master && control == "comp")
            return index == 0 && clickConsoleControl ("master.comp.editor", clicks, right);
        const auto click = [this, clicks, right] (const juce::Component* component, juce::Point<int> point)
        {
            if (component == nullptr || ! component->isShowing()) return false;
            const auto at = owner.getTopLevelComponent()->getLocalPoint (component, point).toFloat();
            return clickAt (at.x, at.y, clicks, right);
        };
        if (kind == StripKind::Aux && control == "insert")
        {
            auto* lane = owner.auxView != nullptr ? owner.auxView->getLaneComponent (index) : nullptr;
            return lane != nullptr && click (lane, lane->insertPointForScenario());
        }
        return false;
    }

    std::vector<double> auxReturnRange (int lane) const override
    {
        auto* component = owner.auxView != nullptr ? owner.auxView->getLaneComponent (lane) : nullptr;
        return component != nullptr ? component->returnRangeForScenario() : std::vector<double> {};
    }

    std::uint32_t tapeRegionColour (int track, int region) const override
    {
        return owner.tapeStrip != nullptr ? owner.tapeStrip->regionAccentForScenario (track, region) : 0u;
    }
    bool tapeRegionShown (int track, int region) const override
    {
        return owner.tapeStrip != nullptr && owner.tapeStrip->isShowing()
            && ! owner.tapeStrip->audioRegionScreenRect (track, region).isEmpty();
    }

    bool clickMidiRegion (int track, int region, bool right) override
    {
        if (owner.tapeStrip == nullptr || ! owner.tapeStrip->isShowing()) return false;
        const auto bounds = owner.tapeStrip->midiRegionScreenRect (track, region);
        if (bounds.isEmpty()) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (owner.tapeStrip.get(), bounds.getCentre()).toFloat();
        return clickAt (point.x, point.y, 1, right);
    }
    bool dragTapeRegion (int track, int region, bool midi, int pixels) override
    {
        if (owner.tapeStrip == nullptr || ! owner.tapeStrip->isShowing()) return false;
        const auto bounds = midi ? owner.tapeStrip->midiRegionScreenRect (track, region)
                                 : owner.tapeStrip->audioRegionScreenRect (track, region);
        if (bounds.isEmpty()) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (owner.tapeStrip.get(), bounds.getCentre()).toFloat();
        return dragAt (point.x, point.y, point.x + (float) pixels, point.y);
    }

    std::vector<int> tapeRegionPoint (int track, int region, const std::string& kind) const override
    {
        auto* tape = owner.tapeStrip.get();
        if (tape == nullptr || ! tape->isShowing()) return {};
        const auto bounds = tape->audioRegionScreenRect (track, region);
        if (bounds.isEmpty()) return {};
        auto point = bounds.getCentre();
        if (kind == "trim-start") point.x = bounds.getX() + 1;
        else if (kind == "trim-end") point.x = bounds.getRight() - 1;
        else if (kind == "fade-in" || kind == "fade-out")
        {
            const auto& r = owner.session.track (track).regions[(size_t) region];
            point.y = bounds.getY() + 1;
            point.x = tape->xForSampleForScenario (kind == "fade-in" ? r.timelineStart + r.fadeInSamples
                : r.timelineStart + r.lengthInSamples - r.fadeOutSamples);
        }
        else if (kind != "body") return {};
        const auto window = owner.getTopLevelComponent()->getLocalPoint (tape, point);
        return { window.x, window.y };
    }
    bool tapeRegionPointer (int x, int y, bool down, int modifiers) override
    {
        return pointerAt ((float) x, (float) y, down, modifiers);
    }

    bool tapeRegionDragActive() const override
    {
        return owner.tapeStrip != nullptr && owner.tapeStrip->isRegionDragActive();
    }

    std::string tapeTakeBadgeText (int track) const override
    {
        auto* tape = owner.tapeStrip.get();
        if (tape == nullptr || ! tape->isShowing()
            || ! tape->getLocalBounds().withTrimmedTop (TapeStrip::kRulerH).contains (tape->takeBadgePointForScenario (track)))
            return {};
        return tape->takeBadgeTextForScenario (track);
    }

    bool clickTapeTakeBadge (int track, int clicks) override
    {
        if (tapeTakeBadgeText (track).empty()) return false;
        auto* tape = owner.tapeStrip.get();
        const auto point = owner.getTopLevelComponent()->getLocalPoint (tape, tape->takeBadgePointForScenario (track)).toFloat();
        return clickAt (point.x, point.y, clicks);
    }

    bool clickTapeMarker (int index, bool right) override
    {
        const auto at = tapeMarkerPoint (index);
        return at.size() == 2 && clickAt ((float) at[0], (float) at[1], 1, right);
    }
    std::vector<int> tapeMarkerPoint (int index) const override
    {
        auto* tape = owner.tapeStrip.get();
        if (tape == nullptr || ! tape->isShowing()
            || index < 0 || index >= (int) owner.session.getMarkers().size()) return {};
        const auto point = owner.getTopLevelComponent()->getLocalPoint (tape, tape->markerPointForScenario (index));
        return { point.x, point.y };
    }

    bool clickTapeTrackName (int track, int clicks, int modifiers) override
    {
        auto* tape = owner.tapeStrip.get();
        if (tape == nullptr || ! tape->isShowing()) return false;
        const auto point = tape->labelPointForScenario (track);
        if (! tape->getLocalBounds().withTrimmedTop (TapeStrip::kRulerH).contains (point)) return false;
        const auto at = owner.getTopLevelComponent()->getLocalPoint (tape, point).toFloat();
        return clickWith (at.x, at.y, clicks, modifiers);
    }
    std::vector<int> tapeTrackNamePoint (int track) const override
    {
        auto* tape = owner.tapeStrip.get();
        if (tape == nullptr || ! tape->isShowing()) return {};
        const auto point = tape->labelPointForScenario (track);
        if (! tape->getLocalBounds().withTrimmedTop (TapeStrip::kRulerH).contains (point)) return {};
        const auto at = owner.getTopLevelComponent()->getLocalPoint (tape, point);
        return { at.x, at.y };
    }
    int tapeNameEditorTrack() const override
    {
        return owner.tapeStrip != nullptr ? owner.tapeStrip->nameEditorTrackForScenario() : -1;
    }
    int tapeTrackRowY (int track) const override
    {
        auto* tape = owner.tapeStrip.get();
        if (tape == nullptr || ! tape->isShowing()) return -1;
        const auto point = tape->labelPointForScenario (track);
        if (! tape->getLocalBounds().withTrimmedTop (TapeStrip::kRulerH).contains (point)) return -1;
        return owner.getTopLevelComponent()->getLocalPoint (tape, point).y;
    }
    int tapeSelectedTrack() const override
    {
        return owner.tapeStrip != nullptr ? owner.tapeStrip->getSelectedTrack() : -1;
    }
    std::vector<int> tapeSelectedTracks() const override
    {
        return owner.tapeStrip != nullptr ? owner.tapeStrip->getSelectedTracks() : std::vector<int> {};
    }
    int consoleFocusedStrip() const override
    {
        return owner.consoleView != nullptr ? owner.consoleView->getFocusedStrip() : -1;
    }
    int consoleBank() const override
    {
        return owner.consoleView != nullptr ? owner.consoleView->getBank() : -1;
    }
    void restoreTrackFocus (int tapeTrack, int consoleStrip) override
    {
        if (owner.consoleView != nullptr) owner.consoleView->restoreFocusForScenario (consoleStrip);
        if (owner.tapeStrip != nullptr) owner.tapeStrip->setSelectedTrack (tapeTrack);
    }
    std::string stripInputText (int track) const override
    {
        return owner.consoleView != nullptr ? owner.consoleView->ioPanelForScenario().fieldText (track, ioconfig::Field::input)
                                            : std::string();
    }
    std::vector<int> consoleStripsOffTheirSlot() const override
    {
        std::vector<int> off;
        for (int track = 0; track < Session::kNumTracks; ++track)
        {
            auto* component = owner.consoleView != nullptr ? owner.consoleView->insertHosting (track) : nullptr;
            if (component == nullptr
                || component->pluginSlotForScenario() != &owner.engine.getChannelStrip (track).getPluginSlot())
                off.push_back (track);
        }
        return off;
    }

    // A point in the tape strip's name column, in window coordinates, when it
    // is on screen below the ruler.
    bool tapeNameColumnPoint (juce::Point<int> point, float& x, float& y) const
    {
        auto* tape = owner.tapeStrip.get();
        if (tape == nullptr || ! tape->isShowing()
            || ! tape->getLocalBounds().withTrimmedTop (TapeStrip::kRulerH).contains (point)) return false;
        const auto at = owner.getTopLevelComponent()->getLocalPoint (tape, point).toFloat();
        x = at.x;
        y = at.y;
        return true;
    }
    bool tapePointer (float x, float y, bool down, std::int64_t time)
    {
        juce::ComponentPeer* peer = owner.getPeer();
        if (peer == nullptr) return false;
        dispatchMouseButton (*peer, x, y, down, time);
        notePointerButton (down);
        return true;
    }
    static std::int64_t pointerTime()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds> (
            std::chrono::system_clock::now().time_since_epoch()).count();
    }
    bool dragTapeTrackName (int track, int gap, bool release) override
    {
        if (owner.tapeStrip == nullptr) return false;
        float fromX = 0, fromY = 0, toX = 0, toY = 0;
        if (! tapeNameColumnPoint (owner.tapeStrip->labelPointForScenario (track), fromX, fromY)
            || ! tapeNameColumnPoint (owner.tapeStrip->trackMoveGapPointForScenario (gap), toX, toY)) return false;
        const auto time = pointerTime();
        if (! tapePointer (fromX, fromY, true, time)) return false;
        heldTapePress = { fromX, fromY };
        tapePointer (toX, toY, true, time + 40);
        return ! release || releaseTapeTrackName (gap);
    }
    // Off screen, the button still comes up, where it went down.
    bool releaseTapeTrackName (int gap) override
    {
        float x = 0, y = 0;
        const bool atGap = owner.tapeStrip != nullptr
                        && tapeNameColumnPoint (owner.tapeStrip->trackMoveGapPointForScenario (gap), x, y);
        if (! atGap && heldTapePress) std::tie (x, y) = *heldTapePress;
        const bool released = (atGap || heldTapePress) && tapePointer (x, y, false, pointerTime());
        heldTapePress.reset();
        return atGap && released;
    }
    bool nudgeTapeTrackName (int track, int pixels) override
    {
        float x = 0, y = 0;
        if (owner.tapeStrip == nullptr
            || ! tapeNameColumnPoint (owner.tapeStrip->labelPointForScenario (track), x, y)) return false;
        const auto time = pointerTime();
        const float to = y + (float) pixels;
        return tapePointer (x, y, true, time) && tapePointer (x, to, true, time + 40)
            && tapePointer (x, to, false, time + 80);
    }
    int tapeMoveLineY() const override
    {
        auto* tape = owner.tapeStrip.get();
        if (tape == nullptr || ! tape->isShowing()) return -1;
        const int local = tape->trackMoveLineYForScenario();
        return local < 0 ? -1
                         : owner.getTopLevelComponent()->getLocalPoint (tape, tape->getLocalBounds().getTopLeft().withY (local)).y;
    }

    bool dragTapeMarker (int index, float toFraction) override
    {
        auto* tape = owner.tapeStrip.get();
        if (tape == nullptr || ! tape->isShowing()
            || index < 0 || index >= (int) owner.session.getMarkers().size()) return false;
        auto* window = owner.getTopLevelComponent();
        const auto from = window->getLocalPoint (tape, tape->markerPointForScenario (index)).toFloat();
        const auto to = window->getLocalPoint (tape, tape->rulerPointForScenario (toFraction)).toFloat();
        return dragAt (from.x, from.y, to.x, from.y);
    }

    bool dragAt (float startX, float startY, float endX, float endY)
    {
        juce::ComponentPeer* peer = owner.getPeer();
        if (peer == nullptr) return false;
        const auto time = std::chrono::duration_cast<std::chrono::milliseconds> (
            std::chrono::system_clock::now().time_since_epoch()).count();
        dispatchMouseButton (*peer, startX, startY, true, time);
        dispatchMouseButton (*peer, endX, endY, true, time + 40);
        dispatchMouseButton (*peer, endX, endY, false, time + 80);
        notePointerButton (false);
        return true;
    }

    int pianoVelocityHeight() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.pianoRollShowing() ? static_cast<int> (std::lround (
            owner.pianoRoll->laneBoundsForScenario (false)[3] / owner.pianoRoll->scaleForScenario())) : 0;
       #else
        return 0;
       #endif
    }

    bool dragPianoVelocity (std::int64_t tick, float fraction) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! owner.pianoRollShowing()) return false;
        ImVec2 point;
        if (! owner.pianoRoll->notePointForScenario (tick, 60, point)) return false;
        const auto lane = owner.pianoRoll->laneBoundsForScenario (false);
        if (lane[3] <= 0) return false;
        return pianoDrag ({ point.x, static_cast<float> (lane[1] + lane[3] * 0.5) },
            { point.x, static_cast<float> (lane[1] + lane[3] * (1 - fraction)) });
       #else
        (void) tick; (void) fraction; return false;
       #endif
    }

    bool resizePianoVelocity (int pixels) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! owner.pianoRollShowing()) return false;
        const auto lane = owner.pianoRoll->laneBoundsForScenario (false);
        if (lane[3] <= 0) return false;
        const auto scale = owner.pianoRoll->scaleForScenario();
        const ImVec2 start { static_cast<float> (lane[0]) + 20 * scale, static_cast<float> (lane[1]) - 2 * scale };
        return pianoDrag (start, { start.x, start.y - static_cast<float> (pixels) * scale });
       #else
        (void) pixels; return false;
       #endif
    }

    bool togglePianoCc() override
    {
        return clickPianoControl ("toggle-cc");
    }

    int pianoCcHeight() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.pianoRollShowing() ? static_cast<int> (std::lround (
            owner.pianoRoll->laneBoundsForScenario (true)[3] / owner.pianoRoll->scaleForScenario())) : 0;
       #else
        return 0;
       #endif
    }

    bool dragPianoCc (std::int64_t tick, float fraction) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! owner.pianoRollShowing()) return false;
        ImVec2 point;
        if (! owner.pianoRoll->notePointForScenario (tick, 60, point)) return false;
        const auto lane = owner.pianoRoll->laneBoundsForScenario (true);
        if (lane[3] <= 0) return false;
        return pianoDrag ({ point.x, static_cast<float> (lane[1] + lane[3] * 0.5) },
            { point.x, static_cast<float> (lane[1] + lane[3] * (1 - fraction)) });
       #else
        (void) tick; (void) fraction; return false;
       #endif
    }

    bool resizePianoCc (int pixels) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! owner.pianoRollShowing()) return false;
        const auto lane = owner.pianoRoll->laneBoundsForScenario (true);
        if (lane[3] <= 0) return false;
        const auto scale = owner.pianoRoll->scaleForScenario();
        const ImVec2 start { static_cast<float> (lane[0]) + 20 * scale, static_cast<float> (lane[1]) - 2 * scale };
        return pianoDrag (start, { start.x, start.y - static_cast<float> (pixels) * scale });
       #else
        (void) pixels; return false;
       #endif
    }

    bool wheelPianoVelocity (float delta) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! owner.pianoRollShowing() || ! owner.pianoRoll->wheelForScenario (delta, false, false, false, true)) return false;
        owner.pianoRollWindow->expectInputForScenario();
        return true;
       #else
        (void) delta; return false;
       #endif
    }

    bool doubleClickAudioRegion (int track, int region) override
    {
        if (owner.tapeStrip == nullptr || ! owner.tapeStrip->isShowing()) return false;
        const auto bounds = owner.tapeStrip->audioRegionScreenRect (track, region);
        if (bounds.isEmpty()) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (owner.tapeStrip.get(), bounds.getCentre()).toFloat();
        return clickAt (point.x, point.y, 2);
    }

    bool audioEditorOpen() const override { return owner.audioEditorOpen(); }
    int audioEditorRegion() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.audioEditorShowing() && owner.audioEditorView != nullptr)
            return owner.audioEditorView->regionIndex();
       #endif
        return owner.audioEditorRegionIdx;
    }
    int audioEditorTrack() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.audioEditorShowing() && owner.audioEditorView != nullptr)
            return owner.audioEditorView->trackIndex();
       #endif
        return owner.audioEditorOpen() ? owner.audioEditorTrackIdx : -1;
    }
    bool clickAudioEditorWaveform() override { return clickAudioEditorControl ("waveform"); }

    // Typed at the editor's child, so the key takes the path a focused child gives it.
    bool pressAudioEditorKey (const std::string& description) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.audioEditorShowing() && owner.audioEditorWindow->inputForScenario (description);
       #else
        (void) description;
        return false;
       #endif
    }

    bool clickOutsideAudioEditor() override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (owner.audioEditorDim == nullptr) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (
            owner.audioEditorDim.get(), owner.audioEditorDim->getLocalBounds().getTopLeft()).toFloat();
        return clickAt (point.x + 2.0f, point.y + 2.0f, 1);
       #else
        return false;
       #endif
    }
    void openPianoRoll (int track, int region) override { owner.openPianoRoll (track, region); }
    void closePianoRoll() override { owner.destroyPianoRoll(); }
    int pianoRollRegion() const override { return owner.pianoRollRegionIdx; }
    bool pianoRollOpen() const override { return owner.pianoRollShowing(); }
    int pianoRowOnScreen (int pitch, const std::filesystem::path& scratch) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* piano = owner.pianoRoll;
        if (! owner.pianoRollShowing() || piano == nullptr) return -1;
        int width = 0, height = 0;
        std::vector<unsigned char> pixels;
        if (! capturePianoPixels (scratch, width, height, pixels)) return -1;

        ImVec2 row;
        if (! piano->notePointForScenario (0, pitch, row)) return -1;
        const auto grid = piano->gridBoundsForScenario();
        if (row.y < grid[1] || row.y >= grid[1] + grid[3]) return -1;
        const auto scale = piano->scaleForScenario();
        const int y = static_cast<int> (std::lround (row.y));
        const int x0 = std::max (0, static_cast<int> (std::lround (grid[0] + 2 * scale)));
        const int x1 = std::min (width, static_cast<int> (std::lround (grid[0] + grid[2] - 4 * scale)));
        if (y < 0 || y >= height || x0 >= x1) return -1;

        // Note fills are saturated hues; the grid, its lines and the 1 px
        // cursors are grey or too thin to count.
        int notes = 0, run = 0;
        for (int x = x0; x <= x1; ++x)
        {
            bool fill = false;
            if (x < x1)
            {
                const auto* p = &pixels[((std::size_t) y * (std::size_t) width + (std::size_t) x) * 3];
                const int high = std::max ({ p[0], p[1], p[2] });
                const int low = std::min ({ p[0], p[1], p[2] });
                fill = high - low > 60 && high > 90;
            }
            if (fill) { ++run; continue; }
            if (run >= 4) ++notes;
            run = 0;
        }
        return notes;
       #else
        (void) pitch; (void) scratch;
        return -1;
       #endif
    }
    int pianoLaneValueOnScreen (bool cc, std::int64_t tick, const std::filesystem::path& scratch) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* piano = owner.pianoRoll;
        if (! owner.pianoRollShowing() || piano == nullptr) return -1;
        ImVec2 point;
        if (! piano->notePointForScenario (tick, 60, point)) return -1;
        const auto area = piano->laneBoundsForScenario (cc);
        const int x = static_cast<int> (std::lround (point.x));
        if (area[3] <= 0 || x < area[0] || x >= area[0] + area[2]) return -1;
        int width = 0, height = 0;
        std::vector<unsigned char> pixels;
        if (! capturePianoPixels (scratch, width, height, pixels) || x < 0 || x >= width) return -1;
        const int top = std::max (0, static_cast<int> (std::ceil (area[1])));
        const int bottom = std::min (height, static_cast<int> (std::ceil (area[1] + area[3])));
        for (int y = top; y < bottom; ++y)
        {
            const auto* pixel = &pixels[((std::size_t) y * (std::size_t) width + (std::size_t) x) * 3];
            const int high = std::max ({ pixel[0], pixel[1], pixel[2] });
            const int low = std::min ({ pixel[0], pixel[1], pixel[2] });
            if (high - low > 60 && high > 90)
                return std::clamp (static_cast<int> (std::lround (127 * (area[1] + area[3] - y) / area[3])), 0, 127);
        }
        return 0;
       #else
        (void) cc; (void) tick; (void) scratch;
        return -1;
       #endif
    }
    int pianoControlPeakOnScreen (const std::string& control, const std::filesystem::path& scratch) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        auto* piano = owner.pianoRoll;
        if (! owner.pianoRollShowing() || piano == nullptr) return -1;
        const auto box = piano->controlBoundsForScenario (control);
        if (box[2] <= 0 || box[3] <= 0) return -1;
        int width = 0, height = 0;
        std::vector<unsigned char> pixels;
        if (! capturePianoPixels (scratch, width, height, pixels)) return -1;
        // Inset past the outline, which is drawn the same either way.
        const auto inset = 3 * piano->scaleForScenario();
        const int x0 = std::max (0, static_cast<int> (std::ceil (box[0] + inset)));
        const int y0 = std::max (0, static_cast<int> (std::ceil (box[1] + inset)));
        const int x1 = std::min (width, static_cast<int> (std::floor (box[0] + box[2] - inset)));
        const int y1 = std::min (height, static_cast<int> (std::floor (box[1] + box[3] - inset)));
        if (x0 >= x1 || y0 >= y1) return -1;
        int peak = 0;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
            {
                const auto* p = &pixels[((std::size_t) y * (std::size_t) width + (std::size_t) x) * 3];
                peak = std::max ({ peak, (int) p[0], (int) p[1], (int) p[2] });
            }
        return peak;
       #else
        (void) control; (void) scratch;
        return -1;
       #endif
    }
    bool clickPianoGrid (std::int64_t tick, int pitch) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! owner.pianoRollShowing()) return false;
        ImVec2 point;
        if (! owner.pianoRoll->notePointForScenario (tick, pitch, point)) return false;
        const auto grid = owner.pianoRoll->gridBoundsForScenario();
        if (point.x < grid[0] || point.x >= grid[0] + grid[2]
            || point.y < grid[1] || point.y >= grid[1] + grid[3]) return false;
        return pianoPointer (point.x, point.y, true) && pianoPointer (point.x, point.y, false);
       #else
        (void) tick; (void) pitch; return false;
       #endif
    }
    bool doubleClickMidiRegion (int track, int region) override
    {
        if (owner.tapeStrip == nullptr || ! owner.tapeStrip->isShowing()) return false;
        const auto bounds = owner.tapeStrip->midiRegionScreenRect (track, region);
        if (bounds.isEmpty()) return false;
        const auto point = owner.getTopLevelComponent()->getLocalPoint (owner.tapeStrip.get(), bounds.getCentre()).toFloat();
        return clickAt (point.x, point.y, 2);
    }

    bool pressPianoRollKey (const std::string& description) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! owner.pianoRollShowing()) return false;
        const bool handled = owner.pianoRoll->handleShellKey (description, false);
        owner.pianoRollWindow->expectInputForScenario();
        return handled;
       #else
        (void) description; return false;
       #endif
    }

    bool inputPianoRoll (const std::string& description) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.pianoRollShowing() && owner.pianoRollWindow->inputForScenario (description);
       #else
        (void) description;
        return false;
       #endif
    }
    bool pianoKeyboardFocus (bool focused) override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (! owner.pianoRollShowing()) return false;
        owner.pianoRollWindow->expectInputForScenario();
        return owner.pianoRollWindow->keyboardFocusForScenario (focused);
       #else
        (void) focused;
        return false;
       #endif
    }
    int panelKeyRepeat (const std::string& panel) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto* window = panel == "piano-roll"       ? owner.pianoRollWindow.get()
                           : panel == "virtual-keyboard" ? owner.virtualKeyboardWindow.get()
                                                         : nullptr;
        if (window == nullptr || ! window->isOpen()) return -1;
        return window->ignoresKeyRepeatForScenario() ? 1 : 0;
       #else
        (void) panel;
        return -1;
       #endif
    }
    int panelTopmostAtCentre (const std::string& panel) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        const auto* window = panel == "piano-roll"       ? owner.pianoRollWindow.get()
                           : panel == "virtual-keyboard" ? owner.virtualKeyboardWindow.get()
                                                         : imgui::DuskPanelWindow::openForScenario (panel);
        const auto* editor = window == nullptr ? imgui::DafEditorHost::openForScenario (panel) : nullptr;
        const auto handle = window != nullptr ? window->nativeWindowHandleForScenario()
                          : editor != nullptr ? editor->nativeWindow() : 0;
        if (handle == 0) return -1;
        // A Wayland surface has no X11 stacking order, even when Xwayland is available.
        if (window != nullptr ? window->usesWaylandForScenario() : nativeWaylandWindow()) return -2;
        const auto topmost = platform::topmostSiblingAtCentre (handle);
        if (! topmost) return -2;
        return *topmost == handle ? 1 : 0;
       #else
        (void) panel;
        return -1;
       #endif
    }
    float panelCoverDim (const std::string& panel) const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        if (const auto* window = imgui::DuskPanelWindow::openForScenario (panel))
            return window->coverDimDrawnForScenario();
        if (const auto* editor = imgui::DafEditorHost::openForScenario (panel))
            return editor->coverForScenario();
        return -1.0f;
       #else
        (void) panel;
        return -1.0f;
       #endif
    }
    bool pianoNativeWindowOpen() const override
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        return owner.pianoRollWindow != nullptr && owner.pianoRollWindow->isOpen();
       #else
        return false;
       #endif
    }

    bool loadMasteringFile (const std::filesystem::path& path) override
    {
        return owner.masteringView != nullptr && owner.masteringView->loadFile (path);
    }

    bool clickMasteringWaveform (float fraction) override
    {
        auto* view = owner.masteringView.get();
        return view != nullptr && owner.masteringPageShowing() && view->pagePointerForScenario ("waveform", fraction, true)
            && view->pagePointerForScenario ("waveform", fraction, false);
    }

    bool mixdownRunning() const override
    {
        const auto* panel = dynamic_cast<BounceDialog*> (owner.mixdownModal.getBody());
        return panel != nullptr && panel->isRenderRunning();
    }
    bool renderRunning() const override
    {
        for (auto* modal : EmbeddedModal::activeModalStack())
            if (auto* render = modal->render();
                render != nullptr && render->isRenderRunning())
                return true;
        for (auto* render : hostedRenders())
            if (render->isRenderRunning())
                return true;
        return false;
    }
    int hostedRenderCount() const override { return (int) hostedRenders().size(); }
    std::string statusMessage() const override { return owner.statusLabel.getText().toStdString(); }
    std::string statusTooltip() const override { return owner.statusLabel.getTooltip().toStdString(); }

    void requestSessionSwitch (const std::filesystem::path& sessionJson) override
    {
        owner.openSessionPath (hostFile (sessionJson));
    }

    bool openSession (const std::filesystem::path& sessionJson) override
    {
        return owner.loadSessionFromJson (hostFile (sessionJson));
    }

    bool answerRecovery (Recovery choice) override
    {
        return owner.answerRecoveryPrompt ((int) choice);
    }

    void rememberLaunchWindow() override
    {
        const auto bounds = mainWindowBounds();
        if (bounds.size() >= launch.window.size())
            std::copy_n (bounds.begin(), launch.window.size(), launch.window.begin());
    }

    std::vector<std::string> launchStateDiff() const override
    {
        std::vector<std::string> lines;

        const auto& stack = EmbeddedModal::activeModalStack();
        if (! stack.empty())
        {
            auto line = std::to_string (stack.size())
                      + (stack.size() == 1 ? " modal open" : " modals open");
            const auto text = modalText();
            const auto title = text.substr (0, text.find ('\n'));
            if (! title.empty()) line += ": " + title;
            lines.push_back (std::move (line));
        }

        if (! stageViewMatches (Stage::Recording))
            lines.push_back (std::string ("stage is ") + stageName (owner.engine.getStage()));

        if (owner.tapeStripExpanded != launch.tapeExpanded)
            lines.push_back (owner.tapeStripExpanded ? "tape strip expanded" : "tape strip collapsed");

        if (owner.tapeStrip != nullptr)
        {
            if (owner.tapeStrip->isChaseEnabled() != launch.tapeChase)
                lines.push_back (owner.tapeStrip->isChaseEnabled() ? "tape chase on" : "tape chase off");
            if (owner.tapeStrip->showsAllTracksForScenario() != launch.tapeShowAll)
                lines.push_back (owner.tapeStrip->showsAllTracksForScenario() ? "tape shows every track"
                                                                              : "tape hides empty tracks");
            if (owner.tapeStrip->getSelectedTrack() != launch.tapeSelectedTrack)
                lines.push_back ("tape selects track " + std::to_string (owner.tapeStrip->getSelectedTrack()));
            if (const auto picked = owner.tapeStrip->getSelectedTracks(); picked.size() > 1)
                lines.push_back ("tape selects " + std::to_string (picked.size()) + " tracks");
            if (owner.tapeStrip->nameEditorOpenForScenario())
                lines.push_back ("tape name editor open");
            if (tapeRegionDragActive())
                lines.push_back ("tape region drag still held");
            if (owner.tapeStrip->trackMovePressedForScenario())
                lines.push_back ("tape name press or drag still held");
            if (owner.tapeStrip->pointerDragActiveForScenario() && ! tapeRegionDragActive()
                && ! owner.tapeStrip->trackMovePressedForScenario())
                lines.push_back ("tape pointer drag still held");
        }
        if (heldPointerPress)
            lines.push_back ("pointer button still held");

        const auto& transport = owner.engine.getTransport();
        if (! transport.isStopped())
            lines.push_back (transport.isRecording() ? "transport is recording" : "transport is playing");

        if (const auto back = moveBackToLaunch())
        {
            const int slot = back->lo;
            lines.push_back ("tracks moved: the strip built for track " + std::to_string (slot + 1)
                             + " runs track " + std::to_string (back->newToOld[(std::size_t) slot] + 1));
        }

        for (int index = 0; index < Session::kNumTracks; ++index)
        {
            const auto& track = owner.session.track (index);
            const auto who = "track " + std::to_string (index);
            if (track.recordArmed.load()) lines.push_back (who + " armed");

            const auto audio = track.regions.size();
            const auto midi = track.midiRegions.current().size();
            if (audio != 0 || midi != 0)
                lines.push_back (who + " holds " + std::to_string (audio) + " audio and "
                                 + std::to_string (midi) + " midi regions");

            const int mode = track.mode.load();
            if (mode != launch.trackMode[(std::size_t) index])
                lines.push_back (who + " mode is " + std::to_string (mode)
                                 + ", launched " + std::to_string (launch.trackMode[(std::size_t) index]));
            if (track.midiInputIndex.load() >= 0)
                lines.push_back (who + " selects MIDI input " + std::to_string (track.midiInputIndex.load()));

            auto& channel = owner.engine.getChannelStrip (index);
            if (channel.getPluginSlot().isLoaded()) lines.push_back (who + " has a hosted plug-in");
            if (channel.isNativeClapLoaded() || channel.isNativeLv2Loaded() || channel.isNativeVst3Loaded()
                || channel.isNativeAuLoaded())
                lines.push_back (who + " has a native plug-in");
            if (channel.isBuiltinLoaded()) lines.push_back (who + " has a built-in unit");
            const auto unit = channel.isBuiltinLoaded() ? channel.getBuiltinSlot().getPluginId() : std::string();
            if (track.builtinUnitId != unit)
                lines.push_back (who + " carries built-in '" + track.builtinUnitId + "' in the session, its strip '" + unit + "'");
            if ((track.pluginDescriptor.has_value() || track.pluginLegacyDescriptionXml.isNotEmpty())
                && ! channel.getPluginSlot().isLoaded())
                lines.push_back (who + " carries a hosted plug-in in the session that its strip has not loaded");
        }

        for (int index = 0; index < Session::kNumAuxLanes; ++index)
            for (int slot = 0; slot < AuxLaneParams::kMaxLanePlugins; ++slot)
            {
                auto& lane = owner.engine.getAuxLaneStrip (index);
                const auto& params = owner.session.auxLane (index);
                const auto where = "aux " + std::to_string (index) + " slot " + std::to_string (slot);
                if (lane.getPluginSlot (slot).isLoaded()) lines.push_back (where + " has a hosted plug-in");
                if (lane.isNativeClapLoaded (slot) || lane.isNativeLv2Loaded (slot) || lane.isNativeVst3Loaded (slot)
                    || lane.isNativeAuLoaded (slot))
                    lines.push_back (where + " has a native plug-in");
                if (lane.isBuiltinLoaded (slot)) lines.push_back (where + " has a built-in unit");
                const auto unit = lane.isBuiltinLoaded (slot) ? lane.getBuiltinSlot (slot).getPluginId() : std::string();
                const auto& carried = params.builtinUnitId[(std::size_t) slot];
                if (carried != unit)
                    lines.push_back (where + " carries built-in '" + carried + "' in the session, its strip '" + unit + "'");
                if ((params.pluginDescriptor[(std::size_t) slot].has_value()
                     || params.pluginLegacyDescriptionXml[(std::size_t) slot].isNotEmpty())
                    && ! lane.getPluginSlot (slot).isLoaded())
                    lines.push_back (where + " carries a hosted plug-in in the session that its strip has not loaded");
            }

        if (owner.consoleView != nullptr)
        {
            if (owner.consoleView->getBank() != launch.consoleBank)
                lines.push_back ("console bank is " + std::to_string (owner.consoleView->getBank())
                                 + ", launched " + std::to_string (launch.consoleBank));
            if (owner.consoleView->getFocusedStrip() != launch.consoleFocus)
                lines.push_back ("console focuses strip " + std::to_string (owner.consoleView->getFocusedStrip()));
        }

        if (pianoRollOpen())      lines.push_back ("piano roll open");
        if (audioEditorOpen())    lines.push_back ("audio editor open");
        if (audioSettingsOpen())  lines.push_back ("audio settings open");
        if (startupDialogOpen())  lines.push_back ("startup dialog open");
        if (virtualKeyboardOpen()) lines.push_back ("virtual keyboard open");
        if (tunerOpen())          lines.push_back ("tuner open");
        if (owner.masteringView != nullptr && owner.masteringView->exporting()) lines.push_back ("master export dialog open");
        if (masterTapeEditorOpen()) lines.push_back ("master tape editor open");
        for (int t = 0; t < Session::kNumTracks; ++t)
            if (compEditorOpen (StripKind::Channel, t)) lines.push_back ("track " + std::to_string (t + 1) + " compressor editor open");
        for (int b = 0; b < Session::kNumBuses; ++b)
            if (compEditorOpen (StripKind::Bus, b)) lines.push_back ("bus " + std::to_string (b + 1) + " compressor editor open");
        if (compEditorOpen (StripKind::Master, 0)) lines.push_back ("master compressor editor open");
        if (owner.engineDetached) lines.push_back ("a quit holds the audio off");
        if (! owner.isTimerRunning()) lines.push_back ("autosave stopped");
        if (owner.startupPickInFlight != 0) lines.push_back ("a startup pick still waits");
        if (owner.session.master().mute.load() != launch.masterMute)
            lines.push_back (owner.session.master().mute.load() ? "master muted" : "master unmuted");

        const auto masteringSource = owner.session.mastering().sourceFile.getFullPathName().toStdString();
        if (masteringSource != launch.masteringSource)
            lines.push_back ("mastering source is "
                             + (masteringSource.empty() ? std::string ("cleared") : masteringSource));

        if (owner.engine.isProcessingSuspended()) lines.push_back ("engine processing suspended");

        if (std::abs (uiScale() - launch.uiScale) > 0.0001)
            lines.push_back ("ui scale is " + std::to_string (uiScale())
                             + ", launched " + std::to_string (launch.uiScale));

        if (juce::ComponentPeer* peer = owner.getPeer())
        {
            if (peer->isFullScreen()) lines.push_back ("window is full screen");
            const auto bounds = peer->getBounds();
            const std::array<int, 4> now { bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight() };
            if (now != launch.window)
                lines.push_back ("window is " + std::to_string (now[2]) + "x" + std::to_string (now[3])
                                 + " at " + std::to_string (now[0]) + "," + std::to_string (now[1])
                                 + ", launched " + std::to_string (launch.window[2]) + "x"
                                 + std::to_string (launch.window[3]) + " at "
                                 + std::to_string (launch.window[0]) + "," + std::to_string (launch.window[1]));
        }

        const auto sessionDir = scenario::currentSessionDirectory (owner.session);
        if (sessionDir != launch.sessionDir)
            lines.push_back ("session directory is " + sessionDir.string());

        return lines;
    }

    void resetForScenario() override
    {
        // A focused native child can make the peer report focus until teardown
        // leaves the keyboard at the pointer root. Transfer it to the parent first.
        if (juce::ComponentPeer* peer = owner.getPeer())
            platform::bringWindowToFront (*peer);

        for (int guard = 0; guard < 32 && ! EmbeddedModal::activeModalStack().empty(); ++guard)
            closeTopModal();
        dropMasterExport();
        abandonPendingFlows();
        panelFramesOnDemand (false, true);

        owner.destroyPianoRoll();
        owner.destroyAudioEditor();
        owner.closeAudioSettings();
        // Cancelled before the button comes up, so the release drops nothing.
        if (owner.tapeStrip != nullptr)
        {
            owner.tapeStrip->cancelTrackNameEdit();
            owner.tapeStrip->cancelPointerDrags();
        }
        if (heldTapePress) releaseTapeTrackName (-1);
        if (heldPointerPress) pointerAt (-1.0f, -1.0f, false);
        faceButtonHeld = false;
        closeStartupDialog();
        closeAccessibilityFixture();
        owner.closeVirtualKeyboard();
        owner.closeTuner();
        closeMasterTape();
        closeCompEditor (StripKind::Master, 0);
        for (int b = 0; b < Session::kNumBuses; ++b)
            closeCompEditor (StripKind::Bus, b);
        for (int track = 0; track < Session::kNumTracks; ++track)
        {
            if (owner.consoleView == nullptr) continue;
            closeStripModuleEditors (track);
            closeBuiltin (track);
        }

        owner.stopTransportForSessionSwitch();
        owner.engine.flushMidiRecoveryFiles();
        // Only another move hands the strips back to the slots they launched
        // in, and the tracks' data goes with them.
        if (const auto back = moveBackToLaunch()) owner.engine.moveTracks (*back);
        for (int track = 0; track < Session::kNumTracks; ++track)
            owner.session.setTrackArmed (track, false);

        owner.restoreUiScaleForScenario ((float) launch.uiScale);
        switchToStage (Stage::Recording);
        owner.setTimelineVisible (launch.tapeExpanded);
        if (owner.consoleView != nullptr)
        {
            owner.consoleView->setBank (launch.consoleBank);
            owner.consoleView->restoreFocusForScenario (launch.consoleFocus);
        }
        // Through the header button so the strip and the lit toggle agree.
        if (owner.hdrChaseBtn.getToggleState() != launch.tapeChase) owner.hdrChaseBtn.triggerClick();
        if (owner.tapeStrip != nullptr)
        {
            owner.tapeStrip->setChaseEnabled (launch.tapeChase);
            owner.tapeStrip->setShowAllTracksForScenario (launch.tapeShowAll);
            owner.tapeStrip->setSelectedTrack (launch.tapeSelectedTrack);
            owner.tapeStrip->clearSelectionsForScenario();
            // A case that puts its session back refits the zoom to whatever the
            // transport holds then, and a playhead left near zero zooms the next
            // case's regions off screen.
            auto view = tapeView();
            view[0] = launch.tapeZoom;
            view[1] = launch.tapeScroll;
            view[2] = launch.tapeRowScroll;
            view[4] = launch.tapeRowHeight;
            owner.tapeStrip->restoreViewForScenario (view);
        }

        owner.engine.getUndoManager().clearUndoHistory();
        owner.focusMainCanvas();
        PianoRollEdit::clipboard.clear();

        if (scenario::currentSessionDirectory (owner.session) != launch.sessionDir)
            scenario::applySessionDirectory (owner.session, launch.sessionDir);
        // Cases put their session back by opening a saved copy, which marks it
        // opened from disk even when the launch session never was.
        owner.sessionOnDisk = launch.sessionOnDisk;
        owner.ownedMidiRecoveryDir = launch.midiRecoveryDir;

        // Leaving full screen can recreate the peer, so it is fetched again
        // before the launch bounds go back.
        if (juce::ComponentPeer* peer = owner.getPeer(); peer != nullptr && peer->isFullScreen())
            owner.toggleFullScreen();
        if (juce::ComponentPeer* peer = owner.getPeer())
        {
            auto bounds = peer->getBounds();
            bounds.setBounds (launch.window[0], launch.window[1], launch.window[2], launch.window[3]);
            if (peer->getBounds() != bounds) peer->setBounds (bounds, false);
        }
    }

    void publishAsAutosave() override
    {
        for (auto* modal : EmbeddedModal::activeModalStack())
            if (auto* render = modal->render();
                render != nullptr && render->hasUnfinishedRender())
                return;
        for (auto* render : hostedRenders())
            if (render->hasUnfinishedRender())
                return;
        owner.engine.publishPluginStateForSave (false);
    }

    // The move that gives every slot back the strip it launched with; nullopt
    // when none has moved.
    std::optional<TrackMovePlan> moveBackToLaunch() const
    {
        std::array<int, Session::kNumTracks> newToOld {};
        bool moved = false;
        for (int track = 0; track < Session::kNumTracks; ++track)
        {
            int now = 0;
            while (now < Session::kNumTracks - 1
                   && &owner.engine.getChannelStrip (now) != launch.stripOrder[(std::size_t) track])
                ++now;
            newToOld[(std::size_t) track] = now;
            moved = moved || now != track;
        }
        return moved ? trackMoveFromNewToOld (newToOld) : std::nullopt;
    }

    // What the window held before the first scenario ran. Everything the suite
    // runner puts back, and everything it measures drift against.
    struct LaunchState
    {
        double uiScale = 1.0;
        bool tapeExpanded = false;
        bool tapeChase = false;
        bool tapeShowAll = false;
        double tapeZoom = 1.0;
        double tapeScroll = 0.0;
        double tapeRowScroll = 0.0;
        double tapeRowHeight = TapeStrip::kRowHDefault;
        bool masterMute = false;
        int tapeSelectedTrack = -1;
        int consoleBank = 0;
        int consoleFocus = -1;
        std::array<int, 4> window { 0, 0, 0, 0 };
        std::array<int, Session::kNumTracks> trackMode {};
        std::array<const ChannelStrip*, Session::kNumTracks> stripOrder {};
        std::string masteringSource;
        std::filesystem::path sessionDir;
        std::filesystem::path midiRecoveryDir;
        bool sessionOnDisk = false;
    };

    MainComponent& owner;
    LaunchState launch;
    // Where a name drag went down, while the button is held.
    std::optional<std::pair<float, float>> heldTapePress;
    // Whether a synthetic peer pointer button is still down.
    bool heldPointerPress = false;
    // The button a compressor editor was last sent through the display server.
    bool faceButtonHeld = false;
    std::vector<std::string> startupErrors;
    std::string startupChoiceMade;
    std::array<std::unique_ptr<ScenarioStripHandle>, Session::kNumTracks> strips;
    std::array<std::unique_ptr<ScenarioAuxLaneHandle>, Session::kNumAuxLanes> lanes;
    std::array<std::shared_ptr<std::vector<std::string>>, Session::kNumTracks> sfzSources;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    std::unique_ptr<a11y::AccessibilityFixture> accessibilityFixture;
   #endif
};

namespace scenario
{
std::vector<int> guiMainWindowBounds (GuiHost& host) { return host.mainWindowBounds(); }
void guiRememberLaunchWindow (GuiHost& host) { host.rememberLaunchWindow(); }
std::vector<std::string> guiLaunchStateDiff (GuiHost& host) { return host.launchStateDiff(); }
void guiResetForScenario (GuiHost& host) { host.resetForScenario(); }
std::vector<std::string> guiNativePanelsClosing (GuiHost& host) { return host.nativePanelsClosing(); }
std::vector<std::string> guiNativePanelsBehind (GuiHost& host) { return host.nativePanelsBehind(); }
const char* guiPendingDim (GuiHost& host)
{
    // A closed menu can leave the console dimmed until its controller's next tick.
    if (host.consoleCover() > 0.0f) return "console cover";
    return DimOverlay::pressJustTaken() ? "dim press" : nullptr;
}
void guiPublishAsAutosave (GuiHost& host) { host.publishAsAutosave(); }
} // namespace scenario

struct MainComponent::GuiRun
{
    std::unique_ptr<scenario::GuiHost> host;
    std::unique_ptr<scenario::SuiteRunner> runner;
};

void MainComponent::GuiRunDeleter::operator() (GuiRun* run) const
{
    delete run;
}

bool scenario::panelInputSeen()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return imgui::DuskPanelWindow::inputSeenForScenario();
   #else
    return true;
   #endif
}

bool scenario::panelsDrawnSince (std::chrono::steady_clock::time_point since)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return imgui::DuskPanelWindow::drawnSinceForScenario (since);
   #else
    (void) since;
    return true;
   #endif
}

void MainComponent::runGuiScenarios (std::string spec)
{
    auto& run = guiRun;
    if (run != nullptr) return;

    // Injected input is dispatched through the window, and on macOS a window that
    // is not the active app's frontmost one has no keyboard focus and loses
    // clicks to whatever covers it.
    if (juce::ComponentPeer* peer = getPeer())
        platform::bringWindowToFront (*peer);

    run.reset (new GuiRun);
    run->host = std::make_unique<ScenarioGuiHost> (*this);
    run->runner = std::make_unique<scenario::SuiteRunner> (
        std::move (spec), *run->host, session, engine,
        [] (int exitCode)
        {
            // Set by the app before the window existed: the runner cannot reach
            // the application object from here without the GUI framework.
            if (auto& exitFn = scenario::guiSuiteExit()) exitFn (exitCode);
        });
    run->runner->start();
}
} // namespace duskstudio
