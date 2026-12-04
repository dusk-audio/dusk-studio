#include "MasterStripComponent.h"
#include "DuskContextMenu.h"
#include "DuskComboBox.h"
#include "../engine/AudioEngine.h"
#include "../engine/CompModeMap.h"
#include "DimOverlay.h"
#include "DuskAlerts.h"
#include "DuskStudioLookAndFeel.h"
#include "../dsp/MasterTape.h"
#include "../engine/builtin/DafPlugin.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "../engine/builtin/daf/MasterTapeEditorScope.h"
 #include "NativeEditorEmbedScale.h"
 #include "PlatformWindowing.h"
#endif
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <cstdlib>
#include <type_traits>
#include <utility>

#if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
 #include <daf-plugin/MultiQParams.hpp>
#endif

namespace duskstudio
{
#if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
namespace builtin
{
std::pair<int, int> masterTubeEditorDesignSize (bool graphShown);
std::unique_ptr<DafEditor> createMasterTubeEditor (
    std::uintptr_t parent, std::uint32_t width, std::uint32_t height,
    double scale, double sampleRate, bool& graphShown, DafEditorCallbacks callbacks);
}
#endif

namespace
{
using juce::dontSendNotification;
constexpr int kTapeBodyHeight = 144;
constexpr int kMinTapeBodyHeight = 136;
constexpr int kTapeDeckRowHeight = 18;
constexpr int kTapeSettingsRowHeight = 31;
constexpr int kTapeHeaderHeight = 24;

using TapeColour = juce::Colour;
using TapeGraphics = juce::Graphics;
using TapeGradient = juce::ColourGradient;

TapeColour tapeAccent (bool american)
{
    return TapeColour (american ? 0xffb07446 : 0xff607896);
}

class TapeModuleLookAndFeel final : public juce::LookAndFeel_V4
{
    using Slider = juce::Slider;
    using Button = juce::Button;
    using TapePath = juce::Path;
    using Stroke = juce::PathStrokeType;
    using FloatRect = juce::Rectangle<float>;
    using Point = juce::Point<float>;

public:
    void drawRotarySlider (TapeGraphics& g, int x, int y, int width, int height,
                           float pos, float start, float end, Slider& slider) override
    {
        const float cx = static_cast<float> (x) + static_cast<float> (width) * 0.5f;
        const float cy = static_cast<float> (y) + static_cast<float> (height) * 0.5f;
        const float radius = static_cast<float> (std::min (width, height)) * 0.5f - 1.0f;
        if (radius < 4.0f) return;

        const auto point = [cx, cy] (float angle, float r) -> Point
        {
            return { cx + std::sin (angle) * r, cy - std::cos (angle) * r };
        };
        g.setColour (TapeColour (0xff514d46));
        for (int i = 0; i <= 10; ++i)
        {
            const auto angle = start + (end - start) * static_cast<float> (i) / 10.0f;
            const auto inner = point (angle, radius * 0.88f);
            const auto outer = point (angle, radius);
            g.drawLine (inner.x, inner.y, outer.x, outer.y, (i % 5 == 0) ? 1.0f : 0.65f);
        }

        const float r = radius * 0.78f;
        const FloatRect body (cx - r, cy - r, r * 2.0f, r * 2.0f);
        g.setColour (TapeColour (0x45000000));
        g.fillEllipse (body.expanded (0.8f).translated (0.0f, 1.5f));
        g.setGradientFill (TapeGradient (TapeColour (0xffd9d9d7), cx - r, cy - r,
                                        TapeColour (0xff55575a), cx + r, cy + r, false));
        g.fillEllipse (body);
        g.setColour (TapeColour (0xff454545));
        g.drawEllipse (body, 0.8f);
        const auto face = body.reduced (r * 0.18f);
        g.setGradientFill (TapeGradient (TapeColour (0xfffbfbf8), cx - r * 0.60f, cy - r,
                                        TapeColour (0xff8e9094), cx + r * 0.72f, cy + r, false));
        g.fillEllipse (face);
        g.setColour (TapeColour (0xfff3f4f0).withAlpha (0.6f));
        g.drawEllipse (face.reduced (0.8f), 0.55f);
        g.setColour (TapeColour (0xff5f6266).withAlpha (0.25f));
        g.drawEllipse (face.reduced (r * 0.20f), 0.55f);
        g.drawEllipse (face.reduced (r * 0.31f), 0.5f);

        const float angle = start + (end - start) * pos;
        const auto inner = point (angle, r * 0.20f);
        const auto outer = point (angle, r * 0.72f);
        g.setColour (TapeColour (0xff252426));
        g.drawLine (inner.x, inner.y, outer.x, outer.y, 1.55f);
        const auto tip = point (angle, r * 0.86f);
        g.setColour (slider.findColour (Slider::rotarySliderFillColourId));
        g.drawLine (outer.x, outer.y, tip.x, tip.y, 1.55f);
    }

