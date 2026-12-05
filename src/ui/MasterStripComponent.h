#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <memory>
#include <string>
#include <utility>
#include "../session/Session.h"
#include "AnalogVuMeter.h"
#include "CompMeterStrip.h"
#include "DuskComboBox.h"
#include "EmbeddedModal.h"
#include "SplitModuleButton.h"
#include "LevelMeterDraw.h"
#include "RepaintGate.h"
#include "imgui/CompEditorHost.h"
#include "../foundation/MessageThread.h"

namespace duskstudio
{
class AudioEngine;
namespace console
{
class ConsoleController;
enum class Gesture;
}

class MasterStripComponent final : public juce::Component,
                                     private dusk::Timer
{
public:
    // The console's controller stores and records what the master fader changes.
    explicit MasterStripComponent (MasterBusParams& paramsRef,
                                   class Session& sessionRef,
                                   AudioEngine& engineRef,
                                   console::ConsoleController& consoleController);
    ~MasterStripComponent() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent& e) override;
    void visibilityChanged() override;
    // A stage switch changes only the console's visible flag, so ConsoleView
    // passes its changes on here.
    void refreshForShowState();

    void setCompactVu (bool compact);
    void setCompactMode (bool compact);

    // Scenario-harness only: the mode label and whether the fader takes input.
    std::string autoModeLabelForScenario() const { return autoModeButton.getButtonText().toStdString(); }
    bool grMeterShownForScenario() const
    {
        return compMeter != nullptr && compMeter->isVisible() && ! compMeter->getBounds().isEmpty()
            && compMeter->handleShownForScenario();
    }
    // Where a press reaches a compressor control on the face, in this strip's
    // coordinates: "handle", the meter's threshold handle, or a knob's parameter
    // symbol, its value text left out. Empty while it is not showing.
    auto compControlAreaForScenario (const std::string& control) const
    {
        auto area = decltype (getLocalBounds()) {};
        if (control == "handle" && compMeter != nullptr && compMeter->isShowing())
            area = getLocalArea (compMeter.get(), compMeter->getLocalBounds());
        const std::pair<const decltype (compRatio)*, CompParamId> knobs[] {
            { &compRatio, CompParamId::BusRatio },     { &compAttack, CompParamId::BusAttack },
            { &compRelease, CompParamId::BusRelease }, { &compMakeup, CompParamId::BusMakeup },
        };
        for (const auto& [knob, id] : knobs)
            if (control == compParamSpec (id).symbol && knob->isShowing())
                area = getLocalArea (knob, knob->getLocalBounds().withTrimmedBottom (knob->getTextBoxHeight()));
        return area;
    }
    bool faderEnabledForScenario() const { return faderSlider.isEnabled(); }

    // The tape's editor, which is Tape Machine 2's own. TAPE toggles it; these
    // are for the harnesses that drive it without a click.
    void openTapeEditor();
    void closeTapeEditor();
    bool isTapeEditorOpen() const noexcept;
    void captureTapeEditor (const std::string& capturePath);
    SplitModuleButton* tapeButtonForScenario() noexcept
    {
        return compactMode ? &tapeButton : tapeHeaderBtn.get();
    }
    bool tapeEditorDrawnForScenario() const noexcept;

    // The Tube EQ's editor. Opening toggles, as the EQ label does.
    void openEqEditorPopup();
    void closeEqEditor();
    bool isEqEditorOpen() const noexcept;

    // The master compressor's editor, Multi-Comp 2's own over a dimmed window.
    // Opening toggles, as the COMP label does.
    void openCompEditorPopup();
    void closeCompEditorPopup();
    bool isCompEditorOpen() const noexcept;
    SplitModuleButton* compButtonForScenario() noexcept
    {
        return compactMode ? &compCompactButton : compHeaderBtn.get();
    }
   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::CompEditorHost* compEditorForScenario() noexcept { return compEditor.get(); }
   #endif
    bool tapeEditForScenario (const std::string& paramSymbol, float value);

private:
    bool compactVu = false;
    bool compactMode = false;
    // Gate split-button repaints on actual state changes so the 30 Hz timer
    // does not repaint static controls every tick.
    int lastCompactEqOn   = -1;
    int lastCompactCompOn = -1;
    int lastTapeOn        = -1;
    void timerCallback() override;
    void syncShownView();

    MasterBusParams& params;
    class Session& session;
    AudioEngine& engine;
    console::ConsoleController& consoleController;
    void submitFader (console::Gesture gesture, float db = 0.0f);

    juce::Label nameLabel;

