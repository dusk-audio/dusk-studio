#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include "../foundation/MessageThread.h"
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "../session/AutomationRecorder.h"
#include "../session/Session.h"
#include "EmbeddedModal.h"
#include "imgui/DafEditorHost.h"
#include "NativeEditorOwner.h"

namespace duskstudio
{
namespace imgui { class DuskPanelWindow; class HardwareInsertPanel; }
namespace console
{
class AuxReturnView;
class AuxSourcesView;
namespace auxlane { class ReturnController; class SourcesModel; }
}

class AuxLaneStrip;
class AudioEngine;
class ClapPluginEditorComponent;

// AUX return lane. Three-column layout: the return strip (name, mute, return
// fader, output meter) on the left and the Sources panel, every channel's send to
// this lane, on the right, both native columns; the plugin slot in the center.
// The plugin editor embeds inline in the center area below the slot header
// (DuskStudioApp forces the main window peer to X11 on Linux so OOP plugin X11
// sub-windows can reparent into the lane).
class AuxLaneComponent final : public juce::Component, private dusk::Timer
{
public:
    AuxLaneComponent (AuxLane& laneRef, AuxLaneStrip& strip, int laneIndex,
                       AudioEngine& engineRef);
    ~AuxLaneComponent() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    // Shutdown: tear down this lane's native editors (CLAP, LV2, VST3, AU) now, while
    // the main peer + message loop are alive. CLAP/LV2 leak their plugin UIs (a
    // foreign toolkit's destructor can hang on the way out) and every kind closes
    // its own X11 Display, which hangs if deferred to the destructor cascade. See
    // MainComponent::beginSafeShutdown phase 4.
    void dropAllNativeEditors (NativeEditorTeardown teardown);

    void childBoundsChanged (juce::Component* child) override;
    void mouseDown (const juce::MouseEvent&) override;
    void visibilityChanged() override;
    void parentHierarchyChanged() override;

    // Stage switches flip AuxView's OWN visible flag; the lanes' flags don't
    // change, so their visibilityChanged never fires. AuxView forwards its
    // change here so the active lane (re)builds its inline editors on first
    // show and hides them when the stage goes away.
    void refreshEditorsForShowState();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    bool offerPanelKey (const std::string& description, std::uint32_t character, int keyCode);
   #endif

    // Scenario-harness only: rebuild the lane's slot row, unload a slot the way
    // its remove button does, embed a loaded slot's editor, and load a native
    // CLAP without the picker; the bool returns say
    // whether the thing is there afterwards. std types, not JUCE ones, so
    // JUCE-free scenario code can call them.
    void rebuildSlotsForScenario();
    void unloadSlotForScenario (int slotIdx) { unloadSlot (slotIdx); }
    void refreshSlotForScenario (int slotIdx);
    std::string slotLabelForScenario (int slotIdx) const;
    // The mode label and whether the return fader takes input.
    std::string autoModeLabelForScenario() const;
    bool faderEnabledForScenario() const;
    // The centre of the slot's header button, in the lane.
    juce::Point<int> insertPointForScenario() const { return slots[0].openOrAddButton.getBounds().getCentre(); }
    std::vector<double> returnRangeForScenario() const;
    // The log tags of the return strip's and the Sources panel's native windows.
    std::string returnPanelTag() const;
    std::string sourcesPanelTag() const;
    // A return strip control's value text and help, by its accessible title, and a
    // value set on it as assistive technology sets one. Nothing while the lane is hidden.
    std::optional<std::string> accessibleControlForScenario (const std::string& title, std::string& help) const;
    bool setAccessibleValueForScenario (const std::string& title, const std::string& value);
    bool attachEditorForSlotForScenario (int slotIdx);
    bool captureSourcesForScenario (bool enabled);
    // The strip meter's bounds in the top-level window, as x, y, width, height.
    std::array<int, 4> stripMeterBoundsForScenario() const;
    // Whether the last frame lit the strip meter and that track's Sources row: 1 lit,
    // 0 dark, -1 when a column is not up or its meter not laid out.
    std::array<int, 2> metersDrawnForScenario (int track) const;
    // Screenshot-harness only: sample the meters and Sources rows the columns
    // would before their next frame.
    void refreshMetersForCapture();
    // Screenshot-harness only: asks each native column for its next frame as a file in
    // `dir`, and says where in the lane it goes, as x, y, width and height. A column
    // whose window is not open keeps its entry, so the figure reads incomplete.
    struct ColumnCapture
    {
        std::array<int, 4> bounds;
        std::filesystem::path file;
    };
    std::vector<ColumnCapture> captureColumnsForCapture (const std::filesystem::path& dir);
    bool columnsOpenForCapture() const;
    std::vector<std::string> sourceRowsForScenario() const;
    // Load a built-in unit the way the picker's row does, and read back what the
    // slot's inline editor is: the unit it was built for, or empty when no
    // editor is up. A built-in that brings its own editor never shares a slot
    // with the parameter-table window, so one string says which of the two the
    // lane is showing and for what.
    bool loadBuiltinForSlotForScenario (int slotIdx, const std::string& unitId);
    std::string builtinEditorUnitForScenario (int slotIdx) const;
    // Where the slot's own plug-in editor sits, x, y, width, height, in its native
    // parent's pixels, the main window's at a display scale of 1; empty while none is up.
    std::vector<int> builtinEditorBoundsForScenario (int slotIdx) const;
    // The slot made a hardware insert, as its menu does, and a control of its inline
    // panel as ChannelStripComponent::hardwareInsertPointForScenario reads one.
    void openHardwareInsertForScenario (int slotIdx) { openHardwareInsertEditor (slotIdx); }
    std::vector<int> hardwareInsertPointForScenario (int slotIdx, const std::string& control) const;
    // A return strip control in the window, as AuxLaneHandle::returnPoint reads one.
    std::vector<int> returnPointForScenario (const std::string& control) const;
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    bool loadNativeClapForSlotForScenario (int slotIdx,
                                           const std::filesystem::path& clapFile,
                                           const std::string& pluginId = {});
#endif