    void drawButtonBackground (TapeGraphics& g, Button& button, const TapeColour&,
                               bool highlighted, bool down) override
    {
        const auto bounds = button.getLocalBounds().toFloat().reduced (1.0f);
        const bool linked = button.getToggleState();
        const auto accent = button.findColour (SplitModuleTextButtonBase::buttonOnColourId);
        g.setColour (TapeColour (down ? 0xff8f8e89 : highlighted ? 0xffdad9d2 : 0xffbbb9b1));
        g.fillRoundedRectangle (bounds, 3.0f);
        g.setColour (linked ? accent : TapeColour (0xff66625b));
        g.drawRoundedRectangle (bounds, 3.0f, 0.8f);

        const float cx = bounds.getCentreX();
        const float cy = bounds.getCentreY();
        TapePath shackle;
        shackle.startNewSubPath (cx - 3.9f, cy + 0.9f);
        shackle.lineTo (cx - 3.9f, cy - 3.9f);
        shackle.cubicTo (cx - 3.9f, cy - 8.9f, cx + 4.1f, cy - 8.9f, cx + 4.1f, cy - 3.9f);
        if (linked)
            shackle.lineTo (cx + 4.1f, cy + 0.9f);
        else
            shackle.lineTo (cx + 4.1f, cy - 2.5f);
        g.setColour (linked ? accent : TapeColour (0xff494744));
        g.strokePath (shackle, Stroke (1.65f));
        g.fillRoundedRectangle (cx - 5.9f, cy - 0.7f, 11.8f, 7.8f, 1.3f);
        g.setColour (TapeColour (0xffe9e6df));
        g.fillEllipse (cx - 0.9f, cy + 1.1f, 1.8f, 1.8f);
        g.drawLine (cx, cy + 2.5f, cx, cy + 4.5f, 0.8f);
    }
};

TapeModuleLookAndFeel& tapeModuleStyle()
{
    static TapeModuleLookAndFeel style;
    return style;
}

template <typename T>
inline T jlimit (T lo, T hi, T value) noexcept { return std::clamp (value, lo, std::max (lo, hi)); }

void styleSmallKnob (juce::Slider& s, double minV, double maxV, double midPt,
                      double initialV, juce::Colour col, const juce::String& suffix,
                      int decimals)
{
    s.setRange (minV, maxV, 0.01);
    if (midPt > minV && midPt < maxV)
        s.setSkewFactorFromMidPoint (midPt);
    s.setValue (initialV, juce::dontSendNotification);
    s.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 48, 14);
    s.setColour (juce::Slider::rotarySliderFillColourId, col);
    s.setColour (juce::Slider::rotarySliderOutlineColourId, juce::Colour (0xff2a2a2e));
    s.setColour (juce::Slider::thumbColourId, col.brighter (0.3f));
    s.setColour (juce::Slider::textBoxTextColourId, juce::Colour (0xffd0d0d0));
    s.setColour (juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    s.setColour (juce::Slider::textBoxOutlineColourId,    juce::Colours::transparentBlack);
    s.setNumDecimalPlacesToDisplay (decimals);
    s.setTextValueSuffix (suffix);
    // Double-click -> midPt reset, Shift-drag -> velocity-precision
    // fine adjust. Mirrors channel-strip knob behaviour.
    s.setDoubleClickReturnValue (true, midPt);
    s.setVelocityBasedMode (false);
    s.setVelocityModeParameters (1.0, 1, 0.0, /*userCanPressKeyToSwap*/ true);
}

void styleSmallLabel (juce::Label& lbl, const juce::String& text, juce::Colour col)
{
    lbl.setText (text, juce::dontSendNotification);
    lbl.setJustificationType (juce::Justification::centred);
    lbl.setColour (juce::Label::textColourId, col);
    lbl.setFont (juce::Font (juce::FontOptions (10.5f, juce::Font::bold)));
    lbl.setMinimumHorizontalScale (0.6f);
}

#if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
struct MasterTubeField
{
    int index;
    std::atomic<float> MasterBusParams::* atom;
    const float* detents = nullptr;
    std::size_t count = 0;
};

const MasterTubeField* masterTubeField (int index)
{
    static constexpr MasterTubeField fields[] {
        { kParamTubeEqLfBoostGain, &MasterBusParams::eqLfBoost },
        { kParamTubeEqLfAttenGain, &MasterBusParams::eqLfAtten },
        { kParamTubeEqLfBoostFreq, &MasterBusParams::eqLfFreq,
                                  mqp::kLfBoostHz, std::size (mqp::kLfBoostHz) },
        { kParamTubeEqHfBoostGain, &MasterBusParams::eqHfBoost },
        { kParamTubeEqHfBoostFreq, &MasterBusParams::eqHfBoostFreq,
                                  mqp::kHfBoostHz, std::size (mqp::kHfBoostHz) },
        { kParamTubeEqHfBoostBandwidth, &MasterBusParams::eqHfBoostBandwidth },
        { kParamTubeEqHfAttenGain, &MasterBusParams::eqHfAtten },
        { kParamTubeEqHfAttenFreq, &MasterBusParams::eqHfAttenFreq,
                                  mqp::kHfAttenHz, std::size (mqp::kHfAttenHz) },
        { kParamTubeEqMidLowFreq, &MasterBusParams::eqMidLowFreq,
                                  mqp::kMidLowHz, std::size (mqp::kMidLowHz) },
        { kParamTubeEqMidLowPeak, &MasterBusParams::eqMidLowPeak },
        { kParamTubeEqMidDipFreq, &MasterBusParams::eqMidDipFreq,
                                  mqp::kMidDipHz, std::size (mqp::kMidDipHz) },
        { kParamTubeEqMidDip, &MasterBusParams::eqMidDip },
        { kParamTubeEqMidHighFreq, &MasterBusParams::eqMidHighFreq,
                                   mqp::kMidHighHz, std::size (mqp::kMidHighHz) },
        { kParamTubeEqMidHighPeak, &MasterBusParams::eqMidHighPeak },
        { kParamTubeEqOutputGain, &MasterBusParams::eqOutputGainDb },
    };
    const auto* field = std::find_if (std::begin (fields), std::end (fields),
                                     [index] (const auto& item) { return item.index == index; });
    return field != std::end (fields) ? field : nullptr;
}

float masterTubeValue (const MasterBusParams& params, int index)
{
    switch (index)
    {
        case kParamBypass: return params.eqEnabled.load (std::memory_order_relaxed) ? 0.0f : 1.0f;
       #if DUSKSTUDIO_HAS_MULTIQ_TUBE_RACK
        case kParamTubeEqMidEnabled: return params.eqMidEnabled.load (std::memory_order_relaxed);
        case kParamTubeEqMidIn: return params.eqMidIn.load (std::memory_order_relaxed);
       #else
        case kParamTubeEqMidEnabled: return params.eqMidEnabled.load (std::memory_order_relaxed)
                                         && params.eqMidIn.load (std::memory_order_relaxed);
       #endif
        case kParamTubeEqTubeDrive: return 0.02f;
        default: break;
    }
    const auto* field = masterTubeField (index);
    if (field == nullptr)
        return kMqParams[index].def;

    const float value = (params.*field->atom).load (std::memory_order_relaxed);
    if (field->detents == nullptr)
        return value;

    const auto* nearest = std::min_element (field->detents, field->detents + field->count,
        [value] (float a, float b) { return std::abs (a - value) < std::abs (b - value); });
    return static_cast<float> (nearest - field->detents);
}

void editMasterTube (MasterBusParams& params, int index, float value)
{
    if (! std::isfinite (value)) return;
    if (index == kParamBypass)
    {
        params.eqEnabled.store (value < 0.5f, std::memory_order_release);
        return;
    }

    if (index == kParamTubeEqMidEnabled)
    {
        const bool on = value >= 0.5f;
       #if ! DUSKSTUDIO_HAS_MULTIQ_TUBE_RACK
        if (on)
            params.eqMidIn.store (true, std::memory_order_relaxed);
       #endif
        params.eqMidEnabled.store (on, std::memory_order_relaxed);
    }
   #if DUSKSTUDIO_HAS_MULTIQ_TUBE_RACK
    else if (index == kParamTubeEqMidIn)
    {
        params.eqMidIn.store (value >= 0.5f, std::memory_order_relaxed);
    }
   #endif
    else
    {
        const auto* field = masterTubeField (index);
        if (field == nullptr) return;
        const auto& spec = kMqParams[index];
        const float bounded = std::clamp (value, spec.min, spec.max);
        const float stored = field->detents != nullptr ? field->detents[std::lround (bounded)] : bounded;
        (params.*field->atom).store (stored, std::memory_order_relaxed);
    }
    params.eqEnabled.store (true, std::memory_order_release);
}
#endif


} // namespace

MasterStripComponent::MasterStripComponent (MasterBusParams& p,
                                              Session& s,
                                              AudioEngine& e)
    : params (p), session (s), engine (e)
{
    nameLabel.setText ("MASTER", juce::dontSendNotification);
    nameLabel.setJustificationType (juce::Justification::centred);
    nameLabel.setColour (juce::Label::textColourId, juce::Colours::white);
    nameLabel.setFont (juce::Font (juce::FontOptions (14.0f, juce::Font::bold)));
    addAndMakeVisible (nameLabel);

    // Analog VU meter, fed by the post-master RMS atoms so it tracks the
    // exact stereo signal that hits the audio device with VU-style 300 ms
    // ballistics applied to the linear RMS amplitudes. Two needles (L + R).
    vuMeter = std::make_unique<AnalogVuMeter> (
        &params.meterPostMasterRmsL, &params.meterPostMasterRmsR);
    vuMeter->setRichStyle (true);
    addAndMakeVisible (*vuMeter);

    // EQ + comp section toggles + their parameter knobs. program-EQ EQP-1A
    // hardware grammar: black bakelite knobs against the teal-blue
    // chassis, with cream-stencilled labels. Knobs share `pultecBlack`;
    // labels use `pultecCream`; the eqArea background paints in
    // `pultecBlue` (see paint()).
    const auto pultecBlack = juce::Colour (0xff1a1a1c);
    const auto pultecCream = juce::Colour (0xfff0e8d0);
    const auto pultecGold  = pultecBlack;   // legacy variable name; now black
    const auto compFill    = juce::Colour (0xffa4aa9c);

    // Split EQ header: the status hitbox toggles bypass and the label opens
    // the editor. Right-clicking either side opens the section menu.
    eqHeaderBtn = std::make_unique<SplitModuleButton> ("EQ");
    eqHeaderBtn->setFramed (false);
    eqHeaderBtn->setCallbacks (
        [this] { return ! params.eqEnabled.load (std::memory_order_relaxed); },
        [this]
                        {
                            const bool now = ! params.eqEnabled.load (std::memory_order_relaxed);
                            params.eqEnabled.store (now, std::memory_order_release);
                            if (eqHeaderBtn != nullptr) eqHeaderBtn->refresh();
                        },
        [this] { openEqEditorPopup(); },
        [this] { showEqSectionMenu(); });
    eqHeaderBtn->setTooltip ("Click the status light to bypass/engage EQ; click EQ to open the editor; right-click for the EQ menu.");
    addAndMakeVisible (eqHeaderBtn.get());

    // Suffixes intentionally empty - section labels already convey the
    // unit, and a 6-char " dB"/" ms" suffix won't fit the 38-px text
    // box without truncating to "...".
    styleSmallKnob (eqLfBoost,    0.0,  10.0,   3.0, params.eqLfBoost.load(),       pultecGold, "", 1);
    styleSmallKnob (eqLfAtten,    0.0,  10.0,   3.0, params.eqLfAtten.load(),       pultecGold, "", 1);
    styleSmallKnob (eqHfBoost,    0.0,  10.0,   3.0, params.eqHfBoost.load(),       pultecGold, "", 1);
    styleSmallKnob (eqHfAtten,    0.0,  10.0,   3.0, params.eqHfAtten.load(),       pultecGold, "", 1);
    eqLfBoost.setTooltip ("program-EQ LF boost (0..10). Double-click for 3; Shift-drag for fine.");
    eqLfAtten.setTooltip ("program-EQ LF attenuate (0..10). Double-click for 3; Shift-drag for fine.");
    eqHfBoost.setTooltip ("program-EQ HF boost (0..10). Double-click for 3; Shift-drag for fine.");
    eqHfAtten.setTooltip ("program-EQ HF attenuate (0..10). Double-click for 3; Shift-drag for fine.");
    // styleSmallKnob picks the thumb colour by brightening the fill;
    // black brightened ~0.3 is too dark to read against the black knob
    // body. Override thumb to cream so the pointer reads as the white
    // stencilled indicator on a program-EQ EQP-1A knob.
    for (auto* k : { &eqLfBoost, &eqLfAtten, &eqHfBoost, &eqHfAtten })
    {
        k->setColour (juce::Slider::thumbColourId, pultecCream);
    }

    // Auto-arm the master program-EQ EQ on any band touch. EQ defaults to
    // off (Session.h) so the LED only lights once the engineer shapes
    // the sound - same UX as channel + bus EQ headers.
    auto armMasterEq = [this]
    {
        params.eqEnabled.store (true, std::memory_order_release);
        // Repaint the header so the LED reflects the auto-armed state.
        if (eqHeaderBtn != nullptr) eqHeaderBtn->refresh();
    };
    eqLfBoost   .onValueChange = [this, armMasterEq] { params.eqLfBoost     .store ((float) eqLfBoost   .getValue(), std::memory_order_relaxed); armMasterEq(); };
    eqLfAtten   .onValueChange = [this, armMasterEq] { params.eqLfAtten     .store ((float) eqLfAtten   .getValue(), std::memory_order_relaxed); armMasterEq(); };
    eqHfBoost   .onValueChange = [this, armMasterEq] { params.eqHfBoost     .store ((float) eqHfBoost   .getValue(), std::memory_order_relaxed); armMasterEq(); };
    eqHfAtten   .onValueChange = [this, armMasterEq] { params.eqHfAtten     .store ((float) eqHfAtten   .getValue(), std::memory_order_relaxed); armMasterEq(); };

    addAndMakeVisible (eqLfBoost); addAndMakeVisible (eqLfAtten);
    addAndMakeVisible (eqHfBoost); addAndMakeVisible (eqHfAtten);

    // HF Bandwidth is available in the Tube editor.

    // The strip and editor share the same frequency detents.
    auto setupStripFreqKnob = [this, armMasterEq, pultecBlack, pultecCream]
                                  (juce::Slider& k, const int* hz, int count,
                                   std::atomic<float>& atom)
    {
        k.setRange (0.0, (double) (count - 1), 1.0);
        k.setColour (juce::Slider::rotarySliderFillColourId,    pultecBlack);
        k.setColour (juce::Slider::rotarySliderOutlineColourId, juce::Colour (0xff0a0a0c));
        k.setColour (juce::Slider::thumbColourId,               pultecCream);
        k.setColour (juce::Slider::textBoxTextColourId,         pultecCream);
        k.setColour (juce::Slider::textBoxBackgroundColourId,   juce::Colours::transparentBlack);
        k.setColour (juce::Slider::textBoxOutlineColourId,      juce::Colours::transparentBlack);
        k.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 56, 14);
        // Capture hz array + count by value into the formatter so the
        // lambda stays valid after the setup helper returns.
        k.textFromValueFunction = [hz, count] (double v) -> juce::String
        {
            const int idx = jlimit (0, count - 1, (int) std::round (v));
            const int h = hz[idx];
            return h >= 1000 ? juce::String (h / 1000) + "k"
                              : juce::String (h)        + " Hz";
        };
        // Initial value: nearest discrete index for the stored atom Hz.
        const float current = atom.load (std::memory_order_relaxed);
        int bestIdx = 0;
        float bestDist = std::abs (current - (float) hz[0]);
        for (int i = 1; i < count; ++i)
        {
            const float d = std::abs (current - (float) hz[i]);
            if (d < bestDist) { bestDist = d; bestIdx = i; }
        }
        k.setValue ((double) bestIdx, juce::dontSendNotification);
        k.updateText();
        k.onValueChange = [&k, hz, count, &atom, armMasterEq]
        {
            const int idx = jlimit (0, count - 1, (int) std::round (k.getValue()));
            atom.store ((float) hz[idx], std::memory_order_relaxed);
            armMasterEq();
        };
        addAndMakeVisible (k);
    };
    static const int kLfHz[]      = { 20, 30, 60, 100 };
    static const int kHfBoostHz[] = { 3000, 4000, 5000, 8000, 10000, 12000, 16000 };
    static const int kHfAttenHz[] = { 5000, 10000, 20000 };
    setupStripFreqKnob (eqLfFreqKnob,      kLfHz,      4, params.eqLfFreq);
    setupStripFreqKnob (eqHfBoostFreqKnob, kHfBoostHz, 7, params.eqHfBoostFreq);
    setupStripFreqKnob (eqHfAttenFreqKnob, kHfAttenHz, 3, params.eqHfAttenFreq);
    eqLfFreqKnob     .setTooltip ("program-EQ LF frequency (20/30/60/100 Hz). Dragging snaps to the hardware-canonical detents.");
    eqHfBoostFreqKnob.setTooltip ("program-EQ HF boost frequency (3/4/5/8/10/12/16 kHz). Detent-snapped.");
    eqHfAttenFreqKnob.setTooltip ("program-EQ HF attenuate frequency (5/10/20 kHz). Detent-snapped.");

    styleSmallLabel (eqLfBoostLabel,     "LF BOOST", pultecCream);
    styleSmallLabel (eqLfAttenLabel,     "LF ATTEN", pultecCream);
    styleSmallLabel (eqLfFreqLabel,      "LF FREQ",  pultecCream);
    styleSmallLabel (eqHfBoostLabel,     "HF BST",   pultecCream);
    styleSmallLabel (eqHfAttenLabel,     "HF CUT",   pultecCream);
    styleSmallLabel (eqHfBoostFreqLabel, "+ FREQ",   pultecCream);
    styleSmallLabel (eqHfAttenFreqLabel, "- FREQ",   pultecCream);
    addAndMakeVisible (eqLfBoostLabel); addAndMakeVisible (eqLfAttenLabel);
    addAndMakeVisible (eqHfBoostLabel); addAndMakeVisible (eqHfAttenLabel);
    addAndMakeVisible (eqLfFreqLabel);
    addAndMakeVisible (eqHfBoostFreqLabel);
    addAndMakeVisible (eqHfAttenFreqLabel);

    compHeaderBtn = std::make_unique<SplitModuleButton> ("COMP");
    compHeaderBtn->setFramed (false);
    compHeaderBtn->setCompressorFace (CompressorFace::bus);
    compHeaderBtn->setCallbacks (
        [this] { return ! params.compEnabled.load (std::memory_order_relaxed); },
        [this]
                        {
                            const bool now = ! params.compEnabled.load (std::memory_order_relaxed);
                            params.compEnabled.store (now, std::memory_order_relaxed);
                            if (compHeaderBtn != nullptr) compHeaderBtn->refresh();
                        },
        [this] { openCompEditorPopup(); },
        [this] { showCompSectionMenu(); });
    compHeaderBtn->setTooltip ("Click the status light to bypass/engage compression; click COMP to open the editor; right-click for the COMP menu.");
    addAndMakeVisible (compHeaderBtn.get());

    CompMeterStrip::Source compSrc;
    compSrc.getInputDb     = [this]
                              {
                                  const float l = params.meterPostMasterLDb.load (std::memory_order_relaxed);
                                  const float r = params.meterPostMasterRDb.load (std::memory_order_relaxed);
                                  return std::max (l, r);
                              };
    compSrc.getGrDb        = [this] { return params.meterGrDb.load (std::memory_order_relaxed); };
    compSrc.getThresholdDb = [this] { return comp::thresholdAxisValue (params.comp, comp::kBusMode); };
    compSrc.setThresholdDb = [this] (float db)
                              {
                                  comp::applyThresholdAxisValue (params.comp, comp::kBusMode, db);
                              };
    compSrc.resetThreshold = [this]
                              {
                                  comp::resetRole (params.comp, comp::kBusMode, comp::Role::Threshold);
                              };
    compSrc.isEngaged      = [this] { return params.compEnabled.load (std::memory_order_relaxed); };
    compSrc.autoEnable     = [this]
                              {
                                  params.compEnabled.store (true, std::memory_order_relaxed);
                                  if (compHeaderBtn != nullptr) compHeaderBtn->refresh();
                              };
    compSrc.bypass         = [this]
                              {
                                  params.compEnabled.store (false, std::memory_order_relaxed);
                                  if (compHeaderBtn != nullptr) compHeaderBtn->refresh();
                              };
    // Fader-side GR LED (matches channel + bus grammar). Slim GR-only widget
    // with the threshold-drag handle on the right side, glued next to the
    // level meter. The handle travels the bus threshold's whole host range,
    // -30 dB at the bottom to +15 dB at the top, so its 0 dB default is not
    // the level meter's 0 dB tick.
    const auto busThresholdAxis = comp::thresholdAxis (comp::kBusMode);
    compSrc.floorDb        = busThresholdAxis.lo;
    compSrc.ceilingDb      = busThresholdAxis.hi;
    compMeter = std::make_unique<CompMeterStrip> (std::move (compSrc));
    compMeter->setShowInputBar (false);
    compMeter->setHandleVisible (true);
    compMeter->setHandleOnRight (true);
    addAndMakeVisible (compMeter.get());

