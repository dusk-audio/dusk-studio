#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <chrono>
#include <functional>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "CompMeterStrip.h"
#include "SplitModuleButton.h"
#include "EmbeddedModal.h"
#include "imgui/CompEditorHost.h"
#include "IoConfigModel.h"
#include "NativeEditorOwner.h"
#include "LevelMeterDraw.h"
#include "ChannelEqResponse.h"
#include "RepaintGate.h"
#include "console/InsertHosting.h"
#include "../session/Session.h"
#include "../foundation/MessageThread.h"

namespace duskstudio
{
class AudioEngine;

namespace imgui { class DuskPanelWindow; class HardwareInsertPanel; }
namespace builtin { struct ChannelEqEditorView; }
namespace freeze { class Controller; }
namespace console
{
class ConsoleModel;
class ConsoleController;
enum class Gesture;
}

class ChannelStripComponent final : public juce::Component,
                                       public console::InsertHosting,
                                       private dusk::Timer
{
public:
    using StripSafePointer = juce::Component::SafePointer<ChannelStripComponent>;
    // The console's controller samples what the strip shows into consoleModel,
    // and stores and records what the strip's fader, pan, sends, mute and solo
    // change.
    ChannelStripComponent (int trackIndex, Track& trackRef, Session& sessionRef,
                            class PluginSlot& slotRef, AudioEngine& engineRef,
                            const console::ConsoleModel& consoleModel,
                            console::ConsoleController& consoleController);
    ~ChannelStripComponent() override;

    // Screenshot-harness only: re-read the insert slot's state into its button
    // (the 30 Hz timer that normally does this doesn't fire during the
    // harness's synchronous settle()). Used after PluginSlot::setOfflineForCapture.
    void refreshInsertButtonForCapture() override;

    // Screenshot-harness only: apply the current meter atoms and tracking
    // toggles synchronously because the harness blocks normal timer delivery.
    void refreshMetersForCapture();

    void openEqEditorForCapture();
    void captureEqEditor (const std::string& capturePath);
    // Opening toggles, as the EQ label does.
    void openEqEditorPopup();
    bool isEqEditorOpen() const noexcept;
    void closeEqEditor();

    // Screenshot-harness only: the compressor editor is Multi-Comp 2's own window,
    // which createComponentSnapshot cannot reach, so it is read back once drawn.
    void openCompEditorForCapture();
    bool compEditorDrawnForCapture() const noexcept;
    void captureCompEditor (const std::string& capturePath);
    void closeCompEditorForCapture();

    // Screenshot and scenario harness only: put the track in the given mode (0=mono,
    // 1=stereo, 2=MIDI) as a pick from the dialog would, then open the input
    // settings. False when the native dialog is not up. Pair with
    // closeIoConfigPopupForCapture().
    bool openIoConfigPopupForCapture (int mode) override;
    // Writes the open dialog's next frame to a PPM. False when it is not open.
    bool captureIoConfigPopup (const std::string& capturePath);
    void closeIoConfigPopupForCapture() override;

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
    // Click MUTE / SOLO as the mouse would; the click lands on a later tick.
    void clickMuteForScenario();
    void clickSoloForScenario();
    bool clickArmForScenario()
    {
        if (! armButton.isShowing()) return false;
        armButton.triggerClick();
        return true;
    }
    bool armLitForScenario() const { return armButton.getToggleState(); }
    // The lamp the input settings draw in MIDI mode, and whether it is lit.
    bool midiActivityVisibleForScenario() const override;
    bool midiActivityLitForScenario() const override { return midiActivityFired; }
    bool meterTimerRunningForScenario() const { return compMeter != nullptr && compMeter->timerRunningForScenario(); }
    bool inputSettingsOpenForScenario() const override { return ioConfigModal.isOpen(); }
    void loadBuiltinForScenario (const std::string& id) override { loadBuiltinForChannel (id); }
    void clickMonitorForScenario() { monitorButton.triggerClick(); }
    std::string ioSummaryForScenario() const override { return ioSummary(); }
    bool instrumentControlsMatchForScenario (int input, bool monitor) const
    {
        return shownTrackMode == (int) Track::Mode::Midi
            && track.midiInputIndex.load (std::memory_order_relaxed) == input
            && ioConfigButton.getButtonText().toStdString() == ioSummary()
            && monitorButton.getToggleState() == monitor;
    }
    bool modeControlsMatchForScenario (int mode) const
    {
        return shownTrackMode == mode && ioConfigButton.isVisible() == ! mixingMode
            && ioConfigButton.getButtonText().toStdString() == ioSummary();
    }
    // Sets the mode as a pick from the input settings does, refusals included.
    void chooseTrackModeForScenario (int mode) override { chooseTrackMode (mode); }
    // Scenario-harness only: the mode label and whether the fader takes input.
    std::string autoModeLabelForScenario() const { return autoModeButton.getButtonText().toStdString(); }
    auto faderPointForScenario (bool readout) const { return (readout ? faderValueLabel.getBounds() : faderSlider.getBounds()).getCentre(); }
    bool faderEditingForScenario() const { return faderValueLabel.isBeingEdited(); }
    double faderValueForScenario() const { return faderSlider.getValue(); }
    auto* moduleButtonForScenario (int module)
    {
        return module == 0 ? (eqCompactButton.isVisible() ? &eqCompactButton : eqHeaderBtn.get())
             : module == 1 ? (compactMode ? &compCompactButton : compModeButton.get())
             : compactMode ? &auxCompactButton : nullptr;
    }
    std::string auxSendLabelForScenario (int send) const
    {
        return send >= 0 && send < (int) auxKnobLabels.size() ? auxKnobLabels[(size_t) send].getText().toStdString()
                                                              : std::string {};
    }
    bool moduleEditorOpenForScenario (int module) const;
    std::string compLabelForScenario() const
    {
        const auto* header = compactMode ? &compCompactButton : compModeButton.get();
        return header != nullptr ? header->displayedLabel().toStdString() : std::string {};
    }
    // The strip name the open EQ editor is titled with, empty when it is not
    // up. The comp editor is Multi-Comp 2's own and carries no title of ours.
    std::string moduleEditorTitleForScenario (int module) const;
    bool eqEditorDrawnForScenario() const noexcept;
    bool editEqEditorForScenario (std::string_view symbol, float value);
    std::optional<float> eqEditorValueForScenario (std::string_view symbol) const noexcept;
    void closeModuleEditorsForScenario();
    // A key into the open built-in unit editor, as its child would take it with
    // the keyboard.
    bool inputPanelForScenario (const std::string& input);
    bool meterClipForScenario();
    // The text the high- or low-pass knob shows.
    std::string filterTextForScenario (bool highPass);
    // The input meter's bounds in the top-level window, as x, y, width, height.
    std::array<int, 4> inputMeterBoundsForScenario() const;
    // A press on a row of the open input settings, through the native view.
    bool clickIoFieldForScenario (ioconfig::Field field) override;
    std::string ioFieldTextForScenario (ioconfig::Field field) const override { return ioFieldText (field); }
    // Where a press lands, x then y in the top-level window's pixels: "button" is the
    // I/O button, "title" the open input settings' title at its left end, clear of a
    // list, and a row's control name the middle of its box. Empty when not showing.
    std::vector<int> ioPointForScenario (const std::string& control) const override;
    // The hardware insert panel, opened as the slot's menu opens it, and a control in
    // it ("title", "focus" or a hwinsert::controlName) in the main window's coordinates.
    bool openHardwareInsertForScenario() override;
    bool hardwareInsertOpenForScenario() const override { return hardwareInsertModal.isOpen(); }
    std::vector<int> hardwareInsertPointForScenario (const std::string& control) const override;
    // A part of the open freeze panel (freeze::controlNamed, or "focus" for the button
    // while the focus ring is on it) in the main window's coordinates; empty when not showing.
    std::vector<int> freezePointForScenario (const std::string& control) const override;
    // The panel over the strip for a figure, without putting the slot in hardware mode.
    bool openHardwareInsertForCapture();
    bool captureHardwareInsert (const std::string& capturePath);
    void closeHardwareInsertForCapture();
    void clickAutoModeForScenario() { autoModeButton.triggerClick(); }
    bool faderEnabledForScenario() const { return faderSlider.isEnabled(); }
    auto insertPointForScenario() const { return pluginSlotButton.getBounds().getCentre(); }
    auto namePointForScenario() const { return nameLabel.getBounds().getCentre(); }
    auto printPointForScenario() const { return printButton.getBounds().getCentre(); }
    auto eqPreviewPointForScenario() const noexcept
    {
        return timelineExpanded && eqBandArea.isEmpty() && ! eqGraphArea.isEmpty()
            ? std::optional { eqGraphArea.getCentre() } : std::nullopt;
    }
    auto eqActionPointForScenario (std::size_t band, bool shape) const noexcept
    {
        const auto bounds = shape ? eqShapeCells[band] : eqRows[band].rowLabel.getBounds();
        return ! eqBandArea.isEmpty() && ! bounds.isEmpty() && (shape || compactMode)
            ? std::optional { bounds.getCentre() } : std::nullopt;
    }
    std::string insertLabelForScenario() const override { return pluginSlotButton.getButtonText().toStdString(); }
    std::string inputTextForScenario() const override { return ioFieldText (ioconfig::Field::input); }
    const class PluginSlot* pluginSlotForScenario() const noexcept { return &pluginSlot; }
    bool builtinPointerForScenario (const std::string& control, float position, bool pressed);
    void closeBuiltinForScenario() { closeBuiltinEditorPopup(); }
    bool hasOpenBuiltinEditorForScenario() const noexcept { return isBuiltinEditorOpen(); }
   #if defined (_WIN32) && DUSKSTUDIO_HAS_NATIVE_UI
    const auto* builtinPanelForScenario() const noexcept { return builtinEditorWindow.get(); }
    const auto* builtinPluginEditorForScenario() const noexcept { return builtinPluginEditor.get(); }
    bool builtinEditorDisposedForScenario() const noexcept
    { return ! isBuiltinEditorOpen() && builtinEditorDim == nullptr; }
   #endif

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent& e) override;
    void parentHierarchyChanged() override;
    void visibilityChanged() override;
    // A bank flip changes the strip's own visible flag, a stage switch only the
    // console's, so ConsoleView passes its changes on here.
    void refreshForShowState();

