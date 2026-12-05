#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../foundation/MessageThread.h"
#include <memory>
#include <string>
#include <utility>
#include "../session/Session.h"
#include "AnalogVuMeter.h"
#include "CompMeterStrip.h"
#include "SplitModuleButton.h"
#include "LevelMeterDraw.h"
#include "RepaintGate.h"
#include "EmbeddedModal.h"
#include "imgui/CompEditorHost.h"

namespace duskstudio
{
class AudioEngine;
namespace console
{
class ConsoleController;
enum class Gesture;
}

class BusComponent final : public juce::Component, private dusk::Timer
{
public:
    // The console's controller stores and records what the bus's fader, pan
    // and mute change.
    BusComponent (Bus& busRef, class Session& sessionRef,
                  class AudioEngine& engineRef, int busIndex,
                  console::ConsoleController& consoleController);
    ~BusComponent() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent& e) override;
    void visibilityChanged() override;
    // A stage switch changes only the console's visible flag, so ConsoleView
    // passes its changes on here.
    void refreshForShowState();

    // Shrinks the VU meter's vertical footprint when the tape TIMELINE
    // is expanded - frees pixels for the fader. Toggled by ConsoleView
    // alongside setStripsCompactMode.
    void setCompactVu (bool compact);

    // Collapses the EQ + COMP sections into small placeholder buttons
    // (matching ChannelStripComponent's compact-mode behaviour) so the
    // bus + master strips visually shrink alongside the channel strips
    // when the tape TIMELINE view consumes vertical room. Toggled by
    // ConsoleView::applyCompactState.
    void setCompactMode (bool compact);

    // Scenario-harness only: the mode label and whether the fader takes input.
    std::string autoModeLabelForScenario() const { return autoModeButton.getButtonText().toStdString(); }
    bool faderEnabledForScenario() const { return faderSlider.isEnabled(); }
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
    // A short window compacts the strip, and the EQ pill then stands in for the header.
    SplitModuleButton* eqHeaderForScenario() { return compactMode ? &eqCompactButton : eqHeaderBtn.get(); }
    SplitModuleButton* compHeaderForScenario() { return compactMode ? &compCompactButton : compHeaderBtn.get(); }

    // The bus compressor's editor, Multi-Comp 2's own over a dimmed window.
    // Opening toggles, as the COMP label does; the shell closes it before a
    // modal and on Escape.
    void openCompEditorPopup();
    void closeCompEditorPopup();
    bool isCompEditorOpen() const noexcept;
   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::CompEditorHost* compEditorForScenario() noexcept { return compEditor.get(); }
   #endif
    // The EQ label's popup. Opening toggles, as the label does.
    void openEqEditorPopup();
    void closeEqEditor() { eqEditorModal.close(); }
    bool isEqEditorOpen() const noexcept { return eqEditorModal.isOpen(); }

private:
    bool compactVu = false;
    bool compactMode = false;
    // Cached state for the compact-mode pill colour gating so the 30 Hz
    // timer only repaints the pills when their on/off state actually
    // flipped. -1 forces the first tick to refresh.
    int lastCompactEqOn   = -1;
    int lastCompactCompOn = -1;
    std::uint32_t lastBusColour = 0;   // cached so the timer repaints on external colour change (undo)
    void timerCallback() override;
    void syncShownView();
    void showColourMenu();
    void applyBusColour (std::uint32_t argb);

    Bus& bus;
    Session& sessionRef;
    AudioEngine& engine;
    int busIndex;
    console::ConsoleController& consoleController;
    void submitControl (AutomationParam control, console::Gesture gesture, float amount = 0.0f);
    juce::Label nameLabel;