    static constexpr int kStripWidth      = 150;
    static constexpr int kSendPanelWidth  = 280;
    static constexpr int kColumnGap       = 8;
    static constexpr int kSlotHeaderH     = 24;

private:
    void timerCallback() override;

    void syncShownView();
    void rebuildSlots (int requestedEditor = -1);
    bool usesForeignEditorWindow() const;
    void openPickerForSlot (int slotIdx);
    void openHardwareInsertEditor (int slotIdx);
    void unloadSlot (int slotIdx);
    void refreshSlotControls (int slotIdx);
    void attachEditorForSlot (int slotIdx);
    void detachEditorForSlot (int slotIdx);
    void attachHardwareInsertForSlot (int slotIdx);
    void detachHardwareInsertForSlot (int slotIdx);
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    void loadNativeClapForSlot (int slotIdx, const juce::File& clapFile,
                                const juce::String& pluginId = {});   // Linux-only
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    void loadNativeLv2ForSlot (int slotIdx, const juce::File& bundleDir,
                               const juce::String& pluginId = {});   // Linux-only
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    void loadNativeVst3ForSlot (int slotIdx, const juce::File& vst3File,
                                const juce::String& pluginId = {});   // Linux-only
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    void loadNativeAuForSlot (int slotIdx, const juce::String& componentId);
#endif
    void loadBuiltinForSlot (int slotIdx, const std::string& unitId);
    // A built-in unit's controls fill the editor area as a framework child placed on
    // the slot's proxy. Opening, moving and closing it is coalesced onto the next
    // message-loop tick: the proxy's visibility change that asks for it arrives from
    // inside an EmbeddedModal teardown, which is no place to build a GL context.
    void scheduleBuiltinViewSync();
    void applyBuiltinViewSync();
    bool builtinViewNeedsSync (int slotIdx) const;
#if DUSKSTUDIO_HAS_NATIVE_UI
    // Where a slot's plug-in editor belongs: its own size, centred in the lane's
    // editor area and scaled down when the lane is smaller than it.
    imgui::DafEditorHost::Geometry builtinEditorGeometry (int slotIdx) const;
    void openBuiltinEditorHostForSlot (int slotIdx, std::uintptr_t parentHandle,
                                       const std::string& unitId);
    // The editor goes now, not on a later pump tick. Registered with the slot,
    // which runs it while the unit the editor holds is still alive.
    void dropBuiltinEditorForSlot (int slotIdx);
#endif
#if DUSKSTUDIO_HAS_NATIVE_UI
    bool builtinSyncPending = false;
#endif
    // Stubbed (no-op body) off Linux so the many callers don't each need a guard.
    void detachClapEditorForSlot (int slotIdx);
    void detachLv2EditorForSlot (int slotIdx);
    void detachVst3EditorForSlot (int slotIdx);
    void detachAuEditorForSlot (int slotIdx);
    // Reap any native editor on this slot that already abandoned its instance on
    // its own pump tick. Polled from timerCallback and rebuildSlots.
    void syncNativeEditorOwnersForSlot (int slotIdx);
    void hideEditorsKeepingAlive();
    void layoutEditorForSlot (int slotIdx);
    void scheduleEditorRefits (int slotIdx);