    // Wired to TapeStrip selection so A/S/X target the just-touched strip
    // even when no region was clicked.
    std::function<void (int trackIndex)> onTrackFocusRequested;

    // Hides inline EQ + COMP, swaps in popup-launcher buttons. Used
    // when TIMELINE expands so fader / bus / meters / M-S-Ø stay
    // visible.
    void setCompactMode (bool compact, bool timelineShown = false);
    bool isCompactMode() const noexcept { return compactMode; }
    bool grMeterShownForScenario() const
    {
        return compMeter != nullptr && compMeter->isVisible() && ! compMeter->getBounds().isEmpty()
            && compMeter->handleShownForScenario();
    }
    // Where a press reaches a compressor control on the face, in this strip's
    // coordinates: "handle", the meter strip's threshold handle, or the
    // parameter symbol of a knob or of LIMIT. Empty while it is not showing.
    auto compControlAreaForScenario (const std::string& control) const
    {
        const std::pair<const Component*, CompParamId> controls[] {
            { &optoGainKnob, CompParamId::OptoGain },     { &optoLimitButton, CompParamId::OptoLimit },
            { &fetRatioKnob, CompParamId::FetRatio },     { &fetAttackKnob, CompParamId::FetAttack },
            { &fetReleaseKnob, CompParamId::FetRelease }, { &fetOutputKnob, CompParamId::FetOutput },
            { &vcaRatioKnob, CompParamId::VcaCompression }, { &vcaOutputKnob, CompParamId::VcaOutput },
        };
        const Component* found = control == "handle" ? compMeter.get() : nullptr;
        for (const auto& [component, id] : controls)
            if (control == compParamSpec (id).symbol) found = component;
        return found != nullptr && found->isShowing() ? getLocalArea (found, found->getLocalBounds())
                                                      : decltype (getLocalBounds()) {};
    }