    const auto bindCompKnob = [this, compFill] (auto& knob, auto& label, const char* caption,
                                                CompParamId id, const std::string& tooltip)
    {
        const auto& spec = compParamSpec (id);
        knob.getProperties().set ("dusk_compactValueText", true);
        styleSmallKnob (knob, spec.hostMin, spec.hostMax, spec.hostDefault, params.comp.get (id),
                        compFill, "", 0);
        knob.setRange (spec.hostMin, spec.hostMax, spec.integer ? 1.0 : 0.0);
        knob.setSkewFactor (1.0);
        knob.setDoubleClickReturnValue (true, spec.hostDefault);
        knob.textFromValueFunction = [eng = &engine, id] (double v) -> std::string
        {
            return eng->compValueText (CompStage::Bus, id, (float) v);
        };
        knob.valueFromTextFunction = [eng = &engine, &knob, id] (const auto& text)
        {
            float value = 0.0f;
            return eng->compValueFromText (CompStage::Bus, id, text.toStdString(), value)
                       ? (double) value : knob.getValue();
        };
        knob.onValueChange = [this, &knob, id] { params.comp.set (id, (float) knob.getValue()); };
        knob.setTooltip (tooltip);
        knob.updateText();
        styleSmallLabel (label, caption, compFill);
        compHeaderBtn->styleCompressorKnob (knob, label);
    };
    const auto steps = [this] (CompParamId id) { return engine.compStepsText (CompStage::Bus, id, " / "); };
    bindCompKnob (compRatio,   compRatLabel, "RAT", CompParamId::BusRatio,
                  "Master bus comp ratio (stepped: " + steps (CompParamId::BusRatio) + ").");
    SplitModuleButton::styleCompressorRatio (compRatio, compRatLabel);
    bindCompKnob (compAttack,  compAtkLabel, "ATK", CompParamId::BusAttack,
                  "Master bus comp attack (stepped: " + steps (CompParamId::BusAttack) + ").");
    bindCompKnob (compRelease, compRelLabel, "REL", CompParamId::BusRelease,
                  "Master bus comp release (stepped: " + steps (CompParamId::BusRelease) + ").");
    bindCompKnob (compMakeup, compMakLabel, "MAK", CompParamId::BusMakeup,
                  "Master bus comp make-up gain ("
                      + engine.compStepsText (CompStage::Bus, CompParamId::BusMakeup, " to ")
                      + "). Double-click for "
                      + engine.compValueText (CompStage::Bus, CompParamId::BusMakeup,
                                              compParamSpec (CompParamId::BusMakeup).hostDefault)
                      + "; Shift-drag for fine.");
    auto& threshold = compHeaderBtn->addCompressorPrimary (*this);
    bindCompKnob (threshold.knob, threshold.label, "THRESH", CompParamId::BusThreshold,
                  "Master compressor threshold. Double-click returns to the default.");
    threshold.knob.setTitle ("Master compressor threshold");
    threshold.knob.onValueChange = [this, &knob = threshold.knob]
    {
        params.comp.set (CompParamId::BusThreshold, (float) knob.getValue());
        if (! knob.returningToDefault())
        {
            params.compEnabled.store (true, std::memory_order_relaxed);
            compHeaderBtn->refresh();
        }
    };

    addAndMakeVisible (compRatio);    addAndMakeVisible (compAttack);
    addAndMakeVisible (compRelease);  addAndMakeVisible (compMakeup);

    // Compact buttons share the exact split hitboxes with the expanded
    // headers.
    eqCompactButton.setCallbacks (
        [this] { return ! params.eqEnabled.load (std::memory_order_relaxed); },
        [this]
        {
            const bool now = ! params.eqEnabled.load (std::memory_order_relaxed);
            params.eqEnabled.store (now, std::memory_order_release);
        },
        [this] { openEqEditorPopup(); },
        [this] { showEqSectionMenu(); });
    compCompactButton.setCompressorFace (CompressorFace::bus);
    compCompactButton.setCallbacks (
        [this] { return ! params.compEnabled.load (std::memory_order_relaxed); },
        [this]
        {
            const bool now = ! params.compEnabled.load (std::memory_order_relaxed);
            params.compEnabled.store (now, std::memory_order_relaxed);
        },
        [this] { openCompEditorPopup(); },
        [this] { showCompSectionMenu(); });
    eqCompactButton  .setTooltip ("Click the light to bypass/engage EQ; click EQ to open the editor; right-click for the EQ menu.");
    compCompactButton.setTooltip ("Click the light to bypass/engage compression; click COMP to open the editor; right-click for the COMP menu.");
    addChildComponent (eqCompactButton);
    addChildComponent (compCompactButton);

    addAndMakeVisible (compRatLabel); addAndMakeVisible (compAtkLabel);
    addAndMakeVisible (compRelLabel); addAndMakeVisible (compMakLabel);

    // Compact TAPE uses the same split status/editor hitboxes as EQ and COMP.
    tapeButton.setCallbacks (
        [this] { return ! params.tapeEnabled.load (std::memory_order_relaxed); },
        [this]
        {
            const bool now = ! params.tapeEnabled.load (std::memory_order_relaxed);
            params.tapeEnabled.store (now, std::memory_order_relaxed);
        },
        [this] { openTapeEditor(); },
        [this] { showTapeSectionMenu(); });
    tapeButton.setTooltip ("Click the light to bypass/engage tape; click TAPE to open the editor; right-click for the TAPE menu.");
    addChildComponent (tapeButton);

    tapeHeaderBtn = std::make_unique<SplitModuleButton> ("TAPE");
    tapeHeaderBtn->setFramed (false);
    tapeHeaderBtn->setCallbacks (
        [this] { return ! params.tapeEnabled.load (std::memory_order_relaxed); },
        [this]
        {
            const bool now = ! params.tapeEnabled.load (std::memory_order_relaxed);
            params.tapeEnabled.store (now, std::memory_order_relaxed);
        },
        [this] { openTapeEditor(); },
        [this] { showTapeSectionMenu(); });
    tapeHeaderBtn->setTooltip ("Click the light to bypass/engage tape; click TAPE to open the editor; right-click for the TAPE menu.");
    addAndMakeVisible (tapeHeaderBtn.get());
    initTapeControls();

    faderSlider.setRange (ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb, 0.1);
    faderSlider.setSkewFactorFromMidPoint (-12.0);
    faderSlider.setValue (params.faderDb.load (std::memory_order_relaxed), juce::dontSendNotification);
    faderSlider.setDoubleClickReturnValue (true, 0.0);
    // No textbox - standalone faderValueLabel below shows the value (matches
    // channel + bus strip's fader-side grammar; lets the cap fully reach the
    // slider's min / max ticks without clipping into the textbox).
    faderSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    faderSlider.setTooltip ("Master fader (-90..+12 dB). Double-click for 0 dB; Shift-drag for fine. Right-click for MIDI Learn.");
    faderSlider.setVelocityBasedMode (false);
    faderSlider.setVelocityModeParameters (1.0, 1, 0.0, true);
    auto formatFaderDb = [] (double db) -> juce::String
    {
        return (db <= -89.95) ? juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x9e"))
                              : juce::String (db, 1);
    };
    faderSlider.onValueChange = [this, formatFaderDb]
    {
        const float v = (float) faderSlider.getValue();
        params.faderDb.store (v, std::memory_order_relaxed);
        faderValueLabel.setText (formatFaderDb (v), juce::dontSendNotification);
    };
    faderSlider.onDragStart = [this]
    {
        params.faderTouched.store (true, std::memory_order_release);
    };
    faderSlider.onDragEnd = [this]
    {
        params.faderTouched.store (false, std::memory_order_release);
    };
    faderSlider.addMouseListener (this, false);
    addAndMakeVisible (faderSlider);

    // Standalone fader-value readout below the slider.
    faderValueLabel.setJustificationType (juce::Justification::centred);
    faderValueLabel.setColour (juce::Label::textColourId, juce::Colour (0xffd8d8d8));
    faderValueLabel.setColour (juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    faderValueLabel.setColour (juce::Label::outlineColourId,    juce::Colours::transparentBlack);
    faderValueLabel.setFont (juce::Font (juce::FontOptions (
        juce::Font::getDefaultMonospacedFontName(), 14.0f, juce::Font::bold)));
    faderValueLabel.setText (formatFaderDb (faderSlider.getValue()), juce::dontSendNotification);
    addAndMakeVisible (faderValueLabel);

    // Automation mode button - cycles Off / R / W / T via popup.
    // Transparent fill so the bottom row reads as plain text rather
    // than a boxed pill (matches the channel-strip auto button's
    // off-state look + the user's "no boxes around bottom labels" pass).
    autoModeButton.setTooltip ("Master automation: Off / Read / Write / Touch");
    autoModeButton.setColour (juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
    autoModeButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xff909094));
    autoModeButton.onClick = [this] { showAutoModeMenu(); };
    applyAutoMode (params.automationMode.load (std::memory_order_relaxed));
    addAndMakeVisible (autoModeButton);

    muteButton.setClickingTogglesState (true);
    muteButton.setColour (juce::TextButton::buttonOnColourId, juce::Colours::orangered);
    muteButton.setTooltip ("Mute master output");
    muteButton.setToggleState (params.mute.load (std::memory_order_relaxed),
                                juce::dontSendNotification);
    muteButton.onClick = [this]
    {
        params.mute.store (muteButton.getToggleState(), std::memory_order_release);
    };
    addAndMakeVisible (muteButton);

    monoStereoButton.setClickingTogglesState (true);
    monoStereoButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff806020));
    monoStereoButton.setTooltip ("Mono-sum the master output (L+R)*0.5 - "
                                 "for mono-compat checks. Stereo when off.");
    const bool monoInit = params.monoSum.load (std::memory_order_relaxed);
    monoStereoButton.setToggleState (monoInit, juce::dontSendNotification);
    monoStereoButton.setButtonText (monoInit ? "MONO" : "STEREO");
    monoStereoButton.onClick = [this]
    {
        const bool on = monoStereoButton.getToggleState();
        params.monoSum.store (on, std::memory_order_release);
        monoStereoButton.setButtonText (on ? "MONO" : "STEREO");
    };
    addAndMakeVisible (monoStereoButton);

    // Output meter readouts (peak dBFS + GR dB).
    auto styleReadout = [] (juce::Label& lbl, juce::Colour col)
    {
        lbl.setJustificationType (juce::Justification::centred);
        lbl.setColour (juce::Label::textColourId,        col);
        lbl.setColour (juce::Label::backgroundColourId,  juce::Colours::transparentBlack);
        // No outline - sits next to the fader textbox; the 1 px border looked
        // like the two boxes were overlapping.
        lbl.setColour (juce::Label::outlineColourId,     juce::Colours::transparentBlack);
        lbl.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(),
                                                      11.0f, juce::Font::bold)));
    };
    outputPeakLabel.setText ("-inf", juce::dontSendNotification);
    styleReadout (outputPeakLabel, juce::Colour (0xffd0d0d0));
    addAndMakeVisible (outputPeakLabel);

    startTimerHz (30);
}

MasterStripComponent::~MasterStripComponent()
{
    // See BusComponent::~BusComponent - explicit stopTimer() runs
    // before any modal / member teardown so the timer thread can't
    // fire on objects we're about to clean up.
    stopTimer();
    recordFader (false, 0.0f);
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (eqEditor != nullptr)
        eqEditor->shutdown();
    eqEditorDim.reset();
    if (tapeEditor != nullptr)
        tapeEditor->shutdown();
    tapeEditorDim.reset();
    if (compEditor != nullptr)
        compEditor->shutdown();
    compEditorDim.reset();
   #endif
}

