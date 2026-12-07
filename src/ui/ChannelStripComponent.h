#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <cstdint>
#include <functional>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "EmbeddedModal.h"
#include "NativeEditorOwner.h"
#include "console/InsertHosting.h"
#include "../session/Session.h"
#include "../foundation/MessageThread.h"

namespace duskstudio
{
class AudioEngine;

namespace imgui { class HardwareInsertPanel; }
namespace freeze { class Controller; }

// One per track, invisible: what the native console's strip still borrows from the
// shell. It holds the insert slot's loaders and plug-in editors, the hardware insert
// panel and freeze.
class ChannelStripComponent final : public juce::Component,
                                       public console::InsertHosting,
                                       private dusk::Timer
{
public:
    ChannelStripComponent (int trackIndex, Track& trackRef, Session& sessionRef,
                            class PluginSlot& slotRef, AudioEngine& engineRef);
    ~ChannelStripComponent() override;

    // Screenshot-harness only: re-read the insert slot's state (the 30 Hz timer
    // doesn't fire during the harness's synchronous settle()). Used after
    // PluginSlot::setOfflineForCapture.
    void refreshInsertButtonForCapture() override;

    // Scenario-harness only: drive the insert's plugin editor without a mouse.
    // The open call reports whether an editor is actually up afterwards.
    bool openPluginEditorForScenario() override;
    void closePluginEditorForScenario() override;
    bool hasOpenPluginEditorForScenario() const noexcept override;
    // The open CLAP editor is a container the plug-in never put a window in.
    bool pluginWindowMissingForScenario() const noexcept override;
    // Linux sandboxed editors: the window the child reported for the latest
    // open, and whether the X server holds it inside the open editor's window.
    std::uint64_t remoteEditorReportedWindowForScenario() const noexcept override;
    bool remoteEditorWindowEmbeddedForScenario() const override;
    void loadBuiltinForScenario (const std::string& id) override { loadBuiltinForChannel (id); }
    // The hardware insert panel, opened as the slot's menu opens it, and a control in
    // it ("title", "focus" or a hwinsert::controlName) in the main window's coordinates.
    bool openHardwareInsertForScenario() override;
    bool hardwareInsertOpenForScenario() const override { return hardwareInsertModal.isOpen(); }
    std::vector<int> hardwareInsertPointForScenario (const std::string& control) const override;
    // A part of the open freeze panel (freeze::controlNamed, or "focus" for the button
    // while the focus ring is on it) in the main window's coordinates; empty when not showing.
    std::vector<int> freezePointForScenario (const std::string& control) const override;
    // The panel over the strip for a figure, without putting the slot in hardware mode.
    bool openHardwareInsertForCapture() override;
    bool captureHardwareInsert (const std::string& capturePath) override;
    void closeHardwareInsertForCapture() override;
    std::string insertLabelForScenario() const override { return lastSlotName.toStdString(); }
    const PluginSlot* pluginSlotForScenario() const noexcept override { return &pluginSlot; }

    void parentHierarchyChanged() override;

    void dropPluginEditor (NativeEditorTeardown teardown) override;
    std::unique_ptr<imgui::DuskPanelView> makeSfzLibraryView() override;
    void setSfzSourceOpenForScenario (std::function<void (std::string)> callback) override
    { sfzSourceOpenForScenario = std::move (callback); }
    void closeEditorsForTrackMove() override;
    void refreshInsert() override { refreshPluginSlotButton(); }
    console::StripResidue residue() const override;
    void pressInsert() override;
    bool toggleInsertBypass() override;
    void runInsertItem (int item) override;
    void unloadInsert() override { unloadPluginSlot(); }
    void pressPrint() override;

private:
    void timerCallback() override;

    int trackIndex;
    Track& track;
    Session& session;
    class PluginSlot& pluginSlot;
    AudioEngine& engine;

    // What the native strip's insert slot reads.
    juce::String lastSlotName;
    bool insertSlotOccupied() const;
    // The hardware insert is on but patched to nothing.
    bool hardwareInsertUnrouted() const;

    // FREEZE renders the track to audio and bypasses the instrument (or unfreezes).
    void handleFreezeClick();
    void openPluginPicker();
    void unloadPluginSlot();
    void removeHardwareInsert();

    // Flips insertMode to Hardware and shows the hardware insert panel.
    void openHardwareInsertEditor();
    void showHardwareInsertPanel();
    void closeHardwareInsertPanel();
    EmbeddedModal hardwareInsertModal { EmbeddedModal::SafeAcrossTrackMove {} };
    std::shared_ptr<imgui::HardwareInsertPanel> hardwareInsertPanel;
    std::optional<bool> hardwareInsertEnabledBeforeCapture;
    void showFreezePanel();
    void pressFreezeButton();
    void closeFreezePanel();
    EmbeddedModal freezeModal;
    std::weak_ptr<freeze::Controller> freezeRun;

    void togglePluginEditor();
    void openPluginEditor();
    void closePluginEditor();
    EmbeddedModal pluginEditorModal { EmbeddedModal::SafeAcrossTrackMove {} };
    std::unique_ptr<juce::AudioProcessorEditor> pluginEditor;
    juce::AudioProcessor* pluginEditorOwner = nullptr;
    bool pluginEditorIsCustom = false;

    // The peer the open editor was attached under. A new peer (fullscreen toggle,
    // a window manager recreating the window) makes the editor reattach.
    std::uint32_t lastSeenPeerId = 0;
    bool nativeEditorReopenPending = false;

#if DUSKSTUDIO_HAS_NATIVE_CLAP
    std::unique_ptr<class ClapPluginEditorComponent> clapEditor;
    bool loadNativeClapForChannel (const juce::File& clapFile, const juce::String& pluginId = {});
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    std::unique_ptr<class Lv2PluginEditorComponent> lv2Editor;
    bool loadNativeLv2ForChannel (const juce::File& bundleDir, const juce::String& pluginId = {});
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    std::unique_ptr<class Vst3PluginEditorComponent> vst3Editor;
    bool loadNativeVst3ForChannel (const juce::File& vst3File, const juce::String& pluginId = {});
#endif
    void syncNativeEditorOwners();
    void refreshPluginSlotButton();
#if DUSKSTUDIO_HAS_NATIVE_AU
    std::unique_ptr<class AuPluginEditorComponent> auEditor;
    bool loadNativeAuForChannel (const juce::String& componentId);
#endif
    bool loadBuiltinForChannel (const std::string& unitId);
    void openEditorForPick();
    // An instrument just loaded: the track takes the instrument's defaults.
    void instrumentLoaded() { if (hooks.instrumentLoaded) hooks.instrumentLoaded (trackIndex); }
#if DUSKSTUDIO_HAS_MULTISAMPLE
    std::unique_ptr<class DuskMultisampleEditor> multisampleEditor;
    class DuskMultisampleProcessor* multisampleEditorOwner = nullptr;
    std::shared_ptr<std::function<void()>> multisampleEditorRelease;
    void dropMultisampleEditor();
    void syncMultisampleEditorOwner();
    bool loadNativeMultisampleForChannel (const std::filesystem::path& soundfont,
                                          std::optional<sfz::ManagedSfzLocator> locator = {},
                                          bool openEditor = false);
    void drainMultisampleLoads();
#endif

   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    std::unique_ptr<juce::XEmbedComponent> remoteEditorEmbed;
    std::uint64_t remoteEditorWindowId = 0;
    std::uint64_t remoteEditorReportedWindowId = 0;
    void resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    std::unique_ptr<juce::Component> remoteForeignEmbed;
   #endif

    bool isPluginEditorOpen() const noexcept;

    // The built-in unit's editor and the SFZ Manager are the console's; these ask it.
    void openBuiltinEditorPopup();
    void closeBuiltinEditorPopup();
    bool isBuiltinEditorOpen() const noexcept;
    void openSfzLibrary();
    void closeSfzLibrary();
    bool isSfzLibraryOpen() const noexcept;
    std::function<void (std::string)> sfzSourceOpenForScenario;
};
} // namespace duskstudio