    // Swaps the input/IN/ARM/PRINT row at the top for 4 AUX send knobs.
    void setMixingMode (bool mixing);
    bool isMixingMode() const noexcept { return mixingMode; }

    bool groupChipViewForScenario (std::string& text, int& master, bool& filled);
    bool stageControlsMatchForScenario (bool mixing) const
    {
        if (! isShowing() || mixingMode != mixing) return false;
        if (ioConfigButton.isShowing() != ! mixing
            || monitorButton.isShowing() != ! mixing || armButton.isShowing() != ! mixing
            || printButton.isShowing() != ! mixing) return false;
        if (compactMode) return auxCompactButton.isShowing();
        for (const auto& knob : auxKnobs)
            if (knob == nullptr || ! knob->isShowing()) return false;
        return true;
    }


private:
    void timerCallback() override;
    void syncShownView();
    void refreshShownView();
    void forgetPaintedMeter();
    // Re-finds each MIDI port the track names by identifier in the engine's current
    // lists, after a hot-plug or a session load.
    void resolveMidiPorts();

    // Lowest track index sharing this strip's fader group (the group
    // "master" per DP-24 - it gets the filled chip), or -1 if ungrouped.
    int groupMasterIndex() const noexcept;
    std::string groupChipText() const;

    int trackIndex;
    Track& track;
    Session& session;
    class PluginSlot& pluginSlot;
    AudioEngine& engine;
    const console::ConsoleModel& consoleModel;
    console::ConsoleController& consoleController;
    void submitControl (AutomationParam control, console::Gesture gesture, float amount = 0.0f);
    std::array<std::uint32_t, ChannelStripParams::kNumBuses> lastBusColours {};
    // The input meter draws only what the timer sampled into these, so its
    // repaint gate keys on exactly what paint() shows.
    LevelBallistics inputL, inputR;
    std::chrono::steady_clock::time_point meterClipUntil {};
    bool meterStereo = false, meterClipLit = false;
    float inputMeterFrac (float db) const;
    LevelBarDraw inputBarFor (const LevelBallistics& level, float span) const;
    LevelBarGate meterGateL, meterGateR;
    PaintedValue meterModeGate, paintedPeakColour;
    PeakReadout peakReadout;