void MasterStripComponent::initTapeControls()
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    auto& plugin = engine.getMasterBus().getTape().plugin();
    const auto& descriptors = plugin.params();
    const auto find = [&descriptors] (const char* symbol, bool output = false)
    {
        const auto it = std::find_if (descriptors.begin(), descriptors.end(), [=] (const auto& p)
        {
            return p.symbol == symbol && p.isOutput == output && ! p.isHidden;
        });
        return it == descriptors.end() ? -1 : static_cast<int> (it - descriptors.begin());
    };
    tapeInputParam   = find ("inputGain");
    tapeOutputParam  = find ("outputGain");
    tapeMachineParam = find ("tapeMachine");
    tapeLinkParam    = find ("autoComp");
    tapeEditorVuL    = find ("vuL", true);
    tapeEditorVuR    = find ("vuR", true);
    tapeSpeedParam   = find ("tapeSpeed");
    tapeBiasParam    = find ("bias");
    tapeAutoBiasParam = find ("autoCal");
    if (std::min ({ tapeInputParam, tapeOutputParam, tapeMachineParam, tapeLinkParam,
                   tapeSpeedParam, tapeBiasParam, tapeAutoBiasParam }) < 0)
        return;

    const auto& machine = descriptors[static_cast<std::size_t> (tapeMachineParam)];
    if (machine.enumValues.size() != 2) return;
    const auto& speed = descriptors[static_cast<std::size_t> (tapeSpeedParam)];
    if (speed.enumValues.empty() || speed.enumLabels.size() != speed.enumValues.size())
        return;

    const TapeColour ink (0xff282824);
    const auto bindDial = [&] (auto& slider, auto& label, int index, const char* caption,
                               const char* title, const char* id)
    {
        const auto& spec = descriptors[static_cast<std::size_t> (index)];
        const bool isBias = index == tapeBiasParam;
        const auto textBoxPosition = slider.getTextBoxPosition();
        styleSmallKnob (slider, spec.minValue, spec.maxValue, spec.defaultValue, spec.defaultValue,
                        tapeAccent (false), "", isBias ? 0 : 1);
        slider.setLookAndFeel (&tapeModuleStyle());
        slider.setTextBoxStyle (textBoxPosition, false, 48, 11);
        slider.setColour (std::decay_t<decltype (slider)>::textBoxTextColourId, ink);
        using String = std::decay_t<decltype (label.getText())>;
        slider.textFromValueFunction = [this, &plugin, index, isBias, neutral = spec.defaultValue,
                                         unit = spec.unit] (double value) -> String
        {
            if (isBias)
            {
                if (params.tape.autoCal.load (std::memory_order_relaxed)) return "AUTO";
                const auto offset = static_cast<int> (std::lround (value - neutral));
                return String (offset > 0 ? "+" : "") + String (offset) + "%";
            }
            char formatted[64] {};
            if (plugin.getParameterValueText (static_cast<std::uint32_t> (index),
                                              static_cast<float> (value), formatted, sizeof formatted))
                return formatted;
            return String (value, 1) + " " + unit;
        };
        slider.valueFromTextFunction = [&plugin, &slider, index, isBias, neutral = spec.defaultValue]
                                        (const auto& text) -> double
        {
            float value = 0.0f;
            const auto input = text.toStdString();
            if (! isBias
                && plugin.getParameterValueFromText (static_cast<std::uint32_t> (index), input.c_str(), value)
                && std::isfinite (value))
                return value;
            char* end = nullptr;
            const double parsed = std::strtod (input.c_str(), &end);
            return end != input.c_str() && std::isfinite (parsed) ? parsed + (isBias ? neutral : 0.0)
                                                                 : slider.getValue();
        };
        slider.onValueChange = [this, &slider, index]
        {
            editTapeControl (index, static_cast<float> (slider.getValue()));
        };
        slider.setTitle (title);
        slider.setTooltip (title);
        slider.setComponentID (id);
        slider.updateText();
        styleSmallLabel (label, caption, ink);
        tapeControls.addAndMakeVisible (slider);
        tapeControls.addAndMakeVisible (label);
    };
    bindDial (tapeInput, tapeInputLabel, tapeInputParam, "INPUT", "Tape input gain", "master-tape-input");
    bindDial (tapeOutput, tapeOutputLabel, tapeOutputParam, "OUTPUT", "Tape output gain", "master-tape-output");
    bindDial (tapeBias, tapeBiasLabel, tapeBiasParam, "BIAS", "Tape bias", "master-tape-bias");

    tapeGainLink.setLookAndFeel (&tapeModuleStyle());
    tapeGainLink.setClickingTogglesState (true);
    tapeGainLink.setColour (decltype (tapeGainLink)::buttonOnColourId, tapeAccent (false));
    tapeGainLink.setTitle ("Tape gain link");
    tapeGainLink.setComponentID ("master-tape-link");
    tapeGainLink.setTooltip ("Link input and output gain in opposite directions.");
    tapeGainLink.onClick = [this]
    {
        editTapeControl (tapeLinkParam, tapeGainLink.getToggleState() ? 1.0f : 0.0f);
    };
    tapeControls.addAndMakeVisible (tapeGainLink);

    const auto bindMachine = [&] (auto& button, bool american, const char* title, const char* id)
    {
        SplitModuleButton::styleEqModeButton (button);
        button.setTitle (title);
        button.setTooltip (title);
        button.setComponentID (id);
        button.onClick = [this, value = machine.enumValues[american ? 1u : 0u]]
        {
            editTapeControl (tapeMachineParam, value);
        };
        tapeControls.addAndMakeVisible (button);
    };
    bindMachine (tapeSwiss, false, "Swiss tape machine", "master-tape-swiss");
    bindMachine (tapeAmerican, true, "American tape machine", "master-tape-american");

    for (std::size_t i = 0; i < speed.enumLabels.size(); ++i)
    {
        const auto& label = speed.enumLabels[i];
        const int id = static_cast<int> (i) + 1;
        const auto suffix = label.find (" IPS");
        tapeSpeed.addItem (label.substr (0, suffix), id);
        if (label == "3.75 IPS") tapeSlowSpeedId = id;
        if (label == "15 IPS") tapeDefaultSpeedId = id;
    }
    tapeSpeed.setColour (DuskComboBox::backgroundColourId, TapeColour (0xffdedcd7));
    tapeSpeed.setColour (DuskComboBox::textColourId, ink);
    tapeSpeed.setColour (DuskComboBox::arrowColourId, ink);
    tapeSpeed.setColour (DuskComboBox::outlineColourId, TapeColour (0xff77736c));
    tapeSpeed.setTitle ("Tape speed in inches per second");
    tapeSpeed.setTooltip ("15* means the Swiss deck is running at 15 IPS while 3.75 IPS is stored.");
    tapeSpeed.setComponentID ("master-tape-speed");
    tapeSpeed.onChange = [this, &speed]
    {
        const int id = tapeSpeed.getSelectedId();
        if (id > 0 && tapeSpeed.isItemEnabled (id))
            editTapeControl (tapeSpeedParam, speed.enumValues[static_cast<std::size_t> (id - 1)]);
    };
    styleSmallLabel (tapeSpeedLabel, "SPEED (IPS)", ink);
    tapeControls.addAndMakeVisible (tapeSpeed);
    tapeControls.addAndMakeVisible (tapeSpeedLabel);

    using TapeButton = decltype (tapeAutoBias);
    tapeAutoBias.setClickingTogglesState (true);
    tapeAutoBias.setColour (TapeButton::buttonColourId, TapeColour (0xffd5d4ce));
    tapeAutoBias.setColour (TapeButton::buttonOnColourId, tapeAccent (false).darker (0.24f));
    tapeAutoBias.setColour (TapeButton::textColourOffId, ink);
    tapeAutoBias.setColour (TapeButton::textColourOnId, TapeColour (0xfff7f5f0));
    tapeAutoBias.setTitle ("Tape automatic bias");
    tapeAutoBias.setComponentID ("master-tape-auto-bias");
    tapeAutoBias.setTooltip ("Set bias automatically from the tape type and speed.");
    tapeAutoBias.onClick = [this]
    {
        editTapeControl (tapeAutoBiasParam, tapeAutoBias.getToggleState() ? 1.0f : 0.0f);
    };
    tapeControls.addAndMakeVisible (tapeAutoBias);

    tapeVuL = std::make_unique<AnalogVuMeter> (&tapeRecordLevelL);
    tapeVuR = std::make_unique<AnalogVuMeter> (&tapeRecordLevelR);
    for (auto* meter : { tapeVuL.get(), tapeVuR.get() })
    {
        // Tape Machine 2 uses a rectified envelope and a -12 dBFS sine at 0 VU.
        meter->setReferenceLevelDb (-15.92f);
        meter->setRichStyle (true);
        meter->setTapeMachineFace (true);
        tapeControls.addAndMakeVisible (*meter);
    }
    tapeVuL->setComponentID ("master-tape-record-l");
    tapeVuR->setComponentID ("master-tape-record-r");
    addChildComponent (tapeControls);

    tapeExpandButton.setTitle ("Show tape controls");
    tapeExpandButton.setTooltip ("Show tape controls");
    tapeExpandButton.setComponentID ("master-tape-expand");
    tapeExpandButton.onClick = [this]
    {
        tapeExpanded = ! tapeExpanded;
        resized();
        repaint();
    };
    addChildComponent (tapeExpandButton);
   #endif
}

 #if DUSKSTUDIO_HAS_DUSK_DSP
void MasterStripComponent::editTapeControl (int index, float value)
{
    if (index < 0 || ! std::isfinite (value)) return;
    auto& tape = engine.getMasterBus().getTape();
    if (index == tapeBiasParam && tape.sessionValue (params, tapeAutoBiasParam) > 0.5f)
        return;
    if (index == tapeOutputParam && tape.sessionValue (params, tapeLinkParam) > 0.5f)
        tape.setSessionValue (params, tapeInputParam, -value);
    else
        tape.setSessionValue (params, index, value);
    params.tapeEnabled.store (true, std::memory_order_relaxed);
    syncTapeControls();
}
 #endif

void MasterStripComponent::syncTapeControls()
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    if (! tapeControls.isVisible()) return;
    auto& tape = engine.getMasterBus().getTape();
    const auto read = [&] (int index) { return tape.sessionValue (params, index); };
    const auto recordLevel = tapeRecordLevels();
    tapeRecordLevelL.store (recordLevel[0], std::memory_order_relaxed);
    tapeRecordLevelR.store (recordLevel[1], std::memory_order_relaxed);
    tapeVuL->showStateChanged();
    tapeVuR->showStateChanged();

    const float input = read (tapeInputParam);
    const bool linked = read (tapeLinkParam) > 0.5f;
    if (! tapeInput.isMouseButtonDown())
        tapeInput.setValue (input, dontSendNotification);
    if (! tapeOutput.isMouseButtonDown())
        tapeOutput.setValue (linked ? -input : read (tapeOutputParam), dontSendNotification);
    tapeGainLink.setToggleState (linked, dontSendNotification);

    const bool automaticBias = read (tapeAutoBiasParam) > 0.5f;
    if (automaticBias || ! tapeBias.isMouseButtonDown())
        tapeBias.setValue (read (tapeBiasParam), dontSendNotification);
    if (tapeBias.isEnabled() == automaticBias)
    {
        tapeBias.setEnabled (! automaticBias);
        tapeBias.updateText();
    }
    tapeAutoBias.setToggleState (automaticBias, dontSendNotification);

    const auto& choices = tape.plugin().params()[static_cast<std::size_t> (tapeMachineParam)].enumValues;
    const bool american = std::abs (read (tapeMachineParam) - choices[1]) < 0.01f;
    if (tapeAmerican.getToggleState() != american || tapeSwiss.getToggleState() == american)
    {
        tapeSwiss.setToggleState (! american, dontSendNotification);
        tapeAmerican.setToggleState (american, dontSendNotification);
        const auto accent = tapeAccent (american);
        tapeInput.setColour (decltype (tapeInput)::rotarySliderFillColourId, accent);
        tapeOutput.setColour (decltype (tapeOutput)::rotarySliderFillColourId, accent);
        tapeBias.setColour (decltype (tapeBias)::rotarySliderFillColourId, accent);
        tapeGainLink.setColour (decltype (tapeGainLink)::buttonOnColourId, accent);
        tapeAutoBias.setColour (decltype (tapeAutoBias)::buttonOnColourId, accent.darker (0.24f));
    }
    if (tapeSlowSpeedId > 0 && tapeSpeed.isItemEnabled (tapeSlowSpeedId) != american)
        tapeSpeed.setItemEnabled (tapeSlowSpeedId, american);
    const auto& speeds = tape.plugin().params()[static_cast<std::size_t> (tapeSpeedParam)].enumValues;
    const float rawSpeed = read (tapeSpeedParam);
    const auto selected = std::find_if (speeds.begin(), speeds.end(), [rawSpeed] (float value)
    {
        return std::abs (value - rawSpeed) < 0.01f;
    });
    const auto speedId = selected == speeds.end() ? 0 : static_cast<int> (selected - speeds.begin()) + 1;
    if (! american && speedId > 0 && speedId == tapeSlowSpeedId && tapeDefaultSpeedId > 0)
    {
        const auto effectiveSpeed = tapeSpeed.getItemText (tapeDefaultSpeedId - 1) + "*";
        if (tapeSpeed.getText() != effectiveSpeed)
            tapeSpeed.setText (effectiveSpeed, dontSendNotification);
    }
    else
        tapeSpeed.setSelectedId (speedId, dontSendNotification);
   #endif
}

std::array<float, 2> MasterStripComponent::tapeRecordLevels() const noexcept
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    if (params.tapeEnabled.load (std::memory_order_relaxed))
        return builtin::tapeMachineInputVu (engine.getMasterBus().getTape().plugin());
   #endif
    return {};
}

void MasterStripComponent::layoutTapeControls()
{
    auto body = tapeControls.getLocalBounds().reduced (8, 3);
    auto deck = body.removeFromTop (kTapeDeckRowHeight);
    tapeSwiss.setBounds (deck.removeFromLeft (deck.getWidth() / 2).reduced (1, 0));
    tapeAmerican.setBounds (deck.reduced (1, 0));
    body.removeFromTop (3);

    auto settings = body.removeFromBottom (kTapeSettingsRowHeight);
    const int deficit = kTapeBodyHeight - tapeControls.getHeight();
    auto meters = body.removeFromTop (37 - deficit);
    const int width = (meters.getWidth() - 6) / 2;
    const auto leftMeter = meters.removeFromLeft (width);
    tapeVuL->setBounds (leftMeter);
    tapeVuL->setCompactScale (width < 88);
    meters.removeFromLeft (6);
    tapeVuR->setBounds (meters);
    tapeVuR->setCompactScale (meters.getWidth() < 88);
    body.removeFromTop (3);
    const int dialWidth = body.getWidth() / 3;
    const auto layoutGain = [] (auto cell, auto& knob, auto& label)
    {
        label.setBounds (cell.removeFromTop (11));
        knob.setBounds (cell);
    };
    layoutGain (body.removeFromLeft (dialWidth), tapeInput, tapeInputLabel);
    layoutGain (body.removeFromLeft (dialWidth), tapeBias, tapeBiasLabel);
    layoutGain (body, tapeOutput, tapeOutputLabel);

    static constexpr int kLinkWidth = 24;
    const int speedWidth = std::min (84, (settings.getWidth() - kLinkWidth) * 3 / 5);
    auto speed = settings.removeFromLeft (speedWidth);
    auto link = settings.removeFromLeft (kLinkWidth).reduced (1, 0);
    tapeSpeedLabel.setBounds (speed.removeFromTop (11));
    tapeSpeed.setBounds (speed);
    tapeGainLink.setBounds (link.removeFromBottom (speed.getHeight()));
    tapeAutoBias.setBounds (settings.reduced (1, 0).removeFromBottom (speed.getHeight()));
}