    // Tone EQ: highpass corner + LF / MID / HF gains at fixed frequencies.
    // Split EQ header shared with the channel and master strips.
    std::unique_ptr<SplitModuleButton> eqHeaderBtn;
    juce::Slider     eqLfGain  { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Slider     eqMidGain { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Slider     eqHfGain  { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    decltype (eqHfGain) eqHpfFreq { eqHfGain.getSliderStyle(), eqHfGain.getTextBoxPosition() };
    juce::Label      eqLfLbl, eqMidLbl, eqHfLbl, eqHpfLbl;

    std::unique_ptr<SplitModuleButton> compHeaderBtn;
    std::unique_ptr<CompMeterStrip>   compMeter;
    juce::Slider     compRatio   { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Slider     compAttack  { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Slider     compRelease { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Slider     compMakeup  { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Label      compRatLbl, compAtkLbl, compRelLbl, compMakLbl;

    // Pan knob.
    juce::Slider panKnob { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Label  panLbl;

    juce::Slider     faderSlider { juce::Slider::LinearVertical, juce::Slider::TextBoxBelow };
    // Standalone fader value readout below the slider - mirrors the channel
    // strip's fader-side grammar so the bus value sits in the same place /
    // font weight as a track's value.
    juce::Label      faderValueLabel;
    juce::TextButton muteButton { "M" };
    juce::TextButton soloButton { "S" };

    // Automation-mode button - thin full-width row above M/S, exactly like
    // the channel strips. Cycles Off/Read/Write/Touch via an in-window menu;
    // the engine's per-block bus automation routing honours the mode for the
    // fader, pan, and mute.
    juce::TextButton autoModeButton { "OFF" };
    void showAutoModeMenu();
    void setAutoMode (AutomationMode mode);
    // Shows mode on the label and locks the automated controls in READ. The
    // timer calls it too, so a mode set anywhere else shows up here.
    void applyAutoMode (int mode);
    int appliedAutoMode = -1;
    void refreshAutoModeButton();
    // Last-displayed live values so the motor-fader/pan timer only calls
    // setValue when the automated value actually moved.
    float displayedLiveFaderDb = 0.0f;
    float displayedLivePan      = 0.0f;

    // Analog VU meter at the top of the strip. Reads the bus's post-DSP
    // peak atoms; its internal Timer applies VU ballistics and repaints
    // independently of the strip's own timer.
    std::unique_ptr<AnalogVuMeter> vuMeter;

    // Stereo output meter (L | R) on the right side of the fader, matching
    // the master strip's layout. Smoothed and peak-hold values per channel.
    juce::Rectangle<int> meterArea;
    // Painted background bands for the EQ + COMP sections - same framed
    // look as the channel strip's eqArea / compArea so all strip types
    // share one visual grammar.
    juce::Rectangle<int> eqArea;
    juce::Rectangle<int> compArea;
    // Compact split buttons. The left status hitbox toggles bypass, the right
    // label opens the editor, and right-click anywhere opens the section menu.
    SplitModuleButton eqCompactButton  { "EQ"   };
    SplitModuleButton compCompactButton { "COMP" };
    // The EQ label's popup, a mini-editor mirroring the bus's EQ knobs.
    EmbeddedModal eqEditorModal { EmbeddedModal::SafeAcrossTrackMove {} };
   #if DUSKSTUDIO_HAS_NATIVE_UI
    imgui::DafEditorHost::Geometry compEditorGeometry();
    void finishCompEditorClose();
    std::unique_ptr<imgui::CompEditorHost> compEditor;
    std::unique_ptr<class DimOverlay> compEditorDim;
    PluginEditorHider compEditorHider;
   #endif
    // Unified section context menus (right-click on a header or compact pill):
    // whole-section reset + open editor. Fixed-topology, so no character items.
    void showEqSectionMenu();
    void showCompSectionMenu();
    void resetEqSection();
    void resetCompSection();
    void syncEqKnobs();
    void syncCompKnobs();
    juce::Label outputPeakLabel;
    // The output meter draws only what the timer sampled into these, so its
    // repaint gate keys on exactly what paint() shows.
    LevelBallistics outputL, outputR;
    LevelBarGate meterGateL, meterGateR;
    PeakReadout peakReadout;
    PaintedValue paintedPeakColour;
};
} // namespace duskstudio