    // The filter and band frequency text reads these samples rather than the
    // atoms, so the text always matches the sample its change test took.
    struct ShownFilter
    {
        bool enabled = false;
        float held = 0.0f;
        PaintedValue key;
    };
    ShownFilter shownHpf, shownLpf;
    static bool sampleFilter (ShownFilter& shown, const std::atomic<bool>& enabled,
                              const std::atomic<float>& held);

    juce::Label nameLabel;

    // Right-click context menu - used to be only via strip-body
    // right-click (undiscoverable).
    struct PluginSlotButton final : public juce::TextButton
    {
        using juce::TextButton::TextButton;
        std::function<void(const juce::MouseEvent&)> onRightClick;
        void mouseDown (const juce::MouseEvent& e) override
        {
            if (e.mods.isPopupMenu() && onRightClick)
            {
                onRightClick (e);
                return;   // skip base - don't want a stuck "down" state.
            }
            juce::TextButton::mouseDown (e);
        }
    };
    PluginSlotButton pluginSlotButton { "+ Plugin" };
    juce::String     lastSlotName;
    // Bypass LED overlaid on the insert button's left edge - same
    // grammar as the EQ / COMP header LEDs. Green = insert engaged.
    std::unique_ptr<class CompBypassLed> insertBypassLed;
    bool insertSlotOccupied() const;
    // A hardware insert with no output and no input channel: it passes nothing.
    bool hardwareInsertUnrouted() const;

    juce::Rectangle<int> eqArea, eqModeArea, eqGraphArea, eqBandArea, eqFilterArea, compArea;
    ChannelEqResponse eqResponse;
    bool showEqGraph = false;
    bool timelineExpanded = false;
    bool timelineEqControlsExpanded = false;
    std::size_t compactEqBand = 3; // LF, the leftmost band
    std::array<decltype (eqArea), 3> eqLegends;
    std::array<decltype (eqArea), 4> eqShapeCells;
    std::array<int, 2> shownEqShapes { -1, -1 };
    int eqShape (bool high) const;
    void toggleEqShape (bool high);
    void selectEqBand (std::size_t band);