void MasterStripComponent::timerCallback()
{
    // Output peak per channel - fast attack, slow release; with peak-hold.
    outputL.step (params.meterPostMasterLDb.load (std::memory_order_relaxed));
    outputR.step (params.meterPostMasterRDb.load (std::memory_order_relaxed));

    // The levels above step while the strip is hidden, so its first paint after
    // showing draws them as they are; showing it refreshes the rest at once.
    if (shownInLayout (*this))
    {
        syncShownView();
    }
    else
    {
        meterGateL.forget();
        meterGateR.forget();
    }

    // The automation mode's control lock and Write/Touch capture run whether or
    // not the strip shows: MIDI, a control surface or the lane can move a
    // hidden master fader.
    const int amode = params.automationMode.load (std::memory_order_relaxed);
    applyAutoMode (amode);
    const bool isWrite = amode == (int) AutomationMode::Write;
    const bool isTouch = amode == (int) AutomationMode::Touch;
    recordFader (engine.getTransport().isPlaying()
                     && (isWrite || (isTouch && params.faderTouched.load (std::memory_order_relaxed))),
                 params.faderDb.load (std::memory_order_relaxed));
}

void MasterStripComponent::visibilityChanged()
{
    refreshForShowState();
}

void MasterStripComponent::refreshForShowState()
{
    if (shownInLayout (*this))
        syncShownView();
}

void MasterStripComponent::syncShownView()
{
    if (vuMeter != nullptr) vuMeter->showStateChanged();
    if (compMeter != nullptr) compMeter->showStateChanged();
    syncTapeControls();

    // Compact-mode button illumination - same grammar as bus + channel
    // strips. EQ + COMP pills light up when their corresponding
    // section is engaged so TIMELINE users still see at-a-glance state.
    if (compactMode)
    {
        const int eqOn   = params.eqEnabled  .load (std::memory_order_relaxed) ? 1 : 0;
        const int compOn = params.compEnabled.load (std::memory_order_relaxed) ? 1 : 0;
        if (eqOn != lastCompactEqOn)
        {
            lastCompactEqOn = eqOn;
            eqCompactButton.refresh();
        }
        if (compOn != lastCompactCompOn)
        {
            lastCompactCompOn = compOn;
            compCompactButton.refresh();
        }
    }
    {
        const int tapeOn = params.tapeEnabled.load (std::memory_order_relaxed) ? 1 : 0;
        if (tapeOn != lastTapeOn)
        {
            lastTapeOn = tapeOn;
            tapeButton.refresh();
            if (tapeHeaderBtn != nullptr) tapeHeaderBtn->refresh();
        }
    }

    // Numeric readout shows the louder of the two channels (typical mixer
    // convention - we don't have room for two separate values).
    const float maxHold = std::max (outputL.peak, outputR.peak);
    if (peakReadout.update (maxHold))
    {
        countGatedRepaint();
        outputPeakLabel.setText (peakReadout.text, juce::dontSendNotification);
    }
    if (paintedPeakColour.changed (maxHold >= -3.0f ? 2.0f : maxHold >= -12.0f ? 1.0f : 0.0f, 0.0f))
        outputPeakLabel.setColour (juce::Label::textColourId,
            maxHold >= -3.0f  ? juce::Colour (0xffff5050) :
            maxHold >= -12.0f ? juce::Colour (0xffe0c050) :
                                 juce::Colour (0xffd0d0d0));

    if (! meterArea.isEmpty())
    {
        const float span = (float) meterArea.getHeight() - 4.0f;
        const bool left  = meterGateL.changed (outputColumnDraw (outputL.displayed, outputMeterFrac (outputL.displayed), span));
        const bool right = meterGateR.changed (outputColumnDraw (outputR.displayed, outputMeterFrac (outputR.displayed), span));
        if (left || right)
        {
            countGatedRepaint();
            repaint (meterArea);
        }
    }

    // Motor-fader animate - mirrors the per-channel and per-aux pattern.
    // Master only has one automatable param. Animate whenever liveFaderDb
    // diverges and the user isn't dragging - mode-agnostic so MIDI-bound
    // master fader moves the on-screen slider in Off mode too.
    {
        const float live    = params.liveFaderDb.load (std::memory_order_relaxed);
        const bool  touched = params.faderTouched.load (std::memory_order_relaxed);
        if (! touched && std::abs (live - displayedLiveFaderDb) > 0.05f)
        {
            displayedLiveFaderDb = live;
            faderSlider.setValue (live, juce::dontSendNotification);
            faderValueLabel.setText ((live <= -89.95f) ? juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x9e"))
                                                       : juce::String (live, 1),
                                       juce::dontSendNotification);
        }
        else if (touched)
        {
            displayedLiveFaderDb = live;
        }
    }

    // Master mute / mono toggle visual sync - poll the atoms so any MIDI
    // path (or future binding target) that flips them is reflected on
    // screen. No automation lane on these so liveMute isn't needed.
    {
        const bool mute = params.mute.load (std::memory_order_relaxed);
        if (muteButton.getToggleState() != mute)
            muteButton.setToggleState (mute, juce::dontSendNotification);
    }
    {
        const bool mono = params.monoSum.load (std::memory_order_relaxed);
        if (monoStereoButton.getToggleState() != mono)
        {
            monoStereoButton.setToggleState (mono, juce::dontSendNotification);
            monoStereoButton.setButtonText (mono ? "MONO" : "STEREO");
        }
    }
    {
        const bool eqOn = params.eqEnabled.load (std::memory_order_relaxed);
        if (eqHeaderBtn != nullptr) eqHeaderBtn->refresh();   // LED reflects atom
        (void) eqOn;
    }
    if (compHeaderBtn != nullptr) compHeaderBtn->refresh();
    const float reduction = params.meterGrDb.load (std::memory_order_relaxed);
    if (compactMode)
        compCompactButton.setCompressorReduction (reduction);
    else if (compHeaderBtn != nullptr)
    {
        std::optional<float> needleDb;
       #if DUSKSTUDIO_HAS_DUSK_DSP
        auto& stage = engine.getMasterBus().getCompressor();
        needleDb = readCompressorNeedle (CompressorFace::bus, builtin::multiComp2Instance (stage.plugin()));
       #endif
        if (compHeaderBtn->setCompressorReduction (reduction, std::nullopt, needleDb))
        {
            countGatedRepaint();
            compHeaderBtn->repaintCompressorReading (*this, compArea);
        }
    }
    // Cross-surface sync: when the popup EQ editor mutates an atom, the
    // inline knob / combo lags until something else triggers a repaint.
    // Poll every atom against the inline widget and snap if the values
    // diverge AND the user isn't actively dragging that widget (so we
    // never fight a live gesture).
    auto syncKnob = [] (juce::Slider& k, float atomVal, float eps = 0.01f)
    {
        if (k.isMouseButtonDown()) return;
        if (std::abs ((float) k.getValue() - atomVal) > eps)
            k.setValue (atomVal, juce::dontSendNotification);
    };
    syncKnob (eqLfBoost,     params.eqLfBoost         .load (std::memory_order_relaxed));
    syncKnob (eqLfAtten,     params.eqLfAtten         .load (std::memory_order_relaxed));
    syncKnob (eqHfBoost,     params.eqHfBoost         .load (std::memory_order_relaxed));
    syncKnob (eqHfAtten,     params.eqHfAtten         .load (std::memory_order_relaxed));
    // HF Bandwidth is popup-only; it syncs from the atom on open.

    // Snap stepped freq knobs to nearest discrete program-EQ position so
    // popup edits / MIDI-bound writes reflect on the inline knob.
    auto syncFreqKnob = [] (juce::Slider& k, const int* hz, int count, float atomHz)
    {
        if (k.isMouseButtonDown()) return;
        int bestIdx = 0;
        float bestDist = std::abs (atomHz - (float) hz[0]);
        for (int i = 1; i < count; ++i)
        {
            const float d = std::abs (atomHz - (float) hz[i]);
            if (d < bestDist) { bestDist = d; bestIdx = i; }
        }
        if ((int) std::round (k.getValue()) != bestIdx)
            k.setValue ((double) bestIdx, juce::dontSendNotification);
    };
    static const int kLfHzPoll[]      = { 20, 30, 60, 100 };
    static const int kHfBoostHzPoll[] = { 3000, 4000, 5000, 8000, 10000, 12000, 16000 };
    static const int kHfAttenHzPoll[] = { 5000, 10000, 20000 };
    syncFreqKnob (eqLfFreqKnob,      kLfHzPoll,      4, params.eqLfFreq.load (std::memory_order_relaxed));
    syncFreqKnob (eqHfBoostFreqKnob, kHfBoostHzPoll, 7, params.eqHfBoostFreq.load (std::memory_order_relaxed));
    syncFreqKnob (eqHfAttenFreqKnob, kHfAttenHzPoll, 3, params.eqHfAttenFreq.load (std::memory_order_relaxed));
    syncCompKnobs();
}

float MasterStripComponent::outputMeterFrac (float db) const
{
    const auto& faderRange = faderSlider.getNormalisableRange();
    const double clamped = jlimit ((double) faderRange.start,
                                   (double) faderRange.end,
                                   (double) db);
    return (float) jlimit (0.0, 1.0, faderRange.convertTo0to1 (clamped));
}

void MasterStripComponent::showAutoModeMenu()
{
    juce::PopupMenu m;
    const int cur = params.automationMode.load (std::memory_order_relaxed);
    auto add = [&] (int v, const char* label)
    {
        m.addItem (v + 1, label, true, cur == v);
    };
    add ((int) AutomationMode::Off,   "Off");
    add ((int) AutomationMode::Read,  "Read");
    add ((int) AutomationMode::Write, "Write");
    add ((int) AutomationMode::Touch, "Touch");
    showContextMenu (m, autoModeButton,
                       [this] (int picked)
    {
        if (picked <= 0) return;
        setAutoMode ((AutomationMode) (picked - 1));
    });
}

void MasterStripComponent::setAutoMode (AutomationMode m)
{
    // A pass this mode change ends is spliced on the next timer tick.
    params.automationMode.store ((int) m, std::memory_order_release);
    applyAutoMode ((int) m);
}

void MasterStripComponent::applyAutoMode (int mode)
{
    faderSlider.setEnabled (mode != (int) AutomationMode::Read);
    if (mode == appliedAutoMode) return;
    appliedAutoMode = mode;
    autoModeButton.setButtonText (mode == (int) AutomationMode::Off   ? "Off"
                                   : mode == (int) AutomationMode::Read  ? "R"
                                   : mode == (int) AutomationMode::Write ? "W"
                                                                         : "T");
}

void MasterStripComponent::recordFader (bool recording, float db)
{
    auto& lane = params.automationLanes[(size_t) AutomationParam::FaderDb];
    if (recording)
    {
        const auto position = engine.getTransport().getAutomationPosition();
        const bool touch = params.automationMode.load (std::memory_order_relaxed) == (int) AutomationMode::Touch;
        faderRecorder.record (lane, position.samples, db,
                              session.tempoBpm.load (std::memory_order_relaxed),
                              position.locateSerial,
                              touch ? (std::int64_t) (engine.getCurrentSampleRate()
                                                      * AutomationPassRecorder::kTouchReturnSeconds)
                                    : 0);
    }
    else
    {
        faderRecorder.finish (lane);
    }
}