    // Pultec-style Tube EQ. Inline matches the popup editor so on-strip
    // dialling and modal-open dialling see the same controls.
    // Split header shared with the channel and bus strips. Single Pultec
    // topology - no right-click mode picker.
    std::unique_ptr<SplitModuleButton> eqHeaderBtn;
    juce::Slider     eqLfBoost   { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Slider     eqLfAtten   { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Slider     eqHfBoost   { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Slider     eqHfAtten   { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Label      eqLfBoostLabel, eqLfAttenLabel;
    juce::Label      eqHfBoostLabel, eqHfAttenLabel;
    // No OUT trim knob on the strip: the Tube editor's Output sets
    // eqOutputGainDb, and the master fader is the strip's level control.
    // Stepped (dented) rotary knobs that snap to Pultec discrete
    // positions. Value is the index 0..N-1; textFromValueFunction
    // renders the Hz/kHz label. HF Bandwidth lives only in the popup
    // (set-once, doesn't earn strip space).
    juce::Slider     eqLfFreqKnob       { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Slider     eqHfBoostFreqKnob  { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Slider     eqHfAttenFreqKnob  { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Label      eqLfFreqLabel;
    juce::Label      eqHfBoostFreqLabel, eqHfAttenFreqLabel;

    // Fixed SSL-style glue topology, with the same meter and controls as the buses.
    std::unique_ptr<SplitModuleButton> compHeaderBtn;
    std::unique_ptr<CompMeterStrip>   compMeter;
    juce::Slider     compRatio     { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Slider     compAttack    { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Slider     compRelease   { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Slider     compMakeup    { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Label      compRatLabel, compAtkLabel, compRelLabel, compMakLabel;

    // Tape uses the same split enable/editor grammar as EQ and COMP in both
    // layouts. The left status hitbox toggles tapeEnabled; the right label
    // opens the editor; right-clicking either side opens the section menu.
    SplitModuleButton tapeButton { "TAPE" };
    std::unique_ptr<SplitModuleButton> tapeHeaderBtn;
    SplitModuleTextButtonBase tapeExpandButton { "+" }, tapeGainLink,
                              tapeSwiss { "SWISS" }, tapeAmerican { "AMERICAN" },
                              tapeAutoBias { "AUTO BIAS" };
    Component tapeControls;
    decltype (compAttack) tapeInput { decltype (compAttack)::RotaryHorizontalVerticalDrag,
                                      decltype (compAttack)::TextBoxBelow };
    decltype (compAttack) tapeOutput { decltype (compAttack)::RotaryHorizontalVerticalDrag,
                                       decltype (compAttack)::TextBoxBelow };
    decltype (compAttack) tapeBias { decltype (compAttack)::RotaryHorizontalVerticalDrag,
                                     decltype (compAttack)::TextBoxBelow };
    DuskComboBox tapeSpeed;
    decltype (compRatLabel) tapeInputLabel, tapeBiasLabel, tapeOutputLabel, tapeSpeedLabel;
    std::atomic<float> tapeRecordLevelL { 0.0f }, tapeRecordLevelR { 0.0f };
    std::unique_ptr<AnalogVuMeter> tapeVuL, tapeVuR;
    int tapeInputParam = -1, tapeOutputParam = -1, tapeMachineParam = -1, tapeLinkParam = -1;
    int tapeEditorVuL = -1, tapeEditorVuR = -1;
    int tapeSpeedParam = -1, tapeBiasParam = -1, tapeAutoBiasParam = -1;
    int tapeSlowSpeedId = 0, tapeDefaultSpeedId = 0;
    bool tapeExpanded = false;
    void initTapeControls();
    void syncTapeControls();
    std::array<float, 2> tapeRecordLevels() const noexcept;
    void editTapeControl (int index, float value);
    void layoutTapeControls();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::DafEditorHost::Geometry eqEditorGeometry();
    bool eqEditorGraphShown = false;
    std::unique_ptr<imgui::DafEditorHost> eqEditor;
    std::unique_ptr<class DimOverlay> eqEditorDim;
    PluginEditorHider eqEditorHider;
    imgui::DafEditorHost::Geometry tapeEditorGeometry();
    void finishTapeEditorClose();
    std::unique_ptr<imgui::DafEditorHost> tapeEditor;
    std::unique_ptr<class DimOverlay> tapeEditorDim;
    PluginEditorHider tapeEditorHider;
    imgui::DafEditorHost::Geometry compEditorGeometry();
    void finishCompEditorClose();
    std::unique_ptr<imgui::CompEditorHost> compEditor;
    std::unique_ptr<class DimOverlay> compEditorDim;
    PluginEditorHider compEditorHider;
   #endif

    juce::Slider faderSlider { juce::Slider::LinearVertical, juce::Slider::TextBoxBelow };
    juce::Label  faderValueLabel;
    juce::TextButton autoModeButton { "Off" };

    // Mute zeros the bus. monoStereoButton label flips STEREO (default)
    // / MONO (mono-sum on) at runtime; ctor sets initial text from
    // params.monoSum.
    juce::TextButton muteButton       { "M" };
    juce::TextButton monoStereoButton { "STEREO" };

    float displayedLiveFaderDb { 0.0f };

    void showAutoModeMenu();
    void setAutoMode (AutomationMode m);
    // Shows mode on the label and locks the fader in READ. The timer calls it
    // too, so a mode set anywhere else (a session load) shows up here.
    void applyAutoMode (int mode);
    int appliedAutoMode = -1;

    std::unique_ptr<AnalogVuMeter> vuMeter;

    juce::Rectangle<int> meterArea;
    juce::Rectangle<int> eqArea;
    juce::Rectangle<int> compArea;
    juce::Rectangle<int> tapeArea;
    SplitModuleButton eqCompactButton  { "EQ"   };
    SplitModuleButton compCompactButton { "COMP" };
    // Unified section context menus (right-click on a header or compact pill):
    // whole-section reset (where a per-knob reset precedent exists) + open
    // editor. Master sections are fixed-topology, so no character items.
    void showEqSectionMenu();
    void showCompSectionMenu();
    void showTapeSectionMenu();
    void resetEqSection();
    void resetCompSection();
    void syncCompKnobs();
    juce::Label outputPeakLabel;
    // The output meter draws only what the timer sampled into these, so its
    // repaint gate keys on exactly what paint() shows.
    LevelBallistics outputL, outputR;
    float outputMeterFrac (float db) const;
    LevelBarGate meterGateL, meterGateR;
    PeakReadout peakReadout;
    PaintedValue paintedPeakColour;
};
} // namespace duskstudio
