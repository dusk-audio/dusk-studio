#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include "../foundation/MessageThread.h"
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "../session/AutomationRecorder.h"
#include "../session/Session.h"
#include "DuskComboBox.h"
#include "EmbeddedModal.h"
#include "imgui/DafEditorHost.h"
#include "NativeEditorOwner.h"
#include "../engine/device/ChannelSet.h"

namespace duskstudio
{
namespace imgui { class DuskPanelWindow; class HardwareInsertPanel; }

class AuxLaneStrip;
class AudioEngine;
class ClapPluginEditorComponent;

// AUX return lane. Three-column layout: aux-return strip (name, mute,
// return fader, output meter) on the left, plugin slot in the center,
// send-source panel showing every channel's send-to-this-lane level on
// the right. The plugin editor embeds inline in the center area below
// the slot header (DuskStudioApp forces the main window peer to X11 on
// Linux so OOP plugin X11 sub-windows can reparent into the lane).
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
    std::string autoModeLabelForScenario() const { return autoModeButton.getButtonText().toStdString(); }
    bool faderEnabledForScenario() const { return returnFader.isEnabled(); }
    auto controlPointForScenario (const std::string& control) const
    {
        return (control == "mute" ? muteButton.getBounds()
                : control == "fader" ? returnFader.getBounds()
                : control == "insert" ? slots[0].openOrAddButton.getBounds() : nameLabel.getBounds()).getCentre();
    }
    std::vector<double> returnRangeForScenario() const { return { returnFader.getMinimum(), returnFader.getMaximum() }; }
    bool attachEditorForSlotForScenario (int slotIdx);
    bool captureSourcesForScenario (bool enabled);
    // The strip meter's bounds in the top-level window, as x, y, width, height.
    std::array<int, 4> stripMeterBoundsForScenario() const;
    // Samples the lane's meters and a track's input meter at `db`, drops the
    // meters to silence without a tick, and reports whether the strip meter and
    // that track's Sources row still draw the sample: 1 drawn, 0 not, -1 not
    // laid out to tell. The audio thread may overwrite a meter between the
    // store and the sample, so a caller retries a miss.
    std::array<int, 2> metersDrawSampleForScenario (int track, float db);
    // Screenshot-harness only: sample the meters and Sources rows the timer
    // would, since the harness blocks its ticks.
    void refreshMetersForCapture();
    std::vector<std::string> sourceRowsForScenario() const;
    // The Sources rows as a paint now draws them, without sampling first.
    std::vector<std::string> drawnSourceRowsForScenario();
    // Load a built-in unit the way the picker's row does, and read back what the
    // slot's inline editor is: the unit it was built for, or empty when no
    // editor is up. A built-in that brings its own editor never shares a slot
    // with the parameter-table window, so one string says which of the two the
    // lane is showing and for what.
    bool loadBuiltinForSlotForScenario (int slotIdx, const std::string& unitId);
    std::string builtinEditorUnitForScenario (int slotIdx) const;
    // The slot made a hardware insert, as its menu does, and a control of its inline
    // panel as ChannelStripComponent::hardwareInsertPointForScenario reads one.
    void openHardwareInsertForScenario (int slotIdx) { openHardwareInsertEditor (slotIdx); }
    std::vector<int> hardwareInsertPointForScenario (int slotIdx, const std::string& control) const;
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
    class SendSourcePanel;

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

    void showAutoModeMenu();
    void setAutoMode (AutomationMode m);
    // Shows mode on the label and locks the return fader and mute in READ.
    // The timer calls it too, so a mode set anywhere else (a session load,
    // which does not rebuild the aux lanes) shows up here.
    void applyAutoMode (int mode);
    int appliedAutoMode = -1;
    // Feeds param's WRITE / TOUCH pass while recording is true; the first
    // call with it false splices the pass into the lane.
    void recordAutomation (AutomationParam param, bool recording, float value);
    AutomationPassRecorders passRecorders = makeAutomationPassRecorders();

    // Cue/headphone output-pair picker. Rebuilt from the live device's output
    // channels (so it tracks outputs the user enables in Audio settings).
    void populateOutputPairCombo();

    AuxLane& lane;
    AuxLaneStrip& strip;
    AudioEngine& engine;
    int laneIndex;

    juce::Label   nameLabel;
    juce::Slider  returnFader { juce::Slider::LinearVertical, juce::Slider::TextBoxBelow };
    juce::TextButton muteButton { "M" };
    juce::TextButton autoModeButton { "Off" };
    DuskComboBox  outputPairCombo;

    // Active-output channel mask the combo was last built for; the timer
    // rebuilds it when the device's active-output set changes. A bitmask (not
    // just a set-bit count) so swapping which pair is active - same count,
    // different channels - still triggers a repopulate.
    device::ChannelSet lastOutputChannelMask;
    // Output channel count the combo was last built for. The mask alone can
    // match across two devices (both stereo -> bits 0,1) while the physical
    // output count - which drives how many pairs the menu lists - differs, so
    // a device swap with the same active mask still needs a repopulate.
    int lastOutputChannelCount { -1 };

    // Throttle motor-fader setValue() to changes >0.05 dB so the slider
    // doesn't churn every timer tick when the value is effectively
    // stable. Mirrors the per-channel pattern.
    float displayedLiveReturnLevelDb { 0.0f };

    // Top-level peer the kept-alive plugin editors were built against. A peer
    // change (fullscreen toggle recreates the X11 peer) orphans their embedded
    // windows on the dead peer, so parentHierarchyChanged tears them down to
    // force a rebuild rather than the cheap same-peer keep-alive remap.
    juce::ComponentPeer* lastSeenPeer = nullptr;

    // Repainted by timer for the return-fader meter bar.
    class StripMeter;
    std::unique_ptr<StripMeter> stripMeter;

    std::unique_ptr<SendSourcePanel> sendPanel;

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