void MasterStripComponent::paint (juce::Graphics& g)
{
    // Visible gap + gold-tinted outline so the master reads as its own
    // group, separate from the bus row to its left. Larger inset (4 vs
    // the old 3) gives the frame breathing room from the inner content
    // grid so the strip stops feeling cramped against its own outline.
    auto r = getLocalBounds().toFloat().reduced (4.0f);
    g.setColour (juce::Colour (0xff202024));
    g.fillRoundedRectangle (r, 5.0f);
    g.setColour (juce::Colour (0xffd0a060));
    g.fillRoundedRectangle (r.removeFromTop (4.0f), 2.0f);
    g.setColour (juce::Colour (0xffd0a060).withAlpha (0.55f));
    g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (4.0f), 5.0f, 2.0f);

    // EQ / COMP framed bands - same grammar as channel + bus strips.
    if (! eqArea.isEmpty())
    {
        // program-EQ EQP-1A chassis blue (teal-ish) - black bakelite knobs
        // + cream stencilling read as the real-hardware grammar.
        g.setColour (juce::Colour (0xff2c5060));
        g.fillRoundedRectangle (eqArea.toFloat(), 3.0f);
        g.setColour (juce::Colour (0xff90c0d0).withAlpha (0.45f));
        g.drawRoundedRectangle (eqArea.toFloat().reduced (0.5f), 3.0f, 0.8f);

        // No section captions / vertical separator - single-column
        // stacked layout (see resized() for the row breakdown).
    }
    if (! compArea.isEmpty() && compHeaderBtn != nullptr && g.clipRegionIntersects (compArea))
        compHeaderBtn->paintCompressorFace (g, compArea);
    if (! tapeArea.isEmpty() && g.clipRegionIntersects (tapeArea))
    {
        const auto panel = tapeArea.toFloat();
        const int railHeight = tapeControls.isVisible()
            ? kTapeHeaderHeight + kTapeDeckRowHeight + 5 : kTapeHeaderHeight;
        const auto rail = panel.withHeight (static_cast<float> (railHeight));
        g.setGradientFill (TapeGradient (TapeColour (0xffd6d4ce), panel.getX(), panel.getY(),
                                        TapeColour (0xffa7a5a0), panel.getX(), panel.getBottom(), false));
        g.fillRoundedRectangle (panel, 3.0f);
        for (int y = tapeArea.getY() + railHeight + 3; y < tapeArea.getBottom() - 2; y += 3)
        {
            g.setColour (TapeColour (0x16727270));
            g.drawHorizontalLine (y, panel.getX() + 2.0f, panel.getRight() - 2.0f);
            g.setColour (TapeColour (0x26f6f5ef));
            g.drawHorizontalLine (y + 1, panel.getX() + 2.0f, panel.getRight() - 2.0f);
        }
        g.setColour (TapeColour (0xff242528));
        g.fillRoundedRectangle (rail.reduced (1.0f), 2.5f);
        g.setColour (TapeColour (0xffededdf).withAlpha (0.72f));
        g.drawRoundedRectangle (panel.reduced (0.6f), 2.5f, 0.8f);
    }

    // Stereo LED meter - two vertical bars (L | R) inside meterArea.
    if (! meterArea.isEmpty())
    {
        constexpr float kBarGap = 1.0f;

        // Meter dB -> y uses the fader's NormalisableRange (same skew,
        // same range) so "0 dB" on the meter lands at exactly the same
        // Y as the fader's "0" tick. Linear -60..+6 was the prior
        // approach and produced a visible scale mismatch with the fader.
        auto drawColumn = [&] (juce::Rectangle<float> bar, const LevelBallistics& level)
        {
            g.setColour (juce::Colour (0xff0c0c0e));
            g.fillRoundedRectangle (bar, 1.5f);
            g.setColour (juce::Colour (0xff2a2a2e));
            g.drawRoundedRectangle (bar, 1.5f, 0.6f);

            // LED-style hard zones - match the channel-strip + bus meters.
            const juce::Colour kLedGreen  (0xff20d040);
            const juce::Colour kLedYellow (0xfff0e020);
            const juce::Colour kLedRed    (0xffff2020);
            auto fracForDb = [this] (float db) { return outputMeterFrac (db); };
            auto colourForZone = [&] (int zone) -> juce::Colour
            {
                return zone == 2 ? kLedRed : zone == 1 ? kLedYellow : kLedGreen;
            };

            const auto draw = outputColumnDraw (level.displayed, fracForDb (level.displayed),
                                                bar.getHeight() - 4.0f);
            if (draw.fill.shown)
            {
                const float fillH = draw.fill.px;
                const float x = bar.getX() + 1.5f;
                const float w = bar.getWidth() - 3.0f;
                const float yFillTop = bar.getBottom() - 2.0f - fillH;
                const float yFillBot = bar.getBottom() - 2.0f;
                const auto fillRect = juce::Rectangle<float> (x, yFillTop, w, fillH);

                const auto tipCol = colourForZone (draw.fillZone);
                g.setColour (tipCol.withAlpha (0.20f));
                g.fillRoundedRectangle (fillRect.expanded (1.5f), 2.0f);
                g.setColour (tipCol.withAlpha (0.10f));
                g.fillRoundedRectangle (fillRect.expanded (3.0f), 3.0f);

                const float yRedTop    = bar.getBottom() - 2.0f - fracForDb ( 5.0f) * (bar.getHeight() - 4.0f);
                const float yYellowTop = bar.getBottom() - 2.0f - fracForDb (-5.0f) * (bar.getHeight() - 4.0f);

                auto fillBand = [&] (float top, float bottom, juce::Colour col)
                {
                    if (bottom <= top) return;
                    g.setColour (col);
                    g.fillRect (juce::Rectangle<float> (x, top, w, bottom - top));
                };
                fillBand (std::max (yFillTop, bar.getY()),
                            std::min (yRedTop, yFillBot),
                            kLedRed);
                fillBand (std::max (yFillTop, yRedTop),
                            std::min (yYellowTop, yFillBot),
                            kLedYellow);
                fillBand (std::max (yFillTop, yYellowTop),
                            yFillBot,
                            kLedGreen);
            }
        };

        const auto fullBar = meterArea.toFloat();
        const float colW   = (fullBar.getWidth() - kBarGap) * 0.5f;
        drawColumn (juce::Rectangle<float> (fullBar.getX(), fullBar.getY(),
                                              colW, fullBar.getHeight()),
                     outputL);
        drawColumn (juce::Rectangle<float> (fullBar.getX() + colW + kBarGap, fullBar.getY(),
                                              colW, fullBar.getHeight()),
                     outputR);
    }

    // Fader dB scale labels - track-3 grammar, drawn LEFT of the slider's
    // track (no separate carved column). Same kFaderTicks set as channel +
    // bus strips so the entire mixer reads identically.
    {
        const auto& range = faderSlider.getNormalisableRange();
        const auto sliderB = faderSlider.getBounds().toFloat();
        const float trackCx = sliderB.getCentreX();
        const float trackW  = std::min (4.0f, sliderB.getWidth() * 0.18f);
        const float trackLx = trackCx - trackW * 0.5f;
        constexpr float kSharedXOver = 24.0f;
        const float labelRight = trackLx - kSharedXOver - 6.0f;

        for (const auto& t : kFaderTicks)
        {
            if (t.db < range.start - 0.01f || t.db > range.end + 0.01f) continue;
            const float y = faderYForDb (faderSlider, t.db);
            const bool isZero   = (std::abs (t.db) < 0.01f);
            const bool isBottom = (t.db <= -89.0f);

            g.setColour (isZero ? juce::Colour (0xffffffff)
                                : juce::Colour (0xffb8b8c0));
            // ∞ renders visually smaller than the digits at a given point size,
            // so upsize it to match their height.
            const juce::Font font (juce::FontOptions (isBottom ? 16.0f : 10.5f, juce::Font::plain));
            g.setFont (font);
            const juce::String label = isBottom ? juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x9e"))   /* ∞ = -inf dB / fully off */
                                                : juce::String (t.label);
            const float ascent  = font.getAscent();
            const float descent = font.getDescent();
            const float baselineY = y + (ascent - descent) * 0.5f - 2.0f;
            const float textW = juce::GlyphArrangement::getStringWidth (font, label);
            g.drawSingleLineText (label,
                                    (int) std::lround (labelRight - textW),
                                    (int) std::lround (baselineY),
                                    juce::Justification::left);
        }
    }
}

void MasterStripComponent::setCompactMode (bool compact)
{
    if (compactMode == compact) return;
    compactMode = compact;

    // Reset the repaint caches so the newly visible button variant refreshes
    // on the next timer tick even when its section state has not changed.
    lastCompactEqOn   = -1;
    lastCompactCompOn = -1;
    lastTapeOn        = -1;

    const bool sec = ! compact;
    if (eqHeaderBtn != nullptr) eqHeaderBtn->setVisible (sec);
    eqLfBoost   .setVisible (sec);  eqLfBoostLabel.setVisible (sec);
    eqLfAtten   .setVisible (sec);  eqLfAttenLabel.setVisible (sec);
    eqHfBoost   .setVisible (sec);  eqHfBoostLabel.setVisible (sec);
    eqHfAtten   .setVisible (sec);  eqHfAttenLabel.setVisible (sec);
    eqLfFreqKnob     .setVisible (sec);  eqLfFreqLabel     .setVisible (sec);
    eqHfBoostFreqKnob.setVisible (sec);  eqHfBoostFreqLabel.setVisible (sec);
    eqHfAttenFreqKnob.setVisible (sec);  eqHfAttenFreqLabel.setVisible (sec);
    if (compHeaderBtn != nullptr)
    {
        compHeaderBtn->setVisible (sec);
        if (auto* threshold = compHeaderBtn->compressorPrimary())
        {
            threshold->knob.setVisible (sec);
            threshold->label.setVisible (sec);
        }
    }
    compRatio   .setVisible (sec);  compRatLabel.setVisible (sec);
    compAttack  .setVisible (sec);  compAtkLabel.setVisible (sec);
    compRelease .setVisible (sec);  compRelLabel.setVisible (sec);
    compMakeup  .setVisible (sec);  compMakLabel.setVisible (sec);

    eqCompactButton  .setVisible (compact);
    compCompactButton.setVisible (compact);

    // TAPE: compact and regular layouts use equivalent split buttons.
    tapeButton.setVisible (compact);
    if (tapeHeaderBtn != nullptr) tapeHeaderBtn->setVisible (sec);

    resized();
    repaint();
}

void MasterStripComponent::setCompactVu (bool compact)
{
    if (compactVu == compact) return;
    compactVu = compact;
    resized();
}