    juce::Rectangle<int> getStripArea() const noexcept;
    juce::Rectangle<int> getCenterArea() const noexcept;
    juce::Rectangle<int> getSendPanelArea() const noexcept;

    // The columns are native children, so they go while the lane is hidden and are
    // built again when it shows; their models stay.
    void attachColumns();
    void detachColumns();
    // Feeds param's WRITE / TOUCH pass while recording is true; the first
    // call with it false splices the pass into the lane.
    void recordAutomation (AutomationParam param, bool recording, float value);
    AutomationPassRecorders passRecorders = makeAutomationPassRecorders();

    AuxLane& lane;
    AuxLaneStrip& strip;
    AudioEngine& engine;
    int laneIndex;

    std::shared_ptr<console::auxlane::ReturnController> returnController;
    std::shared_ptr<console::auxlane::SourcesModel> sourcesModel;
#if DUSKSTUDIO_HAS_NATIVE_UI
    std::unique_ptr<NativeDialogBody> returnBody, sourcesBody;
    console::AuxReturnView* returnView = nullptr;
    console::AuxSourcesView* sourcesView = nullptr;
#endif
    // What the columns' models call back into: they can outlive the lane in a menu.
    std::shared_ptr<bool> alive = std::make_shared<bool> (true);

    // Top-level peer the kept-alive plugin editors were built against. A peer
    // change (fullscreen toggle recreates the X11 peer) orphans their embedded
    // windows on the dead peer, so parentHierarchyChanged tears them down to
    // force a rebuild rather than the cheap same-peer keep-alive remap.
    juce::ComponentPeer* lastSeenPeer = nullptr;

    struct SlotUI
    {
        juce::TextButton openOrAddButton;
        juce::TextButton bypassButton;
        juce::TextButton removeButton;

        EmbeddedModal editorModal;
        bool editorIsCustom = false;

        // Exactly one of these is attached at a time, gated by
        // strip.insertMode[i]:
        //   kInsertPlugin   -> `editor` (plugin's AudioProcessorEditor)
        //   kInsertHardware -> `hwInsertBody`, the hardware insert panel's native child
        std::unique_ptr<juce::AudioProcessorEditor> editor;
#if DUSKSTUDIO_HAS_NATIVE_UI
        std::unique_ptr<NativeDialogBody> hwInsertBody;
        std::shared_ptr<imgui::HardwareInsertPanel> hwInsertPanel;
#endif
        // Native CLAP editor (when strip.isNativeClapLoaded(i)); shares the lane's
        // NativeClapSlot instance. Mutually exclusive with `editor` above. Linux-only.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        std::unique_ptr<ClapPluginEditorComponent>  clapEditor;
#endif
        // Native LV2 (suil) editor - same contract as clapEditor.
#if DUSKSTUDIO_HAS_NATIVE_LV2
        std::unique_ptr<class Lv2PluginEditorComponent> lv2Editor;
#endif
        // Native VST3 (IPlugView) editor - same contract as clapEditor.
#if DUSKSTUDIO_HAS_NATIVE_VST3
        std::unique_ptr<class Vst3PluginEditorComponent> vst3Editor;
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        std::unique_ptr<class AuPluginEditorComponent> auEditor;
#endif
        // The built-in unit's inline view. `builtinViewUnit` is the unit the open view
        // was built for, or the last one it failed to open for, and `builtinViewParent`
        // the native handle it embeds in: either changing under an open view means a
        // new one.
#if DUSKSTUDIO_HAS_NATIVE_UI
        NativePanelProxy builtinProxy;
        std::unique_ptr<imgui::DuskPanelWindow> builtinWindow;
        // A unit that is one of Dusk's own DAF plug-ins shows the plug-in's own
        // editor here instead of the panel window above.
        std::unique_ptr<imgui::DafEditorHost> builtinEditorHost;
        // The teardown the slot runs before it frees the unit the editor above
        // draws. The lane holds the only owning reference, so a lane that has
        // gone leaves the slot nothing to call.
        std::shared_ptr<std::function<void()>> builtinEditorRelease;
        std::string builtinViewUnit;
        std::uintptr_t builtinViewParent = 0;
        bool builtinCloseRequested = false;
        std::string builtinViewFailure;
#endif
        juce::String displayedName;
    };
    std::array<SlotUI, AuxLaneParams::kMaxLanePlugins> slots;
};
} // namespace duskstudio