    juce::Slider hpfKnob   { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    juce::Slider lpfKnob   { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    SplitModuleButton::ButtonHitTarget hpfSwitch { "HP" }, lpfSwitch { "LP" };
    SplitModuleTextButtonBase eqDigitalButton { "Digital" }, eqETypeButton { "E-Type" },
                              eqGTypeButton { "G-Type" },
                              eqGraphButton { "+" };

    // Split header: left status light toggles bypass, right label opens the
    // editor, and right-click anywhere opens the section menu.
    std::unique_ptr<SplitModuleButton> eqHeaderBtn;
    struct BandRow
    {
        std::unique_ptr<juce::Slider> gain;
        std::unique_ptr<juce::Slider> freq;
        // populated only for mid (HM/LM) bell bands; nullptr for HF/LF shelves.
        std::unique_ptr<juce::Slider> q;
        juce::Label rowLabel;
    };
    std::array<BandRow, 4> eqRows;

    // Holds the union of all three modes' controls; shows only the current
    // mode's. The label includes that mode and opens the editor; the status
    // light controls compEnabled. Each mode's threshold (Opto's peak
    // reduction, FET's input, VCA's threshold) is the meter strip's handle.
    std::unique_ptr<SplitModuleButton> compModeButton;

    // Opto: gain + LIMIT.
    juce::Slider     optoGainKnob    { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    juce::Label      optoGainLabel;
    juce::TextButton optoLimitButton { "LIMIT" };

    // FET: output + attack + release + ratio (5-step).
    juce::Slider     fetOutputKnob  { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    juce::Slider     fetAttackKnob  { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    juce::Slider     fetReleaseKnob { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    juce::Slider     fetRatioKnob   { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    juce::Label      fetOutputLabel, fetAttackLabel, fetReleaseLabel, fetRatioLabel;

    // VCA: compression (its ratio) + output, in FET's ratio and output slots.
    juce::Slider     vcaRatioKnob   { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    juce::Slider     vcaOutputKnob  { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    juce::Label      vcaRatioLabel, vcaOutputLabel;

    std::unique_ptr<CompMeterStrip> compMeter;

    // Refresh the standalone dB readout from the fader slider's current value.
    // Called from faderSlider.onValueChange (user drag) AND from the 30 Hz
    // timer after it pulls an external change (MIDI binding / MCU / automation)
    // into the slider with dontSendNotification - which skips onValueChange,
    // so the label must be refreshed explicitly or it freezes.
    void refreshFaderValueLabel();

    std::array<std::unique_ptr<juce::TextButton>, ChannelStripParams::kNumBuses> busButtons;

    juce::Slider panKnob   { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Label  panLabel;
    juce::Slider faderSlider { juce::Slider::LinearVertical, juce::Slider::TextBoxBelow };
    juce::Rectangle<int> inputMeterArea;
    // Fader-group chip drawn in the name row's right edge when grouped.
    // Empty when ungrouped. lastGroupId / lastGroupMaster are cached so the
    // 30 Hz timer only relays out + repaints when membership actually changes
    // (group can change from another strip's context menu).
    juce::Rectangle<int> groupChipBounds;
    int  lastGroupId     = 0;
    bool lastGroupMaster = false;
    std::uint32_t lastTrackColour = 0;   // cached so the timer repaints on external colour change (undo)
    juce::Label inputPeakLabel;
    // Slider runs NoTextBox so the cap at min value doesn't overlap
    // the textbox area.
    juce::Label faderValueLabel;
    bool faderTextEditEnding = false;
    juce::TextButton muteButton    { "M" };
    juce::TextButton soloButton    { "S" };
    juce::TextButton phaseButton   { juce::CharPointer_UTF8 ("\xc3\x98") };  // Ø

    // 3c-i wires Off/Read; Write/Touch surfaced in 3c-ii. Label mirrors
    // current mode.
    juce::TextButton autoModeButton { "OFF" };
    void showAutoModeMenu();
    void setAutoMode (AutomationMode mode);
    // Shows mode on the label and locks the automated controls in READ. The
    // timer calls it too, so a mode set anywhere else (drawing automation arms
    // READ) shows up here.
    void applyAutoMode (int mode);
    int appliedAutoMode = -1;
    void refreshAutoModeButton();
    // Gated by small delta so the timer doesn't churn setValue when
    // manual mode just mirrors the user's setpoint.
    float displayedLiveFaderDb = 0.0f;
    float displayedLivePan = 0.0f;
    std::array<float, ChannelStripParams::kNumAuxSends> displayedLiveAuxSendDb {};
    // Tracks the last preFader state we rendered so an external flip
    // (MIDI binding TrackAuxSendPrePost, undo, session reload) triggers
    // a refresh of the label / outline ring on the strip's timer tick.
    std::array<bool,  ChannelStripParams::kNumAuxSends> displayedAuxPreFader {};
    juce::TextButton armButton     { "ARM" };
    juce::TextButton monitorButton { "IN"  };
    juce::TextButton printButton   { "PRINT" };

    // Reads the track's mode and inputs, and opens the input settings dialog.
    juce::TextButton ioConfigButton;
    void openIoConfigPopup();
    void closeIoConfigPopup();
    void refreshIoConfigButton();
    std::string ioTitle() const;
    std::string ioFieldText (ioconfig::Field field) const;
    std::string ioSummary() const;
    // A click on a row comes with when its button went down, a key or an assistive
    // technology press without.
    void pressIoField (std::optional<ioconfig::Field> field,
                       std::optional<std::chrono::steady_clock::time_point> downAt);
    void openIoList (ioconfig::Field field);
    void chooseIoValue (ioconfig::Field field, int id);
    std::optional<ioconfig::Field> ioListOpen;
    // The list that last closed without a pick, and when: on X11 the window's watch for
    // presses outside a menu closes the list before the click on its row reaches the
    // dialog, which must not open it again.
    std::optional<ioconfig::Field> ioListDismissed;
    std::chrono::steady_clock::time_point ioListDismissedAt;
    // PRINT only commits post-effects audio. MIDI tracks render audio
    // at playback time, not at capture, so PRINT is a no-op. Grey out
    // the button + swap the tooltip in MIDI mode. Called from the ctor
    // and from onTrackModeChanged().
    void refreshPrintButtonForMode();
    // MIDI tracks: the PRINT button becomes FREEZE. Renders the track to audio
    // and bypasses the instrument (or unfreezes).
    void handleFreezeClick();

    // Re-renders one aux send's value label (e.g. after a pre/post
    // toggle from the right-click menu). Reads the current dB +
    // pre-fader bool from the session atoms and pushes the formatted
    // text into auxKnobLabels[auxIdx].
    void refreshAuxSendLabel (int auxIdx);
    // The input settings dialog (mode and input routing), a native view over a centred
    // EmbeddedModal stand-in.
    EmbeddedModal ioConfigModal { EmbeddedModal::SafeAcrossTrackMove {} };
    // What the dialog's MIDI activity lamp shows, from the 30 Hz timer.
    bool midiActivityFired = false;

    // PRE/POST toggle per channel-per-aux is auxSendPreFader[i].
    // Index labels coloured per aux so the user can identify N at a
    // glance without the AUX-page tab strip.
    std::array<juce::Label, ChannelStripParams::kNumAuxSends> auxIndexLabels;
    std::array<std::unique_ptr<juce::Slider>, ChannelStripParams::kNumAuxSends> auxKnobs;
    std::array<juce::Label,                  ChannelStripParams::kNumAuxSends> auxKnobLabels;
    bool mixingMode = false;
    juce::Rectangle<int> auxRowArea;

    void onHpfKnobChanged();
    void onLpfKnobChanged();
    // A mode picked in the input settings: refused while recording or frozen, and a
    // plug-in of the other kind unloads.
    void chooseTrackMode (int mode);
    // The I/O button, the dialog and everything else that reads the mode, set to mode
    // without storing it.
    void showTrackMode (int mode);
    void showColourMenu();
    void setCompMode (int modeIndex);
    // Cheap: button text + illumination. Called every tick + after any
    // compMode / compEnabled mutation.
    void refreshCompModeButtonState();
    // Heavy: shows current mode's knobs + hides others. Only on real
    // mode change or visibility flip - NOT from the 30 Hz timer.
    void refreshCompKnobVisibility();

    // Last compMode value the UI's knob-visibility filter was applied
    // for. The 30 Hz tick compares against the atom and calls
    // refreshCompKnobVisibility() ONLY when they differ - without it a
    // session-load mode change leaves every mode's knobs overlapping in
    // the comp section.
    int lastAppliedCompMode = -1;
    int shownTrackMode = 0;
    // Unified section context menus (right-click anywhere on the EQ / COMP / AUX
    // split button): character items + whole-section reset + open editor.
    void showEqSectionMenu();
    void showCompSectionMenu();
    void showAuxSectionMenu();
    // Whole-section resets (message thread). EQ and AUX replay each knob's
    // own double-click return value through its live onValueChange path;
    // COMP returns every compressor parameter to the plug-in's default.
    void resetEqSection();
    void resetCompSection();
    void resetAuxSection();
    void armCompOnUserEdit();
    // Pulls the comp knobs and the LIMIT switch from the strip's CompParams,
    // leaving a knob the mouse holds alone.
    void syncCompControls();
    // Right-click context menu uses this since the button itself is
    // the mode picker.
    void setCompEnabled (bool enabled);

    // useChooser=true: shows 3-button Add Insert chooser (Hardware /
    // Soundfont / Plugin) first. false: jump to plugin list (used by
    // Replace plugin... where the user already committed to plugin).
    void openPluginPicker();
    void unloadPluginSlot();
    void removeHardwareInsert();

    // Flips insertMode to Hardware and shows the hardware insert panel.
    void openHardwareInsertEditor();
    void showHardwareInsertPanel();
    void closeHardwareInsertPanel();
    EmbeddedModal hardwareInsertModal { EmbeddedModal::SafeAcrossTrackMove {} };
    std::shared_ptr<imgui::HardwareInsertPanel> hardwareInsertPanel;
    // What the slot's insert flag held before a figure opened the panel over it.
    std::optional<bool> hardwareInsertEnabledBeforeCapture;
    // The freeze progress panel. Its dialog body owns the controller, so the render is
    // cancelled and its worker joined when the body goes, at once from
    // closeAndDeleteBodyNow.
    void showFreezePanel();
    void pressFreezeButton();
    void closeFreezePanel();
    EmbeddedModal freezeModal;
    std::weak_ptr<freeze::Controller> freezeRun;
    void showPluginSlotMenu();
    void togglePluginEditor();
    void openPluginEditor();
    void closePluginEditor();
    // Borrowed editor resources survive close/reopen cycles, including the
    // separate X11 parent used by foreign editors on a native Wayland shell.
    EmbeddedModal pluginEditorModal { EmbeddedModal::SafeAcrossTrackMove {} };
    std::unique_ptr<juce::AudioProcessorEditor> pluginEditor;
    juce::AudioProcessor* pluginEditorOwner = nullptr;
    bool pluginEditorIsCustom = false;

    // Unique ID of the top-level peer the cached native editor wrappers were
    // embedded into. Fullscreen can replace that peer without replacing this
    // component tree; the ID cannot be hidden by allocator address reuse.
    std::uint32_t lastSeenPeerId = 0;
    // A peer rebuild that happened under a covering modal reopens only after the
    // app-wide modal stack empties, so the editor cannot surface above the cover.
    bool nativeEditorReopenPending = false;

    // Native CLAP insert editor (shares the strip's NativeClapSlot instance). Kept
    // alive across modal opens - showBorrowed hides on close rather than destroying
    // (u-he hangs in gui->destroy); leaked on shutdown via dropPluginEditor. Linux-only.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    std::unique_ptr<class ClapPluginEditorComponent> clapEditor;
    bool loadNativeClapForChannel (const juce::File& clapFile, const juce::String& pluginId = {});
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    // Native LV2 insert editor (suil) - same kept-alive/showBorrowed lifecycle as
    // clapEditor above.
    std::unique_ptr<class Lv2PluginEditorComponent> lv2Editor;
    bool loadNativeLv2ForChannel (const juce::File& bundleDir, const juce::String& pluginId = {});
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    // Native VST3 insert editor (IPlugView) - same lifecycle as clapEditor above.
    std::unique_ptr<class Vst3PluginEditorComponent> vst3Editor;
    bool loadNativeVst3ForChannel (const juce::File& vst3File, const juce::String& pluginId = {});
#endif
    // Reap any native editor that already abandoned its instance on its own pump
    // tick. Polled from refreshPluginSlotButton; the tick is what closes the UAF.
    void syncNativeEditorOwners();
    void refreshPluginSlotButton();
#if DUSKSTUDIO_HAS_NATIVE_AU
    std::unique_ptr<class AuPluginEditorComponent> auEditor;
    bool loadNativeAuForChannel (const juce::String& componentId);
#endif
    // The load*ForChannel rungs report whether the unit loaded and never open an
    // editor themselves: only a pick from the picker does, through
    // openEditorForPick, so restores and scripted loads stay closed.
    bool loadBuiltinForChannel (const std::string& unitId);
    void openEditorForPick();
#if DUSKSTUDIO_HAS_MULTISAMPLE
    // Multisample instrument editor - in-process Dusk UI over the strip's
    // NativeMultisampleSlot instance, same kept-alive/showBorrowed lifecycle.
    std::unique_ptr<class DuskMultisampleEditor> multisampleEditor;
    // The instance multisampleEditor was built against. Clone / undo can destroy
    // or replace it from outside the UI, so the editor is dropped whenever the
    // slot's live instance stops matching (see syncMultisampleEditorOwner).
    class DuskMultisampleProcessor* multisampleEditorOwner = nullptr;
    std::shared_ptr<std::function<void()>> multisampleEditorRelease;
    void dropMultisampleEditor();
    void syncMultisampleEditorOwner();
    bool loadNativeMultisampleForChannel (const std::filesystem::path& soundfont,
                                          std::optional<sfz::ManagedSfzLocator> locator = {},
                                          bool openEditor = false);
    // Join an in-flight soundfont load. Call BEFORE suspendProcessing on any
    // path that tears the slot down - the teardown joins the loader pool, and
    // a GM-bank decode takes seconds the audio thread must not be parked for.
    void drainMultisampleLoads();
#endif

    // A freshly loaded instrument flips the track to MIDI and routes the Virtual
    // Keyboard when no MIDI input is bound (shared by the JUCE and native loads).
    void adoptInstrumentTrackDefaults();

   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    // OOP: child plugin's X11 Window wrapped in XEmbedComponent fed to the
    // editor modal as its body. Kept across closes; an open that reports a
    // different window rebuilds it.
    std::unique_ptr<juce::XEmbedComponent> remoteEditorEmbed;
    std::uint64_t remoteEditorWindowId = 0;
    std::uint64_t remoteEditorReportedWindowId = 0;
    void resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    // Windows OOP via SetParent. macOS keeps null and falls through to
    // floating-window path. ~ForeignHwndEmbed re-parents back to
    // desktop so OOP host can hide cleanly.
    std::unique_ptr<juce::Component> remoteForeignEmbed;
   #endif

    bool isPluginEditorOpen() const noexcept;

public:
    // Public so host (MainComponent / ConsoleView) can force-close all
    // editors on shutdown BEFORE the chain destructs. Tearing down a
    // plugin's native X11 window during Mutter's cascade-shutdown of
    // the main window race-crashes the compositor on Linux/Wayland.
    void dropPluginEditor (NativeEditorTeardown teardown) override;

    // Public for the same reason: the shell closes this before showing a modal,
    // because the editor is an opaque native child and a modal opening behind it
    // can be neither seen nor clicked. Opening toggles, as the COMP label does.
    void openCompEditorPopup();
    void closeCompEditorPopup();
    bool isCompEditorOpen() const noexcept;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::CompEditorHost* compEditorForScenario() noexcept { return compEditor.get(); }
   #endif

    // Same reason again: the built-in unit editor is another native child, and
    // the shell has to be able to close it and to ask whether it is open.
    // Opening toggles, as the insert slot does.
    void openBuiltinEditorPopup();
    void closeBuiltinEditorPopup();
    bool isBuiltinEditorOpen() const noexcept;
    void openSfzLibrary();
    std::unique_ptr<imgui::DuskPanelView> makeSfzLibraryView() override;
    void setSfzSourceOpenForScenario (std::function<void (std::string)> callback)
    { sfzSourceOpenForScenario = std::move (callback); }
    void closeSfzLibrary();
    bool isSfzLibraryOpen() const noexcept;
    bool offerSfzLibraryKey (const std::string& description, std::uint32_t character);
    bool sfzLibraryPointerForScenario (const std::string& control, float position, bool pressed);
    bool sfzLibraryInputForScenario (const std::string& input);
    void captureSfzLibrary (const std::string& capturePath);

    // Before a track move: every editor and panel over this strip holds its
    // slot's insert or parameters, which are about to belong to another track.
    void closeEditorsForTrackMove() override;

    // Besides the slot button it drops any editor whose instance a clone or undo
    // replaced; a plug-in editor's own window can stay open while its strip is on
    // another page or behind another stage.
    void refreshInsert() override { refreshPluginSlotButton(); }

    console::StripResidue residue() const override;
    void pressInsert() override;
    bool toggleInsertBypass() override;
    void runInsertItem (int item) override;
    void toggleInputSettings() override;
    void pressPrint() override;
    // ARM pressed on the native console, with the refusals the strip's button raises.
    void pressArm();
    // Undoable as "Track colour" and "Clone track"; a refused clone raises its alert.
    void applyTrackColour (std::uint32_t argb);
    void cloneTo (int destination);

    // False when no panel took the request: the unit opened its own plug-in editor,
    // which captureBuiltinPluginEditor reads back, or nothing opened.
    bool openBuiltinEditorForCapture (const std::string& capturePath);
    // False while the unit's own plug-in editor is open and has not drawn a frame yet.
    bool builtinPluginEditorReadyForCapture() const noexcept;
    void captureBuiltinPluginEditor (const std::string& capturePath);

private:

    bool compactMode = false;
    std::function<void (std::string)> sfzSourceOpenForScenario;
    SplitModuleButton eqCompactButton   { "EQ" };
    SplitModuleButton compCompactButton { "COMP" };
    SplitModuleButton auxCompactButton  { "AUX" };
    EmbeddedModal auxEditorModal { EmbeddedModal::SafeAcrossTrackMove {} };
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
    std::unique_ptr<builtin::ChannelEqEditorView> eqEditorView;
    std::unique_ptr<imgui::DafEditorHost> eqEditor;
    std::unique_ptr<DimOverlay> eqEditorDim;
    PluginEditorHider eqEditorHider;
    bool eqEditorGraphShown = false;
    imgui::DafEditorHost::Geometry eqEditorGeometry();
    void finishEqEditorClose();
   #endif
    // COMP opens Multi-Comp 2's own editor for the stage this strip runs, built on
    // first open because most strips never open one.
   #if DUSKSTUDIO_HAS_NATIVE_UI
    std::unique_ptr<imgui::CompEditorHost> compEditor;
    // The built-in unit editor: one native child over a dim, dismissed by Escape,
    // a click outside or the same slot control that opened it.
    std::unique_ptr<imgui::DuskPanelWindow> builtinEditorWindow;
    std::unique_ptr<imgui::DuskPanelWindow> sfzLibraryWindow;
    // A unit that is one of Dusk's own DAF plug-ins brings its own editor; the
    // panel window above stays for the units drawn from a parameter table.
    std::unique_ptr<imgui::DafEditorHost> builtinPluginEditor;
    // The teardown the insert runs before it frees the unit that editor draws.
    // The strip holds the only owning reference, so a strip that has gone
    // leaves the insert nothing to call.
    std::shared_ptr<std::function<void()>> builtinPluginEditorRelease;
    // The child is an opaque native surface, so the dim behind it is a JUCE sibling
    // exactly as the session notepad arranges it, and it owns the click-outside.
    std::unique_ptr<DimOverlay> compEditorDim;
    PluginEditorHider compEditorHider;
    std::unique_ptr<DimOverlay> builtinEditorDim;
    PluginEditorHider builtinEditorHider;
    std::unique_ptr<DimOverlay> sfzLibraryDim;
    PluginEditorHider sfzLibraryHider;
   #endif
    void shutDownEqEditor();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::DafEditorHost::Geometry compEditorGeometry();
    void finishCompEditorClose();
    void openBuiltinPluginEditor (std::uintptr_t parentHandle);
    // Where the plug-in's editor belongs: its own size, centred, scaled down when
    // the window cannot hold it. Also follows the dim's click-through region.
    imgui::DafEditorHost::Geometry builtinPluginEditorGeometry();
    // The editor goes now, not on a later pump tick. Registered with the insert,
    // which runs it while the unit the editor holds is still alive.
    void dropBuiltinPluginEditor();
    // What a finished editor leaves behind, whichever way it finished.
    void finishBuiltinPluginEditorClose();
   #endif
    void openAuxEditorPopup();
    void setAuxSectionVisible (bool visible);

    void layoutEqSection (decltype (eqArea)&);
    void layoutEqModeButtons();
    void refreshEqSwitches();
    void refreshEqGraph();
    void paintEqSection (juce::Graphics&) const;
    void paintEqGraph (juce::Graphics&) const;
    void setCompSectionVisible (bool visible);
};
} // namespace duskstudio