void MasterStripComponent::resized()
{
    // Inner content inset of 6 px sits 2 px inside the 4 px outer-frame
    // inset - enough gutter to keep knobs/labels off the frame, light
    // enough to not steal noticeable layout room.
    auto area = getLocalBounds().reduced (6);
    area.removeFromTop (6);
    nameLabel.setBounds (area.removeFromTop (20));
    area.removeFromTop (3);

    // Bottom row: M / STEREO / Auto compressed onto a single 24 px row
    // (was 24+2+16+4 = 46 px). Frees ~22 px for the fader.
    {
        auto bottomBtns = area.removeFromBottom (24);
        const int third = bottomBtns.getWidth() / 3;
        muteButton      .setBounds (bottomBtns.removeFromLeft (third).reduced (1));
        autoModeButton  .setBounds (bottomBtns.removeFromLeft (third).reduced (1));
        monoStereoButton.setBounds (bottomBtns.reduced (1));
        area.removeFromBottom (4);
    }

    const auto vuBounds = SplitModuleButton::outputVuBounds (area, compactVu);
    if (vuMeter != nullptr)
        vuMeter->setBounds (vuBounds);

    if (compactMode)
    {
        eqCompactButton.setBounds (area.removeFromTop (20).reduced (4, 0));
        eqArea = {};
        area.removeFromTop (4);
        const int compHeight = SplitModuleButton::compactCompressorHeight (area.getWidth() - 8);
        compCompactButton.setBounds (area.removeFromTop (compHeight).reduced (4, 0));
        compArea = {};
        area.removeFromTop (6);
    }
    else
    {
    {
        static constexpr int kCaptionH   = 10;
        static constexpr int kKnobBlockH = 38;
        static constexpr int kRowGap     = 2;
        static constexpr int kEqSectionH = 20 + 2 + 2 * (kCaptionH + kKnobBlockH) + kRowGap;
        eqArea = area.removeFromTop (kEqSectionH);
        area.removeFromTop (3);
        auto s = eqArea;
        if (eqHeaderBtn != nullptr) eqHeaderBtn->setBounds (s.removeFromTop (20).reduced (4, 0));
        else                         s.removeFromTop (20);
        s.removeFromTop (2);

        {
            auto lbl  = s.removeFromTop (kCaptionH);
            auto knob = s.removeFromTop (kKnobBlockH);
            const int colW = lbl.getWidth() / 3;
            eqLfBoostLabel.setBounds (lbl .removeFromLeft (colW));
            eqLfAttenLabel.setBounds (lbl .removeFromLeft (colW));
            eqLfFreqLabel .setBounds (lbl);
            eqLfBoost     .setBounds (knob.removeFromLeft (colW));
            eqLfAtten     .setBounds (knob.removeFromLeft (colW));
            eqLfFreqKnob  .setBounds (knob);
            s.removeFromTop (kRowGap);
        }

        {
            auto lbl  = s.removeFromTop (kCaptionH);
            auto knob = s.removeFromTop (kKnobBlockH);
            const int colW = lbl.getWidth() / 4;
            eqHfBoostLabel     .setBounds (lbl .removeFromLeft (colW));
            eqHfBoostFreqLabel .setBounds (lbl .removeFromLeft (colW));
            eqHfBoost          .setBounds (knob.removeFromLeft (colW));
            eqHfBoostFreqKnob  .setBounds (knob.removeFromLeft (colW));
            eqHfAttenLabel     .setBounds (lbl .removeFromLeft (colW));
            eqHfAttenFreqLabel .setBounds (lbl);
            eqHfAtten          .setBounds (knob.removeFromLeft (colW));
            eqHfAttenFreqKnob  .setBounds (knob);
        }
    }
    compArea = area.removeFromTop (SplitModuleButton::kCompressorFaceHeight);
    if (compHeaderBtn != nullptr)
    {
        compHeaderBtn->setBounds (SplitModuleButton::compressorHeaderBounds (compArea));
        if (auto* threshold = compHeaderBtn->compressorPrimary())
            SplitModuleButton::layoutCompressorKnob (
                SplitModuleButton::compressorControlCell (compArea, 0, 4), threshold->knob, threshold->label);
    }
    SplitModuleButton::layoutCompressorKnob (
        SplitModuleButton::compressorControlCell (compArea, 1, 4), compAttack, compAtkLabel);
    SplitModuleButton::layoutCompressorKnob (
        SplitModuleButton::compressorControlCell (compArea, 2, 4), compRelease, compRelLabel);
    SplitModuleButton::layoutCompressorKnob (
        SplitModuleButton::compressorControlCell (compArea, 3, 4), compMakeup, compMakLabel);
    SplitModuleButton::layoutCompressorRatio (compArea, compRatio, compRatLabel);
    area.removeFromTop (6);
    } // end !compactMode EQ + COMP branch

    const int tapeRowH = compactMode ? 20 : kTapeHeaderHeight;
    const auto tapeRow = area.removeFromTop (tapeRowH);
    const bool hasTapeControls = ! compactMode && tapeVuL != nullptr;
    // Leave room for the fader's scale, cap and numerical readout even when
    // the strip is just above the automatic compact-mode threshold.
    static constexpr int kMinFaderSpace = 145;
    const int availableTapeHeight = area.getHeight() - kMinFaderSpace;
    const bool canExpand = hasTapeControls && availableTapeHeight >= kMinTapeBodyHeight;
    const bool expanded = canExpand && tapeExpanded;
    tapeExpandButton.setVisible (hasTapeControls);
    tapeExpandButton.setEnabled (canExpand);
    tapeExpandButton.setButtonText (expanded ? "-" : "+");
    tapeExpandButton.setTitle (expanded ? "Hide tape controls" : "Show tape controls");
    tapeExpandButton.setTooltip (canExpand ? (expanded ? "Hide tape controls" : "Show tape controls")
                                          : "Increase the strip height to show tape controls");
    if (compactMode)
    {
        tapeArea = {};
        tapeButton.setBounds (tapeRow.reduced (4, 0));
    }
    else if (tapeHeaderBtn != nullptr)
    {
        tapeArea = tapeRow;
        auto header = tapeRow.reduced (4, 2);
        static constexpr int kExpandWidth = 22;
        if (hasTapeControls)
            tapeExpandButton.setBounds (header.removeFromRight (kExpandWidth).reduced (1));
        tapeHeaderBtn->setLabelCentreOffset (hasTapeControls ? kExpandWidth / 2 : 0);
        tapeHeaderBtn->setBounds (header);
        if (expanded)
        {
            const auto body = area.removeFromTop (std::min (kTapeBodyHeight, availableTapeHeight));
            tapeArea = tapeArea.getUnion (body);
            tapeControls.setBounds (body);
            layoutTapeControls();
        }
    }
    tapeControls.setVisible (expanded);
    syncTapeControls();

    // Extra headroom below the tape row so the "GR" caption painted
    // above the gain-reduction meter doesn't collide with the gear
    // button. The caption sits at meterY - 9 px in paint(); 12 px of
    // breathing room keeps it clear and gives the strip a quieter
    // visual break between the comp/tape band and the fader/meter band.
    area.removeFromTop (12);

    // Output-peak readout sits under the meter, in the same horizontal band
    // as the fader's value label, so it costs no extra vertical height. GR
    // stays graphical - the GR LED bar communicates it without a number.
    outputPeakLabel.setVisible (true);

    // Scale labels are painted to the left of the slider track, without a separate column.
    constexpr int kMeterW          = 16;
    constexpr int kGrLedW          = 20;
    constexpr int kMeterToGrGap    = 1;
    constexpr int kFaderToMeterGap = 1;
    constexpr int kFaderColW       = 50;
    constexpr int kFaderValueH     = 18;   // standalone value label below the slider

    // The master strip has no bus column or pan knob to balance against, so
    // the old right-pinned layout left a large dead gap on the left. Centre
    // the cluster; lay it out L->R: fader, level meter, GR LED.
    const int kClusterW = kFaderColW + kFaderToMeterGap + kMeterW
                        + kMeterToGrGap + kGrLedW;
    const int leftMargin = std::max (0, (area.getWidth() - kClusterW) / 2);
    area.removeFromLeft (leftMargin);

    auto faderColArea = area.removeFromLeft (kFaderColW);
    area.removeFromLeft (kFaderToMeterGap);
    meterArea = area.removeFromLeft (kMeterW);
    area.removeFromLeft (kMeterToGrGap);
    auto compMeterCol = area.removeFromLeft (kGrLedW);

    // Trim meter top so it lines up with the slider's +6 tick - same grammar
    // as channel + bus strips. Bottom trimmed to match the fader's bottom
    // (kFaderValueH + 8 value-label reserve) so the meter doesn't overhang
    // past the "off" tick.
    const int meterTopY = faderColArea.getY() + (int) duskstudio::kFaderTrackPad;
    meterArea = meterArea.withTop (meterTopY)
                          .withTrimmedBottom (kFaderValueH + 8);

    // Slider bottom trimmed for the standalone value label.
    auto sliderBounds = faderColArea.withTrimmedBottom (kFaderValueH + 8);
    faderSlider.setBounds (sliderBounds);

    faderValueLabel.setBounds (sliderBounds.getX(),
                                 sliderBounds.getBottom() + 6,
                                 sliderBounds.getWidth(),
                                 kFaderValueH);

    // Output-peak readout centred under the meter cluster (meter + GR LED
    // columns).
    outputPeakLabel.setBounds (meterArea.getX(),
                                 meterArea.getBottom() + 4,
                                 compMeterCol.getRight() - meterArea.getX(),
                                 kFaderValueH);

    // compMeter top aligned with level meter's 0 dB tick (10 px caption
    // reserve above grBarArea pulled into account). Same math as channel
    // + bus strips.
    if (compMeter != nullptr)
    {
        // Match the level-meter draw mapping (fader's NormalisableRange)
        // so the GR threshold handle anchors on the visible 0 dB tick.
        const auto& faderRange = faderSlider.getNormalisableRange();
        const float zeroFrac = (float) faderRange.convertTo0to1 (0.0);
        const int zeroY = meterArea.getBottom() - 1
                        - (int) std::lround (zeroFrac * (float) (meterArea.getHeight() - 2));
        constexpr int kGrCaptionReserve = 10;
        const int compTop = zeroY - kGrCaptionReserve;
        compMeter->setBounds (compMeterCol.withY (compTop)
                                          .withHeight (meterArea.getBottom() - compTop));
    }
}

#if DUSKSTUDIO_HAS_NATIVE_UI
imgui::DafEditorHost::Geometry MasterStripComponent::tapeEditorGeometry()
{
    auto* const topLevel = getTopLevelComponent();
    if (topLevel == nullptr)
        return {};

    auto& plugin = engine.getMasterBus().getTape().plugin();
    const int designWidth = (int) plugin.editorWidth();
    const int designHeight = (int) plugin.editorHeight();
    if (designWidth < 2 || designHeight < 2)
        return {};

    // The editor opens at its own size and is scaled down, never cropped, when the
    // window cannot hold it.
    const auto window = topLevel->getLocalBounds();
    const double fit = std::min (
        1.0, std::min ((double) std::max (0, window.getWidth() - 16) / designWidth,
                       (double) std::max (0, window.getHeight() - 16) / designHeight));
    const auto logical = embedscale::centredChildBounds (
        *topLevel, (int) std::lround (designWidth * fit),
        (int) std::lround (designHeight * fit));

    if (tapeEditorDim != nullptr)
    {
        tapeEditorDim->setBounds (topLevel->getLocalBounds());
        tapeEditorDim->setNativeChildArea (logical.expanded (1));
    }

    auto geometry = embedscale::childGeometryFor (*topLevel, logical);
    geometry.scale *= fit;
    return { geometry.x, geometry.y, geometry.width, geometry.height, geometry.scale };
}

void MasterStripComponent::finishTapeEditorClose()
{
    tapeEditorDim.reset();
    tapeEditorHider.restore();
    if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
        target->grabKeyboardFocus();
}
#endif

void MasterStripComponent::openTapeEditor()
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    showDuskAlert (*this, "Tape",
                   "The tape editor needs the native UI, which this build was made without.");
   #else
    if (isTapeEditorOpen())
    {
        closeTapeEditor();
        return;
    }
    closeEqEditor();

    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr) topLevel = this;
    const auto parentHandle = embedscale::nativeParentHandle (*topLevel);
    if (parentHandle == 0)
    {
        showDuskAlert (*topLevel, "Tape",
                       "The editor cannot open: the main window is not ready.");
        return;
    }

    if (auto hook = EmbeddedModal::beforeModalShown())
        hook();

    if (tapeEditor == nullptr)
    {
        tapeEditor = std::make_unique<imgui::DafEditorHost> (
            "tape-editor", "The tape editor", imgui::firstFrameMarkerPath ("tape-editor"));

        // The engine owns the master tape for the life of the application, so
        // the editor never outlives the plug-in it draws.
        imgui::DafEditorHost::Unit unit;
        unit.createEditor = [this] (std::uintptr_t parent, std::uint32_t width,
                                    std::uint32_t height, double scale,
                                    builtin::DafEditorCallbacks callbacks,
                                    std::string& error)
        {
            // The stage stops running in bypass, leaving its last record level in the donor.
            callbacks.usePluginDirectAccess = false;
            const builtin::MasterTapeEditorScope editorScope;
            return engine.getMasterBus().getTape().plugin()
                       .createEditor (parent, width, height, scale, std::move (callbacks), error);
        };
        unit.paramCount = [this]
            { return (int) engine.getMasterBus().getTape().plugin().params().size(); };
        unit.paramValue = [this] (int index)
        {
            if (index == tapeEditorVuL || index == tapeEditorVuR)
                return tapeRecordLevels()[index == tapeEditorVuL ? 0u : 1u];
            return engine.getMasterBus().getTape().sessionValue (params, index);
        };
        // Working any control but the power switch engages the tape, so dialling
        // it in never needs a separate engage click.
        unit.setParam = [this] (int index, float value)
        {
            const auto& tape = engine.getMasterBus().getTape();
            tape.setSessionValue (params, index, value);
            if (! tape.isEngageParam (index))
                params.tapeEnabled.store (true, std::memory_order_relaxed);
        };
        unit.noteTouched = [this] (int index)
        {
            if (! engine.getMasterBus().getTape().isEngageParam (index))
                params.tapeEnabled.store (true, std::memory_order_relaxed);
        };
        tapeEditor->setUnit (std::move (unit));

        // Raw `this`: the strip owns the host and shuts it down before its own
        // teardown, so none of these outlives the strip.
        imgui::DafEditorHost::Callbacks callbacks;
        callbacks.closed = [this] { finishTapeEditorClose(); };
        callbacks.gestureEnded = []
        {
            if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
                target->grabKeyboardFocus();
        };
        callbacks.geometry = [this] { return tapeEditorGeometry(); };
        tapeEditor->setCallbacks (std::move (callbacks));
    }

    tapeEditorDim = std::make_unique<DimOverlay> (0.28f);
    tapeEditorDim->setBounds (topLevel->getLocalBounds());
    tapeEditorDim->onClick = [this] { closeTapeEditor(); };
    topLevel->addAndMakeVisible (tapeEditorDim.get());
    tapeEditorHider.hideUnder (*topLevel, { tapeEditorDim.get() });

    const auto geometry = tapeEditorGeometry();
    if (geometry.width >= 2 && geometry.height >= 2
        && tapeEditor->open (parentHandle, geometry))
        return;

    tapeEditorDim.reset();
    tapeEditorHider.restore();
    const auto& why = tapeEditor->lastOpenFailure();
    showDuskAlert (*topLevel, "Tape",
                   why.empty() ? "The editor cannot open on this display backend."
                               : why.c_str());
   #endif
}

void MasterStripComponent::closeTapeEditor()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (tapeEditor != nullptr && tapeEditor->isOpen())
        tapeEditor->close();
   #endif
}

bool MasterStripComponent::isTapeEditorOpen() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return tapeEditor != nullptr && tapeEditor->isOpen();
   #else
    return false;
   #endif
}

bool MasterStripComponent::tapeEditorDrawnForScenario() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return isTapeEditorOpen() && tapeEditor->hasRenderedFrame();
   #else
    return false;
   #endif
}

bool MasterStripComponent::tapeEditForScenario (const std::string& paramSymbol, float value)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (! isTapeEditorOpen())
        return false;
    const auto& tapeParams = engine.getMasterBus().getTape().plugin().params();
    for (std::size_t i = 0; i < tapeParams.size(); ++i)
        if (tapeParams[i].symbol == paramSymbol)
            return tapeEditor->editForScenario ((int) i, value);
    return false;
   #else
    (void) paramSymbol;
    (void) value;
    return false;
   #endif
}

void MasterStripComponent::captureTapeEditor (const std::string& capturePath)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // A partial file, or one left by an earlier run, would still be converted
    // into a manual figure.
    if (! isTapeEditorOpen() || ! tapeEditor->hasRenderedFrame())
    {
        std::remove (capturePath.c_str());
        std::fprintf (stderr, "[capture] the tape editor had not drawn a frame for %s\n",
                      capturePath.c_str());
        return;
    }

    if (! duskstudio::platform::captureNativeWindowToPpm (tapeEditor->nativeWindow(),
                                                          capturePath))
    {
        std::remove (capturePath.c_str());
        std::fprintf (stderr, "[capture] could not read the tape editor back to %s\n",
                      capturePath.c_str());
    }
   #else
    (void) capturePath;
   #endif
}

void MasterStripComponent::mouseDown (const juce::MouseEvent& e)
{
    // Right-click on the master fader opens the MIDI Learn menu.
    if (e.eventComponent == &faderSlider && e.mods.isPopupMenu())
    {
        midilearn::showLearnMenu (faderSlider, session,
                                    MidiBindingTarget::MasterFader);
        return;
    }
    // Tape pill left-click opens the editor via onClick now; no need
    // for a right-click route here.
    juce::Component::mouseDown (e);
}

void MasterStripComponent::openEqEditorPopup()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
    if (isEqEditorOpen())
    {
        closeEqEditor();
        return;
    }
    closeTapeEditor();
    closeCompEditorPopup();
    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr) topLevel = this;
    const auto parent = embedscale::nativeParentHandle (*topLevel);
    if (parent == 0)
    {
        showDuskAlert (*topLevel, "Master EQ", "The editor cannot open: the main window is not ready.");
        return;
    }

    if (auto hook = EmbeddedModal::beforeModalShown())
        hook();

    if (eqEditor == nullptr)
    {
        eqEditor = std::make_unique<imgui::DafEditorHost> (
            "master-tube-editor", "The Master EQ editor", imgui::firstFrameMarkerPath ("master-tube-editor"));
        imgui::DafEditorHost::Unit unit;
        unit.createEditor = [this] (std::uintptr_t nativeParent, std::uint32_t width,
                                    std::uint32_t height, double scale,
                                    builtin::DafEditorCallbacks callbacks, std::string&)
        {
            return builtin::createMasterTubeEditor (nativeParent, width, height, scale,
                                                    engine.getTimelineSampleRate(), eqEditorGraphShown,
                                                    std::move (callbacks));
        };
        unit.paramCount = [] { return kParamCount; };
        unit.paramValue = [this] (int index) { return masterTubeValue (params, index); };
        unit.setParam = [this] (int index, float value) { editMasterTube (params, index, value); };
        eqEditor->setUnit (std::move (unit));

        imgui::DafEditorHost::Callbacks callbacks;
        callbacks.closed = [this]
        {
            eqEditorDim.reset();
            eqEditorHider.restore();
            if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
                target->grabKeyboardFocus();
        };
        callbacks.gestureEnded = []
        {
            if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
                target->grabKeyboardFocus();
        };
        callbacks.geometry = [this] { return eqEditorGeometry(); };
        eqEditor->setCallbacks (std::move (callbacks));
    }

    eqEditorGraphShown = false;
    eqEditorDim = std::make_unique<DimOverlay> (kEditorDimAlpha);
    eqEditorDim->setBounds (topLevel->getLocalBounds());
    eqEditorDim->onClick = [this] { closeEqEditor(); };
    topLevel->addAndMakeVisible (eqEditorDim.get());
    eqEditorHider.hideUnder (*topLevel, { eqEditorDim.get() });
    if (eqEditor->open (parent, eqEditorGeometry()))
        return;

    eqEditorDim.reset();
    eqEditorHider.restore();
    const auto& why = eqEditor->lastOpenFailure();
    showDuskAlert (*topLevel, "Master EQ",
                   why.empty() ? "The editor cannot open on this display backend." : why.c_str());
   #else
    showDuskAlert (*this, "Master EQ", "The Tube editor needs the built-in native UI.");
   #endif
}

void MasterStripComponent::closeEqEditor()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (isEqEditorOpen())
        eqEditor->close();
   #endif
}

bool MasterStripComponent::isEqEditorOpen() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return eqEditor != nullptr && eqEditor->isOpen();
   #else
    return false;
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
imgui::DafEditorHost::Geometry MasterStripComponent::eqEditorGeometry()
{
    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr) return {};
    const auto [width, height] = builtin::masterTubeEditorDesignSize (eqEditorGraphShown);
    const auto fitted = embedscale::fittedChildGeometry (*topLevel, width, height);
    if (eqEditorDim != nullptr)
    {
        eqEditorDim->setBounds (topLevel->getLocalBounds());
        eqEditorDim->setNativeChildArea (fitted.logical.expanded (1));
    }
    const auto& g = fitted.geometry;
    return { g.x, g.y, g.width, g.height, g.scale };
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_UI
imgui::DafEditorHost::Geometry MasterStripComponent::compEditorGeometry()
{
    auto* const topLevel = getTopLevelComponent();
    if (topLevel == nullptr || compEditor == nullptr)
        return {};
    const auto fitted = embedscale::fittedChildGeometry (*topLevel, (int) compEditor->designWidth(),
                                                         (int) compEditor->designHeight());
    if (compEditorDim != nullptr)
    {
        compEditorDim->setBounds (topLevel->getLocalBounds());
        compEditorDim->setNativeChildArea (fitted.logical.expanded (1));
    }
    const auto& g = fitted.geometry;
    return { g.x, g.y, g.width, g.height, g.scale };
}

void MasterStripComponent::finishCompEditorClose()
{
    compEditorDim.reset();
    compEditorHider.restore();
    if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
        target->grabKeyboardFocus();
}
#endif

void MasterStripComponent::openCompEditorPopup()
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    showDuskAlert (*this, "Compressor",
                   "The compressor editor needs the native UI, which this build was made without.");
   #else
    if (isCompEditorOpen())
    {
        closeCompEditorPopup();
        return;
    }
    closeEqEditor();

    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr) topLevel = this;
    const auto parentHandle = embedscale::nativeParentHandle (*topLevel);
    if (parentHandle == 0)
    {
        showDuskAlert (*topLevel, "Compressor",
                       "The compressor editor cannot open: the main window is not ready.");
        return;
    }

    // Closes the tape editor, or any other native editor, along with the notepad.
    if (auto hook = EmbeddedModal::beforeModalShown())
        hook();

    if (compEditor == nullptr)
    {
        // The master face engages the compressor from its threshold handle
        // only; its knobs leave the switch alone, and so do the editor's.
        imgui::CompEditorTarget binding;
        binding.comp = &params.comp;
        binding.engaged = &params.compEnabled;
        binding.engagedOnlyBy = comp::roleParam (comp::kBusMode, comp::Role::Threshold).id;
        compEditor = std::make_unique<imgui::CompEditorHost> (
            [this]() -> MultiCompStage& { return engine.getMasterBus().getCompressor(); }, binding);

        // Raw `this`: the strip owns the host and shuts it down before its own
        // teardown, so none of these outlives the strip.
        imgui::DafEditorHost::Callbacks callbacks;
        callbacks.closed = [this] { finishCompEditorClose(); };
        callbacks.gestureEnded = []
        {
            if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
                target->grabKeyboardFocus();
        };
        callbacks.geometry = [this] { return compEditorGeometry(); };
        compEditor->setCallbacks (std::move (callbacks));
    }

    compEditorDim = std::make_unique<DimOverlay> (kEditorDimAlpha);
    compEditorDim->setBounds (topLevel->getLocalBounds());
    compEditorDim->onClick = [this] { closeCompEditorPopup(); };
    topLevel->addAndMakeVisible (compEditorDim.get());
    compEditorHider.hideUnder (*topLevel, { compEditorDim.get() });

    const auto geometry = compEditorGeometry();
    if (geometry.width >= 2 && geometry.height >= 2 && compEditor->open (parentHandle, geometry))
        return;

    compEditorDim.reset();
    compEditorHider.restore();
    const auto& why = compEditor->lastOpenFailure();
    showDuskAlert (*topLevel, "Compressor",
                   why.empty() ? "The compressor editor cannot open on this display backend."
                               : why.c_str());
   #endif
}

void MasterStripComponent::closeCompEditorPopup()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (compEditor != nullptr && compEditor->isOpen())
        compEditor->close();
   #endif
}

bool MasterStripComponent::isCompEditorOpen() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return compEditor != nullptr && compEditor->isOpen();
   #else
    return false;
   #endif
}

void MasterStripComponent::showEqSectionMenu()
{
    juce::PopupMenu menu;
    menu.addItem (10, "Reset EQ");
    menu.addSeparator();
    menu.addItem (11, "Open editor...");
    juce::Component& anchor = compactMode ? (juce::Component&) eqCompactButton
                                          : (juce::Component&) *eqHeaderBtn;
    showContextMenu (menu, anchor,
        [safeThis = juce::Component::SafePointer<MasterStripComponent> (this)] (int chosen)
        {
            auto* self = safeThis.getComponent();
            if (self == nullptr) return;
            if (chosen == 10) self->resetEqSection();
            else if (chosen == 11) self->openEqEditorPopup();
        });
}

void MasterStripComponent::showCompSectionMenu()
{
    juce::PopupMenu menu;
    menu.addItem (10, "Reset comp");
    menu.addSeparator();
    menu.addItem (11, "Open editor...");
    juce::Component& anchor = compactMode ? (juce::Component&) compCompactButton
                                          : (juce::Component&) *compHeaderBtn;
    showContextMenu (menu, anchor,
        [safeThis = juce::Component::SafePointer<MasterStripComponent> (this)] (int chosen)
        {
            auto* self = safeThis.getComponent();
            if (self == nullptr) return;
            if (chosen == 10) self->resetCompSection();
            else if (chosen == 11) self->openCompEditorPopup();
        });
}

void MasterStripComponent::showTapeSectionMenu()
{
    juce::PopupMenu menu;
    menu.addItem (11, "Open editor...");
    juce::Component& anchor = compactMode ? (juce::Component&) tapeButton
                                          : (juce::Component&) *tapeHeaderBtn;
    showContextMenu (menu, anchor,
        [safeThis = juce::Component::SafePointer<MasterStripComponent> (this)] (int chosen)
        {
            auto* self = safeThis.getComponent();
            if (self == nullptr) return;
            if (chosen == 11) self->openTapeEditor();
        });
}

void MasterStripComponent::resetEqSection()
{
    // Replays each EQ knob's double-click return value through its live
    // onValueChange path (no new defaults). Restore the engaged state after -
    // the knobs auto-arm on change, but a reset shouldn't toggle the EQ on.
    const bool wasEnabled = params.eqEnabled.load (std::memory_order_relaxed);
    auto reset = [] (juce::Slider& s)
    {
        if (s.isDoubleClickReturnEnabled())
            s.setValue (s.getDoubleClickReturnValue(), juce::sendNotificationSync);
    };
    reset (eqLfBoost);  reset (eqLfAtten);
    reset (eqHfBoost);  reset (eqHfAtten);
    reset (eqLfFreqKnob);
    reset (eqHfBoostFreqKnob);
    reset (eqHfAttenFreqKnob);
    static const MasterBusParams defaults;
    params.eqHfBoostBandwidth.store (defaults.eqHfBoostBandwidth.load(), std::memory_order_relaxed);
    params.eqOutputGainDb.store (defaults.eqOutputGainDb.load(), std::memory_order_relaxed);
    params.eqMidEnabled.store (defaults.eqMidEnabled.load(), std::memory_order_relaxed);
    params.eqMidIn.store (defaults.eqMidIn.load(), std::memory_order_relaxed);
    params.eqMidLowFreq.store (defaults.eqMidLowFreq.load(), std::memory_order_relaxed);
    params.eqMidLowPeak.store (defaults.eqMidLowPeak.load(), std::memory_order_relaxed);
    params.eqMidDipFreq.store (defaults.eqMidDipFreq.load(), std::memory_order_relaxed);
    params.eqMidDip.store (defaults.eqMidDip.load(), std::memory_order_relaxed);
    params.eqMidHighFreq.store (defaults.eqMidHighFreq.load(), std::memory_order_relaxed);
    params.eqMidHighPeak.store (defaults.eqMidHighPeak.load(), std::memory_order_relaxed);
    params.eqEnabled.store (wasEnabled, std::memory_order_release);
    if (eqHeaderBtn != nullptr) eqHeaderBtn->refresh();
}

// Every Bus-mode control, the threshold handle's included, back to the
// plug-in's default, the compressor engaged or bypassed as it was.
void MasterStripComponent::resetCompSection()
{
    params.comp.resetToDefaults (CompStage::Bus);
    syncCompKnobs();
    if (compMeter != nullptr) compMeter->repaint();
    if (compHeaderBtn != nullptr) compHeaderBtn->refresh();
}

// The master compressor editor, a MIDI binding and a reset all write the
// CompParams directly, so the knobs follow them here, a knob held by the mouse
// left alone.
void MasterStripComponent::syncCompKnobs()
{
    const auto& c = params.comp;
    auto sync = [&c] (auto& knob, CompParamId id)
    {
        const double target = c.get (id);
        if (knob.isMouseButtonDown() || std::abs (knob.getValue() - target) < 1.0e-4) return;
        knob.setValue (target, juce::dontSendNotification);
    };
    sync (compRatio,   CompParamId::BusRatio);
    sync (compAttack,  CompParamId::BusAttack);
    sync (compRelease, CompParamId::BusRelease);
    sync (compMakeup,  CompParamId::BusMakeup);
    if (auto* threshold = compHeaderBtn->compressorPrimary())
        sync (threshold->knob, CompParamId::BusThreshold);
}
} // namespace duskstudio
