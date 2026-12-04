#include "ChannelStripComponent.h"
#include "CompBypassLed.h"
#include "DuskContextMenu.h"
#include "DuskFileBrowser.h"
#include "DuskLabelEditor.h"
#include "DuskStudioLookAndFeel.h"
#include "EqKnobTravel.h"
#if DUSKSTUDIO_HAS_NATIVE_UI
 #include "NativeEditorEmbedScale.h"
 #include "imgui/BuiltinUnitView.h"
 #include "imgui/DuskPanelWindow.h"
 #include "imgui/SfzRepositoryView.h"
#endif
#include "DimOverlay.h"
#include "EmbeddedModal.h"
#include "HardwareInsertEditor.h"
#include "PluginPickerHelpers.h"
#include "TrackMeterSource.h"
#include "../engine/CompModeMap.h"
#include "../foundation/DesktopLaunch.h"
#if DUSKSTUDIO_HAS_NATIVE_CLAP
  #include "ClapPluginEditorComponent.h"   // Linux-only native CLAP editor
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
  #include "Lv2PluginEditorComponent.h"    // Linux-only native LV2 editor (suil)
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
  #include "Vst3PluginEditorComponent.h"   // Linux-only native VST3 editor (IPlugView)
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
  #include "AuPluginEditorComponent.h"
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
  #include "multisample/DuskMultisampleEditor.h"
  #include "multisample/SfzLibraryPanel.h"
  #include "../engine/multisample/AriaBank.h"
#endif
#include "DuskAlerts.h"
#include "FreezeDialog.h"
#include "../engine/AudioEngine.h"
#include "../engine/PluginSlot.h"
#include "../engine/PluginManager.h"
#if DUSKSTUDIO_HAS_DUSK_DSP
 #include "../engine/builtin/DafPlugin.h"
 #include <DuskAccessBridge.hpp>
#endif
#include "../engine/hosting/NativeRestorePolicy.h"
#include "PlatformWindowing.h"
#include "../session/ParamEditAction.h"
#include "../session/RegionEditActions.h"
#include "AuxSendText.h"
#include "imgui/ChannelEqLegend.h"
#if DUSKSTUDIO_HAS_DUSK_DSP
 #include "imgui/ChannelEqDafEditor.h"
 #if DUSKSTUDIO_HAS_NATIVE_UI
  #include "../engine/builtin/daf/MultiQChannelEditor.h"
 #endif
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <cstdio>

#if DUSKSTUDIO_HAS_DUSK_DSP
DUSK_ACCESS_DECL (float, multiCompGetInputLevel);
#endif

namespace duskstudio
{
static_assert (kAuxSendKnobOffDb <= ChannelStripParams::kAuxSendMinDb
                   && kAuxSendKnobOffDb >= ChannelStripParams::kAuxSendMinDb,
               "the send captions call the knob's bottom end stop OFF");

namespace
{
using EqMode = ChannelStripParams::EqMode;
constexpr int kEqBandHeadingHeight = 16;
constexpr int kEqRegularBandControlHeight = 34;
constexpr int kEqCompactBandControlHeight = 47;
constexpr int kEqLegendHeight = 13;
constexpr int kEqFilterHeight = 36;
// Stated once rather than ten times: the strip's default control fill.
const juce::Colour kControlBackground { 0xff202024 };
// A switch that is off reads the same on every button, and one that is on
// lights the section lamps' green. ARM keeps record red.
const juce::Colour kControlOffText { 0xff8a8a92 };
const juce::Colour kControlLit { 0xff60d060 };

} // namespace


namespace
{
constexpr const char* kPeerBoundStandardVst3EditorTag =
    "dusk_peerBoundStandardVst3Editor";

// clamp with jlimit's argument order (lo, hi, value).
template <typename T>
inline T jlimit (T lo, T hi, T value) noexcept { return std::clamp (value, lo, std::max (lo, hi)); }

template <typename Editor, typename Instance>
bool attachNativePluginEditor (Editor& editor,
                               Instance& instance,
                               juce::Component& alertParent,
                               hosting::NativeEditorFormat format,
                               const std::string& pluginName)
{
    juce::String error;
    const bool attached = editor.attach (instance, error);
    return hosting::enforceNativeEditorAttachPolicy (
        attached, format, pluginName, std::string (error.toRawUTF8()),
        [] (const std::string& line)
        {
            std::fputs (line.c_str(), stderr);
            std::fputc ('\n', stderr);
        },
        [&alertParent] (const std::string& title, const std::string& message)
        {
            showDuskAlert (alertParent,
                           juce::String::fromUTF8 (title.c_str()),
                           juce::String::fromUTF8 (message.c_str()));
        });
}

struct BandSpec
{
    const char* rowName;
    juce::Colour accent;          // 4K-palette band color
    float freqMin, freqMax, freqDefault;
    std::atomic<float>* (*gainPtr) (ChannelStripParams&);
    ChannelStripParams::EqFreq freq;
    EqKnob freqKnob;
    // qPtr is non-null for bell-only mid bands (HM, LM). Shelf bands (HF, LF)
    // leave it null and get a 2-knob row instead of 3.
    std::atomic<float>* (*qPtr)    (ChannelStripParams&) = nullptr;
};

static const std::array<BandSpec, 4>& bandSpecs()
{
    static const std::array<BandSpec, 4> specs {{
        { "HF", juce::Colour (sslEqColors::kHfRed),    ChannelStripParams::kHfFreqMin, ChannelStripParams::kHfFreqMax,
            ChannelStripParams::kHfFreqDefault,
            [] (ChannelStripParams& s) -> std::atomic<float>* { return &s.hfGainDb; },
            ChannelStripParams::EqFreq::Hf, EqKnob::HfFreq },
        { "HM", juce::Colour (sslEqColors::kHmGreen),  ChannelStripParams::kHmFreqMin, ChannelStripParams::kHmFreqMax,
            ChannelStripParams::kHmFreqDefault,
            [] (ChannelStripParams& s) -> std::atomic<float>* { return &s.hmGainDb; },
            ChannelStripParams::EqFreq::Hm, EqKnob::HmFreq,
            [] (ChannelStripParams& s) -> std::atomic<float>* { return &s.hmQ; } },
        { "LM", juce::Colour (sslEqColors::kLmBlue),   ChannelStripParams::kLmFreqMin, ChannelStripParams::kLmFreqMax,
            ChannelStripParams::kLmFreqDefault,
            [] (ChannelStripParams& s) -> std::atomic<float>* { return &s.lmGainDb; },
            ChannelStripParams::EqFreq::Lm, EqKnob::LmFreq,
            [] (ChannelStripParams& s) -> std::atomic<float>* { return &s.lmQ; } },
        { "LF", juce::Colour (sslEqColors::kLfBlack),  ChannelStripParams::kLfFreqMin, ChannelStripParams::kLfFreqMax,
            ChannelStripParams::kLfFreqDefault,
            [] (ChannelStripParams& s) -> std::atomic<float>* { return &s.lfGainDb; },
            ChannelStripParams::EqFreq::Lf, EqKnob::LfFreq },
    }};
    return specs;
}

void styleCompactKnob (juce::Slider& k, juce::Colour fill)
{
    k.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    k.setColour (juce::Slider::rotarySliderFillColourId, fill);
    k.setColour (juce::Slider::rotarySliderOutlineColourId, juce::Colour (0xff404048));
}

constexpr std::array kChannelCompFaces { CompressorFace::opto, CompressorFace::fet, CompressorFace::vca };

void enableValueLabel (juce::Slider& k, const juce::String& suffix, int decimals,
                       bool compactText = false)
{
    // readOnly=false so single-click on the value text opens an inline
    // editor and the user can type a precise value. Background + outline
    // stay transparent so the value reads as a plain number against the
    // strip's tinted section bands rather than a boxed-in textbox.
    if (compactText)
        k.getProperties().set ("dusk_compactValueText", true);
    k.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 56, compactText ? 12 : 14);
    k.setTextValueSuffix (suffix);
    k.setNumDecimalPlacesToDisplay (decimals);
    k.setColour (juce::Slider::textBoxTextColourId,       juce::Colour (0xffd8d8d8));
    k.setColour (juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    k.setColour (juce::Slider::textBoxOutlineColourId,    juce::Colours::transparentBlack);
    k.setColour (juce::Slider::textBoxHighlightColourId,  juce::Colour (0xff404048));
}

// Format a frequency in Hz, switching to "1.2k" notation above 1 kHz and
// dropping a trailing ".0" so integer kHz values stay short ("2k", "8k")
// instead of "2.0k" / "8.0k". Tight-strip-friendly.
inline std::string formatFrequency (double hz)
{
    if (hz >= 1000.0)
    {
        const double khz = hz / 1000.0;
        if (std::abs (khz - std::round (khz)) < 0.05)
            return dusk::text::format ("%dk", (int) std::round (khz));
        return dusk::text::format ("%.1fk", khz);
    }
    return dusk::text::format ("%d", (int) std::round (hz));
}

// What a filter knob reads: a converted older session can hold a filter past
// the knob's range, where it keeps playing while the knob rests on its end
// stop.
inline double shownFrequency (double knob, float held, double lo, double hi)
{
    return (knob <= lo && held < lo) || (knob >= hi && held > hi) ? (double) held : knob;
}

// Format an EQ band gain in dB, dropping ".0" on integer values so "0" / "-2"
// / "+12" fit in narrow textboxes instead of "0.0" / "-2.0" / "+12.0".
inline std::string formatBandGain (double db)
{
    const double rounded = std::round (db);
    if (std::abs (db - rounded) < 0.05)
    {
        const int idb = (int) rounded;
        return dusk::text::format (idb > 0 ? "+%d" : "%d", idb);
    }
    return dusk::text::format ("%.1f", db);
}
} // namespace

ChannelStripComponent::ChannelStripComponent (int idx, Track& t, Session& s,
                                                PluginSlot& slot, AudioEngine& eng)
    : trackIndex (idx), track (t), session (s), pluginSlot (slot), engine (eng)
{
    // Accessibility floor: screen readers announce the strip as
    // "Track N" instead of the default "Component". Description
    // surfaces in extended-info readers.
    setTitle ("Track " + juce::String (idx + 1));
    setDescription ("Channel strip for track " + juce::String (idx + 1));

    // Listen for engine-side MIDI device-list rebuilds (USB hot-plug
    // refresh) so the dropdown stays in sync with the live device list.
    engine.addChangeCallback (this, [this]
    {
        rebuildMidiInputDropdown();
        rebuildMidiOutputDropdown();
    });

    nameLabel.setText (track.name, juce::dontSendNotification);
    nameLabel.setJustificationType (juce::Justification::centred);
    nameLabel.setColour (juce::Label::textColourId, juce::Colours::white);
    nameLabel.setFont (juce::Font (juce::FontOptions (13.0f, juce::Font::bold)));
    nameLabel.setEditable (false, true, false);  // single-click no, double-click YES, no submit-on-empty
    disableLabelEditorPopup (nameLabel);
    nameLabel.setTooltip ("Double-click to rename, right-click for colour");
    nameLabel.addMouseListener (this, false);
    nameLabel.onTextChange = [this]
    {
        auto txt = nameLabel.getText().trim();
        if (txt.isEmpty()) txt = juce::String (trackIndex + 1);
        nameLabel.setText (txt, juce::dontSendNotification);
        const auto name = txt.toStdString();
        if (name == track.name) return;
        const auto oldName = track.name;
        auto& um = engine.getUndoManager();
        um.beginNewTransaction ("Track name");
        um.perform (new ParamEditAction (
            [&s = session, idx = trackIndex, name]    { s.track (idx).name = name; },
            [&s = session, idx = trackIndex, oldName] { s.track (idx).name = oldName; }));
    };
    addAndMakeVisible (nameLabel);

    // Every frequency value box that can emit "k" notation needs the matching
    // parser. The stock numeric-prefix parser reads "8k" as 8 Hz. Filters also
    // accept their displayed OFF text and map it to the appropriate sentinel.
    const auto parseFrequencyText = [] (const auto& raw, double offValue)
    {
        auto text = raw.trim().toLowerCase();
        if (text == "off") return offValue;
        if (text.endsWith ("hz")) text = text.dropLastCharacters (2).trimEnd();
        const bool isKhz = text.endsWithChar ('k');
        if (isKhz) text = text.dropLastCharacters (1);
        return text.getDoubleValue() * (isKhz ? 1000.0 : 1.0);
    };

    const auto filterWhite = juce::Colour (sslEqColors::kFilterWhite);

    hpfKnob.setRange (ChannelStripParams::kHpfMinHz, ChannelStripParams::kHpfMaxHz, 1.0);
    hpfKnob.setSkewFactorFromMidPoint (80.0);
    hpfKnob.setDoubleClickReturnValue (true, ChannelStripParams::kHpfOffHz);
    hpfKnob.setTooltip ("HPF cutoff (turn fully down to bypass)");
    hpfKnob.setTitle ("High-pass frequency");
    hpfKnob.setHelpText ("Channel high-pass filter cutoff, in hertz; OFF when fully down.");
    styleCompactKnob (hpfKnob, filterWhite);
    enableValueLabel (hpfKnob, "", 0, true);
    // OFF follows the switch, not the knob: a converted older session can
    // leave a filter on at its OFF end, where it still plays.
    sampleFilter (shownHpf, track.strip.hpfEnabled, track.strip.hpfFreq);
    hpfKnob.textFromValueFunction = [this] (double v)
    {
        if (! shownHpf.enabled) return std::string ("OFF");
        return formatFrequency (shownFrequency (v, shownHpf.held,
                                                ChannelStripParams::kHpfMinHz, ChannelStripParams::kHpfMaxHz));
    };
    hpfKnob.valueFromTextFunction = [parseFrequencyText] (const auto& text)
    {
        return parseFrequencyText (text, ChannelStripParams::kHpfOffHz);
    };
    hpfKnob.setValue (track.strip.hpfFreq.load (std::memory_order_relaxed), juce::dontSendNotification);
    hpfKnob.updateText();
    hpfKnob.onValueChange = [this] { onHpfKnobChanged(); };
    hpfKnob.addMouseListener (this, false);
    addAndMakeVisible (hpfKnob);

    lpfKnob.setRange (ChannelStripParams::kLpfMinHz, ChannelStripParams::kLpfMaxHz, 1.0);
    lpfKnob.setSkewFactorFromMidPoint (8000.0);
    lpfKnob.setDoubleClickReturnValue (true, ChannelStripParams::kLpfOffHz);
    lpfKnob.setTooltip ("LPF cutoff (turn fully up to bypass)");
    lpfKnob.setTitle ("Low-pass frequency");
    lpfKnob.setHelpText ("Channel low-pass filter cutoff, in hertz; OFF when fully up.");
    styleCompactKnob (lpfKnob, filterWhite);
    enableValueLabel (lpfKnob, "", 0, true);
    sampleFilter (shownLpf, track.strip.lpfEnabled, track.strip.lpfFreq);
    lpfKnob.textFromValueFunction = [this] (double v)
    {
        if (! shownLpf.enabled) return std::string ("OFF");
        return formatFrequency (shownFrequency (v, shownLpf.held,
                                                ChannelStripParams::kLpfMinHz, ChannelStripParams::kLpfMaxHz));
    };
    lpfKnob.valueFromTextFunction = [parseFrequencyText] (const auto& text)
    {
        return parseFrequencyText (text, ChannelStripParams::kLpfOffHz);
    };
    lpfKnob.setValue (track.strip.lpfFreq.load (std::memory_order_relaxed), juce::dontSendNotification);
    lpfKnob.updateText();
    lpfKnob.onValueChange = [this] { onLpfKnobChanged(); };
    addAndMakeVisible (lpfKnob);

    const auto setupFilterSwitch = [this] (auto& button, auto& enabled, const char* title, const char* id)
    {
        button.setClickingTogglesState (true);
        button.setTitle (title);
        button.setTooltip (title);
        button.setComponentID (id);
        button.onClick = [this, &enabled]
        {
            const bool on = ! enabled.load (std::memory_order_relaxed);
            enabled.store (on, std::memory_order_relaxed);
            if (on) track.strip.eqEnabled.store (true, std::memory_order_release);
            refreshEqSwitches();
            refreshEqGraph();
            eqHeaderBtn->refresh();
        };
        addAndMakeVisible (button);
    };
    setupFilterSwitch (hpfSwitch, track.strip.hpfEnabled, "Enable high-pass filter", "channel-eq-hpf");
    setupFilterSwitch (lpfSwitch, track.strip.lpfEnabled, "Enable low-pass filter", "channel-eq-lpf");

    const auto setupTypeButton = [this] (auto& button, EqMode mode, const char* id, const char* tooltip)
    {
        SplitModuleButton::styleEqModeButton (button);
        button.setTooltip (tooltip);
        button.setComponentID (id);
        button.onClick = [this, mode]
        {
            track.strip.setEqMode (mode);
            refreshEqSwitches();
            refreshEqGraph();
        };
        addAndMakeVisible (button);
    };
    setupTypeButton (eqDigitalButton, EqMode::Digital, "channel-eq-type-digital", "Multi-Q 2 Digital");
    setupTypeButton (eqETypeButton, EqMode::EType, "channel-eq-type-e", "E-Type (brown)");
    setupTypeButton (eqGTypeButton, EqMode::GType, "channel-eq-type-g", "G-Type (black)");
    refreshEqSwitches();

    eqGraphButton.setComponentID ("channel-eq-graph-toggle");
    eqGraphButton.onClick = [this]
    {
        if (timelineExpanded)
            timelineEqControlsExpanded = ! timelineEqControlsExpanded;
        else
            showEqGraph = ! showEqGraph;
        resized();
        repaint();
    };
    addAndMakeVisible (eqGraphButton);

    //  EQ region 
    // Split EQ header: the left status hitbox toggles bypass while the right
    // label hitbox opens the editor. Right-click anywhere opens the EQ menu.
    eqHeaderBtn = std::make_unique<SplitModuleButton> ("EQ");
    eqHeaderBtn->setFramed (false);
    eqHeaderBtn->setCallbacks (
        [this] { return ! track.strip.eqEnabled.load (std::memory_order_relaxed); },
        [this]
        {
            const bool now = ! track.strip.eqEnabled.load (std::memory_order_relaxed);
            track.strip.eqEnabled.store (now, std::memory_order_release);
            if (eqHeaderBtn != nullptr) eqHeaderBtn->refresh();
        },
        [this] { openEqEditorPopup(); },
        [this] { showEqSectionMenu(); });
    eqHeaderBtn->setTooltip ("Click the status light to bypass/engage EQ; click EQ to open the editor; right-click for the EQ menu.");
    eqHeaderBtn->setAccessibilityTitle ("EQ enable");
    eqHeaderBtn->setHelpText ("Enables or disables the channel EQ section.");
    addAndMakeVisible (eqHeaderBtn.get());

    // COMP region
    // COMP uses the same split grammar. The label continues to surface the
    // selected OPTO/FET/VCA mode while remaining the editor hitbox.
    compModeButton = std::make_unique<SplitModuleButton> ("COMP");
    compModeButton->setFramed (false);
    compModeButton->setCallbacks (
        [this] { return ! track.strip.compEnabled.load (std::memory_order_relaxed); },
        [this] { setCompEnabled (! track.strip.compEnabled.load (std::memory_order_relaxed)); },
        [this] { openCompEditorPopup(); },
        [this] { showCompSectionMenu(); });
    compModeButton->setTooltip ("Click the status light to bypass/engage compression; click COMP to open the editor; right-click for the COMP menu.");
    addAndMakeVisible (compModeButton.get());

    // Every knob is one of Multi-Comp 2's own controls: it travels the
    // plug-in's host range, double-click returns it to the plug-in's default
    // and it reads as the plug-in prints the value.
    auto setupCompKnob = [this] (juce::Slider& k, juce::Label& label, const char* labelText,
                                 CompParamId id, const std::string& tooltip)
    {
        const auto& spec = compParamSpec (id);
        k.setRange (spec.hostMin, spec.hostMax, spec.integer ? 1.0 : 0.0);
        k.setValue (track.strip.comp.get (id), juce::dontSendNotification);
        k.setDoubleClickReturnValue (true, spec.hostDefault);
        k.setTooltip (tooltip);
        // Accessibility (H4): the tooltip is the help text spoken on focus or
        // hover; labelText (e.g. "MAK", "ATK") is the role name spoken before
        // the value, which is the plug-in's own text through
        // textFromValueFunction.
        k.setTitle (labelText);
        k.setHelpText (tooltip);
        // Keep the value and its unit visible in the narrow compressor cells.
        k.getProperties().set ("dusk_compactValueText", true);
        enableValueLabel (k, "", 0);
        k.textFromValueFunction = [eng = &engine, id] (double v) -> std::string
        {
            return eng->compValueText (CompStage::Strip, id, (float) v);
        };
        k.valueFromTextFunction = [eng = &engine, &k, id] (const auto& text)
        {
            float value = 0.0f;
            return eng->compValueFromText (CompStage::Strip, id, text.toStdString(), value)
                       ? (double) value : k.getValue();
        };
        k.onValueChange = [this, &k, id]
        {
            track.strip.comp.set (id, (float) k.getValue());
            armCompOnUserEdit();
        };
        k.updateText();

        label.setText (labelText, juce::dontSendNotification);
        label.setJustificationType (juce::Justification::centred);
        label.setFont (juce::Font (juce::FontOptions (9.0f, juce::Font::bold)));
        compModeButton->styleCompressorKnob (k, label, id == CompParamId::FetRatio);
    };

    const auto setupPrimary = [this, &setupCompKnob] (CompressorFace face, int mode,
                                                      const char* legend, const char* name,
                                                      const char* tooltip)
    {
        const auto id = comp::roleParam (mode, comp::Role::Threshold).id;
        auto& primary = compModeButton->addCompressorPrimary (*this, face);
        setupCompKnob (primary.knob, primary.label, legend, id, tooltip);
        primary.knob.setTitle (name);
        primary.knob.addMouseListener (this, false);
        primary.knob.onValueChange = [this, &knob = primary.knob, id]
        {
            track.strip.comp.set (id, (float) knob.getValue());
            if (! knob.returningToDefault()) armCompOnUserEdit();
        };
    };

    compModeButton->setCompressorFace (CompressorFace::opto);
    setupPrimary (CompressorFace::opto, comp::kOptoMode, "PEAK REDUCTION", "Peak Reduction",
                  "Peak reduction of the optical compressor. Double-click returns to the default.");
    setupCompKnob (optoGainKnob, optoGainLabel, "GAIN", CompParamId::OptoGain,
                   "Gain after the optical cell. Double-click returns to unity.");
    // The makeup knob of every mode routes to the same logical MIDI Learn
    // target, so one binding follows the user's mode switches.
    optoGainKnob.addMouseListener (this, false);
    addAndMakeVisible (optoGainKnob);     addAndMakeVisible (optoGainLabel);

    optoLimitButton.setClickingTogglesState (true);
    optoLimitButton.setToggleState (track.strip.comp.get (CompParamId::OptoLimit) > 0.5f,
                                     juce::dontSendNotification);
    optoLimitButton.setButtonText (optoLimitButton.getToggleState() ? "LIMIT" : "COMPRESS");
    optoLimitButton.setTitle ("Compress / Limit");
    SplitModuleButton::styleOptoLimitSwitch (optoLimitButton);
    optoLimitButton.setTooltip ("Switch between Compress and Limit");
    optoLimitButton.onClick = [this]
    {
        const bool nowOn = optoLimitButton.getToggleState();
        track.strip.comp.set (CompParamId::OptoLimit, nowOn ? 1.0f : 0.0f);
        optoLimitButton.setButtonText (nowOn ? "LIMIT" : "COMPRESS");
        // Only arm the comp when the user is ENGAGING limit, not when
        // they're disengaging it. Toggling a sub-feature off shouldn't
        // imply "user wants the comp engaged".
        if (nowOn) armCompOnUserEdit();
    };
    addAndMakeVisible (optoLimitButton);

    compModeButton->setCompressorFace (CompressorFace::fet);
    setupPrimary (CompressorFace::fet, comp::kFetMode, "INPUT", "Input",
                  "Input drive into the FET compressor. Double-click returns to the default.");
    setupCompKnob (fetRatioKnob, fetRatioLabel, "RATIO", CompParamId::FetRatio,
                   "FET ratio: " + engine.compStepsText (CompStage::Strip, CompParamId::FetRatio, " / "));
    fetRatioKnob.setTextBoxStyle (decltype (fetRatioKnob)::NoTextBox, true, 0, 0);
    fetRatioKnob.setTitle ("FET ratio");
    fetRatioKnob.setHelpText ("FET compressor ratio: 4 to 1, 8 to 1, 12 to 1, 20 to 1, or All-buttons-in mode.");
    setupCompKnob (fetAttackKnob,  fetAttackLabel,  "ATTACK", CompParamId::FetAttack,
                   "Attack, " + engine.compStepsText (CompStage::Strip, CompParamId::FetAttack, " to ") + "; higher is faster.");
    setupCompKnob (fetReleaseKnob, fetReleaseLabel, "RELEASE", CompParamId::FetRelease,
                   "Release, " + engine.compStepsText (CompStage::Strip, CompParamId::FetRelease, " to ") + "; higher is faster.");
    setupCompKnob (fetOutputKnob,  fetOutputLabel,  "OUTPUT", CompParamId::FetOutput, "Output gain (dB)");
    fetOutputKnob.addMouseListener (this, false);
    addAndMakeVisible (fetRatioKnob);   addAndMakeVisible (fetRatioLabel);
    addAndMakeVisible (fetAttackKnob);  addAndMakeVisible (fetAttackLabel);
    addAndMakeVisible (fetReleaseKnob); addAndMakeVisible (fetReleaseLabel);
    addAndMakeVisible (fetOutputKnob);  addAndMakeVisible (fetOutputLabel);

    compModeButton->setCompressorFace (CompressorFace::vca);
    setupPrimary (CompressorFace::vca, comp::kVcaMode, "THRESH", "Threshold",
                  "VCA compressor threshold. Double-click returns to the default.");
    setupCompKnob (vcaRatioKnob,  vcaRatioLabel,  "COMPRESSION", CompParamId::VcaCompression,
                   "Compression, read as the ratio it sets: "
                       + engine.compStepsText (CompStage::Strip, CompParamId::VcaCompression, " to ") + ".");
    setupCompKnob (vcaOutputKnob, vcaOutputLabel, "OUTPUT", CompParamId::VcaOutput, "Output gain (dB)");
    vcaOutputKnob.addMouseListener (this, false);
    addAndMakeVisible (vcaRatioKnob);    addAndMakeVisible (vcaRatioLabel);
    addAndMakeVisible (vcaOutputKnob);   addAndMakeVisible (vcaOutputLabel);

    // Vertical comp metering with threshold drag-handle (Mixbus-style).
    compMeter = std::make_unique<CompMeterStrip> (track);
    {
        compMeter->setShowInputBar (false);
        compMeter->setHandleVisible (true);   // pure-GR + handle stays
        // Handle on the RIGHT side of the GR bar - keeps the bar's left
        // edge clean against the main meter glued to it on the left.
        compMeter->setHandleOnRight (true);
        // Lock the threshold-drag range to the level-meter scale's visible
        // range so the triangle handle's y position is 1:1 with the fader
        // scale in VCA: drag to -18 dB and the handle sits on the "-18" tick.
        // Opto's peak reduction and FET's input drive run the same travel,
        // least at the top.
        compMeter->setRangeDb (-60.0f, 0.0f);
        // Right-click on the handle offers the threshold's MIDI Learn.
        compMeter->addMouseListener (this, false);
    }
    {
        for (auto& l : auxIndexLabels) l.setVisible (true);
        for (auto& k : auxKnobs)       if (k != nullptr) k->setVisible (true);
        for (auto& l : auxKnobLabels)  l.setVisible (true);
    }
    addAndMakeVisible (compMeter.get());

    startTimerHz (30);

    for (size_t i = 0; i < bandSpecs().size(); ++i)
    {
        const auto& spec = bandSpecs()[i];
        auto& row = eqRows[i];

        row.rowLabel.setText (spec.rowName, juce::dontSendNotification);
        row.rowLabel.setJustificationType (juce::Justification::centred);
        row.rowLabel.setColour (juce::Label::textColourId, spec.accent.brighter (0.2f));
        row.rowLabel.setFont (juce::Font (juce::FontOptions (10.0f, juce::Font::bold)));
        row.rowLabel.setInterceptsMouseClicks (false, false);
        addAndMakeVisible (row.rowLabel);

        row.gain = std::make_unique<juce::Slider>();
        styleCompactKnob (*row.gain, spec.accent);
        row.gain->setRange (ChannelStripParams::kBandGainMin, ChannelStripParams::kBandGainMax, 0.1);
        row.gain->setDoubleClickReturnValue (true, 0.0);
        row.gain->setTooltip (juce::String (spec.rowName) + " Gain (dB)");
        enableValueLabel (*row.gain, "", 1, true);
        row.gain->textFromValueFunction = [] (double v) { return formatBandGain (v); };
        row.gain->setValue (spec.gainPtr (track.strip)->load (std::memory_order_relaxed),
                            juce::dontSendNotification);
        row.gain->updateText();  // setValue skips updateText() when value didn't change (default 0 -> loaded 0)
        {
            auto* strip = &track.strip;
            auto* atomicPtr = spec.gainPtr (track.strip);
            auto* knob = row.gain.get();
            knob->onValueChange = [knob, strip, atomicPtr]
            {
                strip->moveEqBand (*atomicPtr, (float) knob->getValue());
            };
        }
        // Mouse listener so the strip's mouseDown handler can route a
        // right-click on this band's gain slider to MIDI Learn.
        row.gain->addMouseListener (this, false);
        addAndMakeVisible (row.gain.get());

        row.freq = std::make_unique<juce::Slider>();
        styleCompactKnob (*row.freq, spec.accent);
        followEqKnobTravel (*row.freq, { spec.freqKnob, spec.freqMin, spec.freqMax, spec.freqDefault }, 1.0);
        row.freq->setDoubleClickReturnValue (true, spec.freqDefault);
        row.freq->setTooltip (juce::String (spec.rowName) + " Frequency (Hz)");
        enableValueLabel (*row.freq, "", 0, true);
        // textFromValueFunction must be set BEFORE setValue, otherwise the
        // initial text is rendered with the default formatter ("2000") and
        // doesn't get our "2.0k" notation until the user moves the knob.
        row.freq->textFromValueFunction = [] (double v) { return formatFrequency (v); };
        row.freq->valueFromTextFunction = [parseFrequencyText] (const auto& text)
        {
            return parseFrequencyText (text, 0.0);
        };
        row.freq->setValue (track.strip.eqFreq (spec.freq).load (std::memory_order_relaxed),
                            juce::dontSendNotification);
        row.freq->updateText();  // setValue skips updateText() when the value lands where the knob already sits

        // Q knob (mid-bands only - bell-only HM/LM). Same size and styling
        // as gain and freq, with a "Q 0.7"-style value label below so the
        // user can read the bandwidth without hovering.
        if (spec.qPtr != nullptr)
        {
            row.q = std::make_unique<juce::Slider>();
            styleCompactKnob (*row.q, spec.accent);
            followEqKnobTravel (*row.q, { EqKnob::Q, ChannelStripParams::kBandQMin, ChannelStripParams::kBandQMax, 1.0 }, 0.01);
            row.q->setDoubleClickReturnValue (true, 0.7);
            row.q->setTooltip (juce::String (spec.rowName) + " Q (bandwidth)");
            enableValueLabel (*row.q, "", 1, true);
            row.q->setValue (spec.qPtr (track.strip)->load (std::memory_order_relaxed),
                              juce::dontSendNotification);
            {
                auto* strip = &track.strip;
                auto* atomicPtr = spec.qPtr (track.strip);
                auto* knob = row.q.get();
                knob->onValueChange = [knob, strip, atomicPtr]
                {
                    strip->moveEqBand (*atomicPtr, (float) knob->getValue());
                };
            }
            row.q->addMouseListener (this, false);   // right-click -> MIDI Learn (TrackEqQ)
            addAndMakeVisible (row.q.get());

        }
        {
            auto* strip = &track.strip;
            auto* knob = row.freq.get();
            knob->onValueChange = [knob, strip, band = spec.freq]
            {
                strip->moveEqFreq (band, (float) knob->getValue());
            };
        }
        row.freq->addMouseListener (this, false);   // right-click -> MIDI Learn (TrackEqFreq)
        addAndMakeVisible (row.freq.get());
    }

    // Bus assigns - on/off toggles laid out vertically alongside the fader.
    // Each button takes the colour of its corresponding aux bus header (the
    // same HSV ramp Session::Session() uses to colour the four aux strips),
    // so the engineer reads "BUS 1 = teal, BUS 2 = blue, ..." without consulting
    // the strip headers.
    for (int i = 0; i < ChannelStripParams::kNumBuses; ++i)
    {
        const juce::Colour busColour (session.bus (i).colour);
        lastBusColours[(size_t) i] = busColour.getARGB();
        auto btn = std::make_unique<juce::TextButton> (juce::String (i + 1));
        btn->setClickingTogglesState (true);
        btn->setColour (juce::TextButton::buttonColourId,   kControlBackground);
        btn->setColour (juce::TextButton::buttonOnColourId, busColour);
        btn->setColour (juce::TextButton::textColourOffId,  busColour.brighter (0.15f));
        btn->setColour (juce::TextButton::textColourOnId,   juce::Colour (0xff121214));
        btn->setToggleState (track.strip.busAssign[(size_t) i].load (std::memory_order_relaxed),
                              juce::dontSendNotification);
        btn->setTooltip ("Route post-fader signal to BUS " + juce::String (i + 1));
        btn->onClick = [this, i]
        {
            track.strip.busAssign[(size_t) i].store (busButtons[(size_t) i]->getToggleState(),
                                                      std::memory_order_relaxed);
        };
        addAndMakeVisible (btn.get());
        busButtons[(size_t) i] = std::move (btn);
    }

    // Pan / Fader / M / S
    panLabel.setText ("PAN", juce::dontSendNotification);
    panLabel.setJustificationType (juce::Justification::centred);
    panLabel.setColour (juce::Label::textColourId, juce::Colour (0xffe07070));
    panLabel.setFont (juce::Font (juce::FontOptions (10.5f, juce::Font::bold)));
    addAndMakeVisible (panLabel);

    panKnob.setRange (-1.0, 1.0, 0.001);
    panKnob.setDoubleClickReturnValue (true, 0.0);
    panKnob.setColour (juce::Slider::rotarySliderFillColourId, juce::Colour (0xffc04040));  // red pan
    panKnob.setTitle ("Pan");
    panKnob.setHelpText ("Stereo pan; L100 to R100, C is centre.");
    panKnob.setTooltip ("Stereo pan; L100 to R100, C is centre.");
    enableValueLabel (panKnob, "", 0);
    panKnob.textFromValueFunction = [] (double v) -> juce::String
    {
        if (std::abs (v) < 0.01) return "C";
        const int pct = (int) std::round (std::abs (v) * 100.0);
        return (v < 0 ? "L" : "R") + juce::String (pct);
    };
    panKnob.setValue (track.strip.pan.load (std::memory_order_relaxed), juce::dontSendNotification);
    panKnob.updateText();   // force "C" / "L<pct>" / "R<pct>" via textFromValueFunction at init
    panKnob.onValueChange = [this]
    {
        track.strip.pan.store ((float) panKnob.getValue(), std::memory_order_relaxed);
    };
    panKnob.onDragStart = [this]
    {
        track.strip.panTouched.store (true, std::memory_order_release);
    };
    panKnob.onDragEnd = [this]
    {
        track.strip.panTouched.store (false, std::memory_order_release);
    };
    addAndMakeVisible (panKnob);

    faderSlider.setRange (ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb, 0.1);
    faderSlider.setSkewFactorFromMidPoint (-12.0);
    faderSlider.setValue (track.strip.faderDb.load (std::memory_order_relaxed), juce::dontSendNotification);
    faderSlider.setDoubleClickReturnValue (true, 0.0);
    faderSlider.setTitle ("Channel fader");
    faderSlider.setHelpText ("Channel level in decibels; double-click to reset to 0 dB.");
    // Domain-specific text for screen readers + the visible textbox.
    // JUCE's default AccessibilityHandler on juce::Slider calls
    // getCurrentValueAsText() -> textFromValueFunction, so the announced
    // value matches what's drawn ("-4.2 dB" rather than raw "-4.2").
    faderSlider.textFromValueFunction = [] (double v) -> juce::String
    {
        if (v <= ChannelStripParams::kFaderInfThreshDb) return "-INF dB";
        return juce::String (v, 1) + " dB";
    };
    faderSlider.valueFromTextFunction = [] (const auto& text) -> double
    {
        const auto trimmed = text.trim();
        if (trimmed.equalsIgnoreCase ("-INF") || trimmed.equalsIgnoreCase ("-INF dB"))
            return ChannelStripParams::kFaderMinDb;

        auto numericText = text.trimStart();
        while (numericText.startsWithChar ('+'))
            numericText = numericText.substring (1).trimStart();
        return numericText.initialSectionContainingOnly ("0123456789.,-").getDoubleValue();
    };
    // No "dB" suffix - strip is narrow enough that "0.0 dB" truncates.
    // The dB scale column to the right of the meter makes the unit obvious.
    faderSlider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 50, 16);
    // Borderless value box - matches the rotary-knob textbox grammar so the
    // fader number reads as text-only instead of a framed pill.
    faderSlider.setColour (juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    faderSlider.setColour (juce::Slider::textBoxOutlineColourId,    juce::Colours::transparentBlack);
    faderSlider.setColour (juce::Slider::textBoxTextColourId,       juce::Colour (0xffd8d8d8));
    faderSlider.setTooltip ("Channel fader (dB) - double-click to reset to 0 dB");
    faderSlider.onValueChange = [this]
    {
        const auto newDb = (float) faderSlider.getValue();
        track.strip.faderDb.store (newDb, std::memory_order_relaxed);

        // Fader-group propagation. While dragging, write the same
        // relative-dB delta to every peer in this strip's group.
        // peerActive[] was built at onDragStart so the inner walk is
        // a single pass; we don't re-query session.tracks every value
        // change. Peer ChannelStrips' own 30 Hz timers pull faderDb back
        // to their slider widgets so the visual sync is automatic.
        const int gid = track.strip.faderGroupId.load (std::memory_order_relaxed);
        if (gid != 0)
        {
            const float delta = newDb - faderDragAnchorDb;
            for (int t = 0; t < Session::kNumTracks; ++t)
            {
                if (t == trackIndex || ! peerActive[(size_t) t]) continue;
                const float target = jlimit (
                    ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb,
                    peerAnchorsDb[(size_t) t] + delta);
                session.track (t).strip.faderDb.store (target,
                                                          std::memory_order_relaxed);
            }
        }
    };
    // Touch-mode hooks: while the user has the fader grabbed, set the
    // strip's faderTouched flag so the timer records the fader. On release
    // the recorder splices the pass in with a short glide back to the
    // earlier ride.
    faderSlider.onDragStart = [this]
    {
        track.strip.faderTouched.store (true, std::memory_order_release);

        // Snapshot anchors for fader-group propagation. Capture this
        // strip's current dB AND every peer's so the relative offset
        // between members is preserved across the drag (no "smash to
        // unison" if the user grabs a fader at +3 in a group where
        // others sit at -10).
        faderDragAnchorDb = (float) faderSlider.getValue();
        peerActive.fill (false);
        const int gid = track.strip.faderGroupId.load (std::memory_order_relaxed);
        if (gid != 0)
        {
            for (int t = 0; t < Session::kNumTracks; ++t)
            {
                if (t == trackIndex) continue;
                if (session.track (t).strip.faderGroupId.load (std::memory_order_relaxed) == gid)
                {
                    peerActive[(size_t) t]    = true;
                    peerAnchorsDb[(size_t) t] = session.track (t).strip.faderDb.load (
                        std::memory_order_relaxed);
                }
            }
        }
    };
    faderSlider.onDragEnd = [this]
    {
        track.strip.faderTouched.store (false, std::memory_order_release);
        peerActive.fill (false);
    };
    faderSlider.addMouseListener (this, false);
    addAndMakeVisible (faderSlider);

    {
        faderSlider.getProperties().set ("dusk_drawFaderScaleLabels", true);
        // NO textbox inside the slider - at min value the cap (36 px tall)
        // would always overlap a textbox hosted inside the slider's
        // bounds (textbox is 14 px tall, can't escape the cap geometry).
        // Use a separate faderValueLabel positioned below the slider in
        // resized(), updated from onValueChange below.
        faderSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);

        // Configure the standalone value readout.
        faderValueLabel.setJustificationType (juce::Justification::centred);
        faderValueLabel.setColour (juce::Label::textColourId,
                                     juce::Colour (0xffd8d8d8));
        faderValueLabel.setColour (juce::Label::backgroundColourId,
                                     juce::Colours::transparentBlack);
        faderValueLabel.setColour (juce::Label::outlineColourId,
                                     juce::Colours::transparentBlack);
        faderValueLabel.setFont (juce::Font (juce::FontOptions (
            juce::Font::getDefaultMonospacedFontName(), 14.0f, juce::Font::bold)));
        faderValueLabel.setMinimumHorizontalScale (0.75f);
        auto formatDb = [] (double db) -> juce::String
        {
            return (db <= -89.95) ? juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x9e"))   /* ∞ = -inf dB / fully off */
                                  : juce::String (db, 1);
        };
        faderValueLabel.setText (formatDb (faderSlider.getValue()),
                                   juce::dontSendNotification);
        faderValueLabel.setEditable (true, false, false);
        faderValueLabel.onEditorShow = [this]
        {
            faderTextEditEnding = false;
            faderSlider.onDragStart();
        };
        faderValueLabel.onEditorHide = [this] { faderTextEditEnding = true; };
        faderValueLabel.onTextChange = [this]
        {
            const auto text = faderValueLabel.getText().trim().toStdString();
            try
            {
                std::size_t used = 0;
                const auto value = std::stod (text, &used);
                if (used == text.size() && std::isfinite (value))
                    faderSlider.setValue (value, juce::sendNotificationSync);
            }
            catch (const std::invalid_argument&) {}
            catch (const std::out_of_range&) {}
            refreshFaderValueLabel();
        };
        addAndMakeVisible (faderValueLabel);

        // Update the standalone label whenever the slider value changes
        // (drag, automation, programmatic setValue). Chain onto the
        // existing onValueChange handler set earlier in the ctor -
        // capture it so the original behaviour (atom store, group
        // propagation) still runs.
        const auto previousOnChange = faderSlider.onValueChange;
        faderSlider.onValueChange = [this, previousOnChange]
        {
            if (previousOnChange) previousOnChange();
            refreshFaderValueLabel();
        };
    }

    muteButton.setClickingTogglesState (true);
    muteButton.setColour (juce::TextButton::buttonOnColourId, juce::Colours::orangered);
    muteButton.setToggleState (track.strip.mute.load (std::memory_order_relaxed), juce::dontSendNotification);
    muteButton.setTooltip ("Mute (M) - silences this channel at the master");
    muteButton.onClick = [this]
    {
        const bool newState = muteButton.getToggleState();
        track.strip.mute.store (newState, std::memory_order_relaxed);
        // The timer records mute in WRITE too; recording the click as well
        // lands the change where it was made, not up to a tick later.
        if (engine.getTransport().isPlaying()
            && track.automationMode.load (std::memory_order_relaxed) == (int) AutomationMode::Write)
            recordAutomation (AutomationParam::Mute, true, newState ? 1.0f : 0.0f);
    };
    muteButton.addMouseListener (this, false);
    addAndMakeVisible (muteButton);

    soloButton.setClickingTogglesState (true);
    soloButton.setColour (juce::TextButton::buttonOnColourId, juce::Colours::yellow.darker (0.2f));
    soloButton.setToggleState (track.strip.solo.load (std::memory_order_relaxed), juce::dontSendNotification);
    soloButton.setTooltip ("Solo (S) - when any channel is soloed, only soloed channels are heard");
    soloButton.onClick = [this]
    {
        // Route through the session-level setter so the counter-backed
        // path stays current. Note that anyTrackSoloed() now scans
        // liveSolo so it works with automation-overridden solos too,
        // but the counter is still updated for consistency.
        session.setTrackSoloed (trackIndex, soloButton.getToggleState());
        if (engine.getTransport().isPlaying()
            && track.automationMode.load (std::memory_order_relaxed) == (int) AutomationMode::Write)
            recordAutomation (AutomationParam::Solo, true, soloButton.getToggleState() ? 1.0f : 0.0f);
    };
    soloButton.addMouseListener (this, false);
    addAndMakeVisible (soloButton);

    phaseButton.setClickingTogglesState (true);
    phaseButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xff70c0d0));
    phaseButton.setToggleState (track.strip.phaseInvert.load (std::memory_order_relaxed),
                                 juce::dontSendNotification);
    phaseButton.setTooltip ("Polarity invert - flips the input signal's polarity");
    phaseButton.onClick = [this]
    {
        track.strip.phaseInvert.store (phaseButton.getToggleState(), std::memory_order_relaxed);
    };
    addAndMakeVisible (phaseButton);

    autoModeButton.setTooltip ("Automation mode (click to pick: Off / Read / Write / Touch). "
                                "READ replays the recorded ride; WRITE captures "
                                "fader+pan moves; TOUCH replays until you grab a "
                                "control, then captures while held.");
    autoModeButton.onClick = [this] { showAutoModeMenu(); };
    // Borderless: same grammar as the other strip labels - text only,
    // mode colour applied to the text via refreshAutoModeButton().
    autoModeButton.setColour (juce::TextButton::buttonColourId,   juce::Colours::transparentBlack);
    autoModeButton.setColour (juce::TextButton::buttonOnColourId, juce::Colours::transparentBlack);
    addAndMakeVisible (autoModeButton);
    applyAutoMode (track.automationMode.load (std::memory_order_relaxed));
    displayedLiveFaderDb = track.strip.liveFaderDb.load (std::memory_order_relaxed);
    displayedLivePan     = track.strip.livePan    .load (std::memory_order_relaxed);

    // Peak input level readout
    inputPeakLabel.setJustificationType (juce::Justification::centred);
    inputPeakLabel.setColour (juce::Label::textColourId, juce::Colour (0xffd0d0d0));
    inputPeakLabel.setColour (juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    // No outline - the label sat next to the fader's value textbox and the
    // 1 px border drew on top of the textbox edge, looking like overlap.
    inputPeakLabel.setColour (juce::Label::outlineColourId,    juce::Colours::transparentBlack);
    inputPeakLabel.setFont (juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(),
                                                            11.0f, juce::Font::bold)));
    inputPeakLabel.setMinimumHorizontalScale (0.40f);
    inputPeakLabel.setText ("-inf", juce::dontSendNotification);
    addAndMakeVisible (inputPeakLabel);

    // Input monitor toggle (IN)
    monitorButton.setClickingTogglesState (true);
    monitorButton.setColour (juce::TextButton::buttonColourId,   kControlBackground);
    monitorButton.setColour (juce::TextButton::buttonOnColourId, kControlLit);
    monitorButton.setColour (juce::TextButton::textColourOffId,  kControlOffText);
    monitorButton.setColour (juce::TextButton::textColourOnId,   juce::Colour (0xff121214));
    monitorButton.setToggleState (track.inputMonitor.load (std::memory_order_relaxed),
                                   juce::dontSendNotification);
    monitorButton.setTooltip ("Input monitor - when on, live input is heard at the master. "
                              "When off, the track still records and meters but is silent.");
    monitorButton.onClick = [this]
    {
        track.inputMonitor.store (monitorButton.getToggleState(), std::memory_order_relaxed);
    };
    addAndMakeVisible (monitorButton);

    // Record arm
    armButton.setClickingTogglesState (true);
    armButton.setColour (juce::TextButton::buttonColourId,   kControlBackground);
    armButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffd03030));
    armButton.setColour (juce::TextButton::textColourOffId,  kControlOffText);
    armButton.setColour (juce::TextButton::textColourOnId,   juce::Colours::white);
    armButton.setToggleState (track.recordArmed.load (std::memory_order_relaxed),
                               juce::dontSendNotification);
    armButton.setTooltip ("Record arm - press REC on the transport to capture this input");
    armButton.onClick = [this]
    {
        // A frozen track can't record (playback is the baked WAV) - captured
        // MIDI would be silent and desync the rendering. Refuse + restore the
        // toggle; unfreeze to record.
        if (armButton.getToggleState()
            && track.frozen.load (std::memory_order_relaxed))
        {
            armButton.setToggleState (false, juce::dontSendNotification);
            showDuskAlert (*this, "Track is frozen", "Unfreeze this track to record.");
            return;
        }
        const bool wanted = armButton.getToggleState();
        session.setTrackArmed (trackIndex, wanted);
        // The session refuses to arm an audio track it cannot record. Follow it
        // rather than leaving ARM lit over a recording that would write nothing.
        armButton.setToggleState (track.recordArmed.load (std::memory_order_relaxed),
                                  juce::dontSendNotification);
        // A device with no inputs at all is named in the transport bar. One that
        // lacks this track's input is not, so say which and hand the choice of a
        // replacement to the user.
        const int missing = session.missingInputForTrack (trackIndex);
        if (wanted && ! track.recordArmed.load (std::memory_order_relaxed)
            && session.canArmAudioTracks() && missing != Session::kInputAvailable)
        {
            const std::string name = track.name;
            const std::string message = missing == Session::kNoInputSelected
                ? name + " has no input selected. Choose one, then arm the track again."
                : name + " records from In " + std::to_string (missing + 1)
                    + ", and the audio device has "
                    + std::to_string (session.deviceCaptureChannels.load (std::memory_order_relaxed))
                    + " input(s). Choose an input for this track, then arm it again.";
            auto* topLevel = getTopLevelComponent();
            // Hoisted rather than an init-capture: MSVC resolves `this` in a
            // nested lambda's capture initializer to the enclosing closure.
            SafePointer<ChannelStripComponent> safe (this);
            showDuskAlert (topLevel != nullptr ? *topLevel : *this,
                           "No input for " + name, message,
                           [safe]
                           {
                               if (safe != nullptr)
                                   safe->openIoConfigPopup();
                           });
        }
    };
    armButton.addMouseListener (this, false);
    addAndMakeVisible (armButton);

    // PRINT toggle - when on, recording captures the post-EQ/post-comp signal
    // so effects are committed to the WAV. Off (default) = clean input on
    // disk so the engineer can re-EQ / re-comp at mix time.
    printButton.setClickingTogglesState (true);
    printButton.setColour (juce::TextButton::buttonColourId,   kControlBackground);
    printButton.setColour (juce::TextButton::buttonOnColourId, kControlLit);
    printButton.setColour (juce::TextButton::textColourOffId,  kControlOffText);
    printButton.setColour (juce::TextButton::textColourOnId,   juce::Colour (0xff121214));
    printButton.setToggleState (track.printEffects.load (std::memory_order_relaxed),
                                 juce::dontSendNotification);
    printButton.setTooltip ("PRINT - when on, the recorded WAV captures the post-EQ/post-comp signal "
                             "(effects baked in). Off = clean input recorded; effects only at playback.");
    printButton.onClick = [this]
    {
        // Branch on the SAME condition refreshPrintButtonForMode uses to label
        // the button: FREEZE for any MIDI track or a recorded audio track,
        // PRINT for an empty audio track.
        const bool isMidi  = track.mode.load (std::memory_order_relaxed)
                                 == (int) Track::Mode::Midi;
        const bool frozen  = track.frozen.load (std::memory_order_relaxed);
        const bool freeze  = frozen || isMidi || ! track.regions.empty();
        if (freeze)
            handleFreezeClick();           // FREEZE / unfreeze command
        else
            track.printEffects.store (printButton.getToggleState(), std::memory_order_relaxed);
    };
    addAndMakeVisible (printButton);
    // Mode-aware enabled state. PRINT only commits post-effects
    // audio; on a MIDI track the audio source is the instrument
    // plugin rendered at playback time, not at capture, so PRINT
    // is a no-op there. Grey out + swap the tooltip so the user
    // doesn't waste a click. Re-run on every applyMode() so a
    // mode flip toggles the disabled state.
    refreshPrintButtonForMode();

    // Input selector
    // -2 = follow track index; -1 = none; 0..N = explicit input. One fixed item
    // per track number, so the input a moved track kept from its old slot can
    // be shown and picked again. The device may have fewer inputs at runtime
    // and we'll just route silence in that case.
    inputSelector.addItem ("In " + juce::String (trackIndex + 1) + " (follow)", 1);   // ID 1 = follow (-2)
    inputSelector.addItem ("None",                                  2); // ID 2 = -1
    for (int i = 0; i < Session::kNumTracks; ++i)
        inputSelector.addItem ("In " + juce::String (i + 1) + " (fixed)", 100 + i);  // ID 100+i = explicit

    const int currentSrc = track.inputSource.load (std::memory_order_relaxed);
    if      (currentSrc == -2) inputSelector.setSelectedId (1, juce::dontSendNotification);
    else if (currentSrc == -1) inputSelector.setSelectedId (2, juce::dontSendNotification);
    else                       inputSelector.setSelectedId (100 + currentSrc, juce::dontSendNotification);

    auto styleCombo = [] (juce::ComboBox& c)
    {
        c.setColour (juce::ComboBox::backgroundColourId, kControlBackground);
        c.setColour (juce::ComboBox::textColourId,       juce::Colour (0xffd0d0d0));
        c.setColour (juce::ComboBox::outlineColourId,    juce::Colour (0xff404048));
    };
    styleCombo (inputSelector);
    inputSelector.onChange = [this] { onInputSelectorChanged(); };
    addChildComponent (inputSelector);   // hidden inline; lives in the I/O popup

    // Mode selector (Mono / Stereo / MIDI)
    modeSelector.addItem ("Mono",   1);   // ID 1 = Mode::Mono
    modeSelector.addItem ("Stereo", 2);   // ID 2 = Mode::Stereo
    modeSelector.addItem ("MIDI",   3);   // ID 3 = Mode::Midi
    shownTrackMode = jlimit (0, 2, track.mode.load (std::memory_order_relaxed));
    modeSelector.setSelectedId (shownTrackMode + 1, juce::dontSendNotification);
    modeSelector.setTooltip ("Track signal mode. Mono = 1 audio input. "
                              "Stereo = 2 audio inputs (L + R) recorded as a "
                              "stereo WAV. MIDI = capture from a MIDI port "
                              "and feed the strip's hosted plugin.");
    styleCombo (modeSelector);
    modeSelector.onChange = [this] { onTrackModeChanged(); };
    addChildComponent (modeSelector);   // hidden inline; lives in the I/O popup

    // Stereo R-channel input (mirrors the L selector's options)
    inputSelectorR.addItem ("In " + juce::String (trackIndex + 2) + " (follow)", 1);   // ID 1 = follow (-2 -> L+1)
    inputSelectorR.addItem ("None", 2);                                   // ID 2 = -1
    for (int i = 0; i < Session::kNumTracks; ++i)
        inputSelectorR.addItem ("In " + juce::String (i + 1) + " (fixed)", 100 + i);
    {
        const int rSrc = track.inputSourceR.load (std::memory_order_relaxed);
        if      (rSrc == -2) inputSelectorR.setSelectedId (1, juce::dontSendNotification);
        else if (rSrc == -1) inputSelectorR.setSelectedId (2, juce::dontSendNotification);
        else                 inputSelectorR.setSelectedId (100 + rSrc, juce::dontSendNotification);
    }
    styleCombo (inputSelectorR);
    inputSelectorR.onChange = [this]
    {
        const int id = inputSelectorR.getSelectedId();
        int v = -2;
        if      (id == 1)              v = -2;
        else if (id == 2)              v = -1;
        else if (id >= 100 && id < 200) v = id - 100;
        track.inputSourceR.store (v, std::memory_order_relaxed);
        refreshIoConfigButton();
    };
    addChildComponent (inputSelectorR);   // visibility toggled by refreshInputSelectorVisibility

    // MIDI input selector - populated from the engine's current MIDI
    // input bank. Re-populated whenever AudioEngine signals a refresh
    // (USB hot-plug etc.) via the engine change-callback wiring in the
    // constructor / dtor. Item ID 1 = "None" (maps to
    // track.midiInputIndex = -1). Subsequent IDs are 2 + deviceIndex.
    rebuildMidiInputDropdown();
    midiInputSelector.onChange = [this]
    {
        const int id = midiInputSelector.getSelectedId();
        const int idx = id <= 1 ? -1 : (id - 2);
        track.midiInputIndex.store (idx, std::memory_order_relaxed);
        refreshIoConfigButton();
        // Capture the stable identifier alongside the index so a later
        // session save records WHICH device this was, not just where it
        // happened to sit in the list. Re-querying inside the change
        // handler is fine - it's a message-thread-only operation that
        // runs at most once per user click.
        if (idx >= 0)
        {
            const auto& inputs = engine.getMidiInputDevices();
            track.midiInputIdentifier = (idx < (int) inputs.size())
                                          ? juce::String (inputs[idx].identifier)
                                          : juce::String();
        }
        else
        {
            track.midiInputIdentifier = juce::String();
        }
    };
    styleCombo (midiInputSelector);
    addChildComponent (midiInputSelector);

    // MIDI channel filter (Omni / 1..16)
    // ID 1 = Omni (atom = 0), IDs 2..17 = channels 1..16 (atom = 1..16).
    midiChannelSelector.addItem ("Omni", 1);
    for (int ch = 1; ch <= 16; ++ch)
        midiChannelSelector.addItem ("Ch " + juce::String (ch), 1 + ch);
    {
        const int chSaved = track.midiChannel.load (std::memory_order_relaxed);
        midiChannelSelector.setSelectedId (chSaved == 0 ? 1 : (1 + chSaved),
                                            juce::dontSendNotification);
    }
    midiChannelSelector.onChange = [this]
    {
        const int id = midiChannelSelector.getSelectedId();
        track.midiChannel.store (id <= 1 ? 0 : (id - 1), std::memory_order_relaxed);
        refreshIoConfigButton();
    };
    styleCombo (midiChannelSelector);
    addChildComponent (midiChannelSelector);

    // MIDI OUTPUT selector. Routes this track's per-block MIDI buffer
    // to a hardware synth port in addition to (or instead of) the
    // loaded instrument plugin. Visible in MIDI mode only.
    rebuildMidiOutputDropdown();
    midiOutputSelector.onChange = [this]
    {
        const int id = midiOutputSelector.getSelectedId();
        const int idx = id <= 1 ? -1 : (id - 2);
        track.midiOutputIndex.store (idx, std::memory_order_relaxed);
        if (idx >= 0)
        {
            const auto& outs = engine.getMidiOutputDevices();
            track.midiOutputIdentifier = (idx < (int) outs.size())
                                           ? juce::String (outs[idx].identifier)
                                           : juce::String();
            // Eagerly open the port so the first audio-thread emission
            // doesn't race a synchronous ALSA snd_seq_connect.
            engine.ensureMidiOutputOpen (idx);
        }
        else
        {
            track.midiOutputIdentifier = juce::String();
        }
    };
    styleCombo (midiOutputSelector);
    addChildComponent (midiOutputSelector);

    // MIDI activity LED. Tiny custom paint inside a juce::Component child;
    // intercepts no clicks. Blink state is owned by ChannelStripComponent -
    // timerCallback flips midiActivityLit from track.midiActivity (clear-
    // on-read) and triggers a repaint.
    midiActivityLed.setInterceptsMouseClicks (false, false);
    midiActivityLed.setOpaque (false);
    midiActivityLed.setPaintingIsUnclipped (true);
    addChildComponent (midiActivityLed);

    refreshInputSelectorVisibility();

    // I/O config button. Replaces the inline mode/input/midi rows; opens a
    // modal populated with those widgets when clicked. Saves ~60 px
    // vertical per strip without losing access to any setting.
    ioConfigButton.setColour (juce::TextButton::buttonColourId,  juce::Colour (0xff222226));
    ioConfigButton.setColour (juce::TextButton::textColourOffId, juce::Colour (0xffa0a8b8));
    ioConfigButton.setTooltip ("Click to configure track type, audio inputs, MIDI port and channel.");
    ioConfigButton.onClick = [this] { openIoConfigPopup(); };
    addAndMakeVisible (ioConfigButton);
    // Strips are rebuilt after a session loads, so this is where a saved left
    // input first renames R's follow item before the summary reads it.
    refreshInputAvailability();
    refreshIoConfigButton();

    // Aux send knobs
    // Phase A: knobs + atomics only - audio routing through the aux buses
    // happens in Phase B. The four send levels feed AUX 1..4's plugin chain
    // (reverb / delay / etc.). Default -inf (no send).
    static const juce::Colour kAuxColours[ChannelStripParams::kNumAuxSends] = {
        juce::Colour (0xff5a8ad0),    // AUX 1 - blue
        juce::Colour (0xff9080c0),    // AUX 2 - violet
        juce::Colour (0xffe0c050),    // AUX 3 - amber
        juce::Colour (0xff60c060),    // AUX 4 - green
    };

    for (int i = 0; i < ChannelStripParams::kNumAuxSends; ++i)
    {
        auto& lbl = auxIndexLabels[(size_t) i];
        // Read the current aux-lane name from session (defaults to "AUX 1"
        // .. "AUX 4" on a fresh session - see Session::Session()).
        lbl.setText (session.auxLane (i).name, juce::dontSendNotification);
        lbl.setJustificationType (juce::Justification::centred);
        lbl.setColour (juce::Label::textColourId, kAuxColours[i].brighter (0.2f));
        lbl.setFont (juce::Font (juce::FontOptions (8.5f, juce::Font::bold)));
        lbl.setMinimumHorizontalScale (0.5f);     // shrink-to-fit on narrow columns
        lbl.setTooltip ("Double-click to rename this AUX send (e.g. \"Reverb\", \"Delay\"). "
                          "Renames the aux lane globally so all channel strips show the same name.");
        lbl.setEditable (false, true, false);
        disableLabelEditorPopup (lbl);
        lbl.setColour (juce::Label::backgroundWhenEditingColourId, kControlBackground);
        lbl.setColour (juce::Label::textWhenEditingColourId,       juce::Colours::white);
        lbl.onTextChange = [this, i]
        {
            auto& lblRef = auxIndexLabels[(size_t) i];
            auto txt = lblRef.getText().trim();
            if (txt.isEmpty())
            {
                // Empty rename - revert to the existing session name.
                lblRef.setText (session.auxLane (i).name, juce::dontSendNotification);
                return;
            }
            constexpr int kAuxNameMaxChars = 12;
            if (txt.length() > kAuxNameMaxChars)
                txt = txt.substring (0, kAuxNameMaxChars);
            session.auxLane (i).name = txt.toStdString();
            lblRef.setText (txt, juce::dontSendNotification);
        };
        addAndMakeVisible (lbl);
    }

    for (int i = 0; i < ChannelStripParams::kNumAuxSends; ++i)
    {
        auto knob = std::make_unique<juce::Slider> (
            juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox);
        knob->setRange (ChannelStripParams::kAuxSendMinDb, ChannelStripParams::kAuxSendMaxDb, 0.1);
        knob->setSkewFactorFromMidPoint (-12.0);   // detail near unity
        knob->setColour (juce::Slider::rotarySliderFillColourId,    kAuxColours[i]);
        // Pre-fader sends get a bright amber outline as a glanceable
        // indicator that the send taps signal before the fader. Post-
        // fader keeps the dim default outline so a strip with all-post
        // sends looks visually quiet.
        {
            const bool initialPre = track.strip.auxSendPreFader[(size_t) i]
                                          .load (std::memory_order_relaxed);
            knob->setColour (juce::Slider::rotarySliderOutlineColourId,
                              initialPre ? juce::Colour (0xffffc060)
                                         : juce::Colour (0xff404048));
        }
        knob->setDoubleClickReturnValue (true, ChannelStripParams::kAuxSendOffDb);
        knob->setTooltip ("AUX " + juce::String (i + 1) + " send level. "
                          "Right-click for PRE/POST toggle + MIDI Learn.");
        knob->setHelpText ("Aux " + std::to_string (i + 1) + " send level in decibels; OFF when fully down.");
        knob->textFromValueFunction = [] (double v) { return duskstudio::auxSendValueText (v); };
        knob->valueFromTextFunction = [] (const auto& text) { return duskstudio::auxSendFromText (text.toStdString()); };

        // Map "fully CCW" of the slider onto the kAuxSendOffDb sentinel so a
        // knob at minimum stops the audio path entirely (Phase B will read
        // this). Without the sentinel, even a "minimum-but-not-quite" send
        // would still tap audio, making muting via the knob impossible.
        const float initial = track.strip.auxSendDb[i].load (std::memory_order_relaxed);
        knob->setValue (initial <= ChannelStripParams::kAuxSendMinDb + 0.01f
                          ? ChannelStripParams::kAuxSendOffDb
                          : initial,
                          juce::dontSendNotification);

        auto* knobPtr = knob.get();
        const int idx = i;
        knob->onValueChange = [this, knobPtr, idx]
        {
            const float v = (float) knobPtr->getValue();
            const float stored = (v <= ChannelStripParams::kAuxSendMinDb + 0.01f)
                                    ? ChannelStripParams::kAuxSendOffDb : v;
            track.strip.auxSendDb[idx].store (stored, std::memory_order_relaxed);
            const bool preFader = track.strip.auxSendPreFader[(size_t) idx]
                                       .load (std::memory_order_relaxed);
            auxKnobLabels[(size_t) idx].setText (duskstudio::auxSendCaption (stored, preFader),
                                                    juce::dontSendNotification);
        };
        knob->onDragStart = [this, idx]
        {
            track.strip.auxSendTouched[(size_t) idx].store (true, std::memory_order_release);
        };
        knob->onDragEnd = [this, idx]
        {
            track.strip.auxSendTouched[(size_t) idx].store (false, std::memory_order_release);
        };
        // Route right-clicks on the aux knob through the strip's mouseDown
        // so MIDI Learn picks up `e.eventComponent == auxKnobs[i].get()`.
        knob->addMouseListener (this, false);
        addAndMakeVisible (knob.get());
        auxKnobs[(size_t) i] = std::move (knob);

        auxKnobLabels[(size_t) i].setJustificationType (juce::Justification::centred);
        auxKnobLabels[(size_t) i].setFont (juce::Font (juce::FontOptions (9.0f, juce::Font::bold)));
        auxKnobLabels[(size_t) i].setColour (juce::Label::textColourId, kAuxColours[i].brighter (0.2f));
        const bool initialPre = track.strip.auxSendPreFader[(size_t) i]
                                     .load (std::memory_order_relaxed);
        auxKnobLabels[(size_t) i].setText (duskstudio::auxSendCaption (initial, initialPre),
                                              juce::dontSendNotification);
        addAndMakeVisible (auxKnobLabels[(size_t) i]);
    }

    // Insert slot button. Empty state shows "Insert"; plugin loaded
    // shows the plugin name; hardware insert shows "HW: out N-M / in N-M"
    // (or "HW (unrouted)"). refreshPluginSlotButton drives the label.
    pluginSlotButton.setColour (juce::TextButton::buttonColourId,   juce::Colour (0xff222226));
    pluginSlotButton.setColour (juce::TextButton::textColourOffId,  juce::Colour (0xff9080c0));
    pluginSlotButton.setColour (juce::TextButton::textColourOnId,   juce::Colour (0xffd0c0e0));
    pluginSlotButton.setTooltip (juce::CharPointer_UTF8 (
        "Empty: click to pick a built-in unit or a plugin (VST3 / CLAP / LV2 / AU), "
        "or an External Hardware Insert. Loaded insert: click to toggle the "
        "editor; right-click for Replace / Remove. Hardware insert: click "
        "to open the routing editor."));
    pluginSlotButton.onClick = [this]
    {
        if (pluginSlot.isLoaded()
            || engine.getChannelStrip (trackIndex).isNativeClapLoaded()
            || engine.getChannelStrip (trackIndex).isNativeLv2Loaded()
            || engine.getChannelStrip (trackIndex).isNativeVst3Loaded()
            || engine.getChannelStrip (trackIndex).isNativeAuLoaded()
            || engine.getChannelStrip (trackIndex).isNativeMultisampleLoaded())
        {
            togglePluginEditor();
            return;
        }
        if (engine.getChannelStrip (trackIndex).isBuiltinLoaded())
        {
            openBuiltinEditorPopup();
            return;
        }
        // Empty slot may already be in Hardware mode (user picked HW
        // earlier, then clicked the slot again to revisit routing).
        // Route straight to the HW editor instead of showing the
        // insert-kind chooser again.
        const auto mode = engine.getChannelStrip (trackIndex)
                                  .insertMode.load (std::memory_order_acquire);
        if (mode == ChannelStrip::kInsertHardware)
            openHardwareInsertEditor();
        else
            openPluginPicker();
    };
    pluginSlotButton.onRightClick = [this] (const juce::MouseEvent&)
    {
        showPluginSlotMenu();
    };
    addAndMakeVisible (pluginSlotButton);

    // Added after the slot button so it z-orders above and gets the click.
    insertBypassLed = std::make_unique<CompBypassLed> (
        [this]
        {
            return insertSlotOccupied() && ! hardwareInsertUnrouted()
                && ! track.strip.insertBypassed.load (std::memory_order_relaxed);
        },
        [this]
        {
            // Empty slot, or a hardware insert patched to nothing: nothing to
            // bypass - don't flip (and persist) state the user can't see.
            if (! insertSlotOccupied() || hardwareInsertUnrouted()) return;
            const bool now = ! track.strip.insertBypassed.load (std::memory_order_relaxed);
            track.strip.insertBypassed.store (now, std::memory_order_release);
        });
    insertBypassLed->setTooltip ("Insert bypass - green when engaged, click to toggle");
    addAndMakeVisible (insertBypassLed.get());

    // Compact-mode placeholder buttons. Hidden by default; setCompactMode(true)
    // makes them visible and hides the full inline EQ + COMP + AUX controls.
    eqCompactButton.setFramed (false);
    eqCompactButton.setCallbacks (
        [this] { return ! track.strip.eqEnabled.load (std::memory_order_relaxed); },
        [this]
        {
            track.strip.eqEnabled.store (! track.strip.eqEnabled.load (std::memory_order_relaxed),
                                          std::memory_order_release);
        },
        [this] { openEqEditorPopup(); },
        [this] { showEqSectionMenu(); });
    compCompactButton.setCallbacks (
        [this] { return ! track.strip.compEnabled.load (std::memory_order_relaxed); },
        [this] { setCompEnabled (! track.strip.compEnabled.load (std::memory_order_relaxed)); },
        [this] { openCompEditorPopup(); },
        [this] { showCompSectionMenu(); });
    auxCompactButton.setCallbacks (
        [this] { return track.strip.auxSendsBypassed.load (std::memory_order_relaxed); },
        [this]
        {
            auto& bypassed = track.strip.auxSendsBypassed;
            bypassed.store (! bypassed.load (std::memory_order_relaxed),
                            std::memory_order_release);
        },
        [this] { openAuxEditorPopup(); },
        [this] { showAuxSectionMenu(); });
    eqCompactButton  .setTooltip ("Click the light to bypass/engage EQ; click EQ to open the editor; right-click for the EQ menu.");
    compCompactButton.setTooltip ("Click the light to bypass/engage compression; click COMP to open the editor; right-click for the COMP menu.");
    auxCompactButton .setTooltip ("Click the light to bypass/engage AUX sends; click AUX to open the sends editor; right-click for the AUX menu.");
    addChildComponent (eqCompactButton);    // hidden until compact mode flips on
    addChildComponent (compCompactButton);
    addChildComponent (auxCompactButton);
    lastAppliedCompMode = comp::compModeOf (track.strip);
    refreshCompModeButtonState();
    refreshCompKnobVisibility();

    // Accessibility floor (deeper a11y pass - names every user-driven
    // control on the strip so screen readers announce intent, not just
    // role+index). Track-relative names because each strip's controls
    // are otherwise indistinguishable to the AT.
    const auto tn = juce::String (trackIndex + 1);
    faderSlider .setTitle ("Track " + tn + " fader");
    panKnob     .setTitle ("Track " + tn + " pan");
    muteButton  .setTitle ("Track " + tn + " mute");
    soloButton  .setTitle ("Track " + tn + " solo");
    armButton   .setTitle ("Track " + tn + " record arm");
    monitorButton.setTitle ("Track " + tn + " input monitor");
    printButton .setTitle ("Track " + tn + " print effects on record");
    hpfKnob     .setTitle ("Track " + tn + " high-pass filter frequency");
    lpfKnob     .setTitle ("Track " + tn + " low-pass filter frequency");
    hpfSwitch   .setTitle ("Track " + tn + " high-pass filter enable");
    lpfSwitch   .setTitle ("Track " + tn + " low-pass filter enable");
    eqDigitalButton.setTitle ("Track " + tn + " Digital EQ");
    eqETypeButton.setTitle ("Track " + tn + " E-Type EQ");
    eqGTypeButton.setTitle ("Track " + tn + " G-Type EQ");
    for (size_t i = 0; i < eqRows.size(); ++i)
    {
        const auto band = "Track " + tn + " " + bandSpecs()[i].rowName;
        if (eqRows[i].gain != nullptr) eqRows[i].gain->setTitle (band + " gain");
        if (eqRows[i].freq != nullptr) eqRows[i].freq->setTitle (band + " frequency");
        if (eqRows[i].q != nullptr)    eqRows[i].q->setTitle (band + " Q");
    }
    if (eqHeaderBtn != nullptr) eqHeaderBtn->setAccessibilityTitle ("Track " + tn + " EQ enable / type");
    pluginSlotButton.setTitle ("Track " + tn + " insert slot");
    for (size_t i = 0; i < auxKnobs.size(); ++i)
        if (auxKnobs[i] != nullptr)
            auxKnobs[i]->setTitle ("Track " + tn + " aux " + std::to_string (i + 1) + " send");
}

ChannelStripComponent::~ChannelStripComponent()
{
    stopTimer();   // before derived members destruct (base Timer::~Timer is too late)
    engine.removeChangeCallback (this);
    for (int p = 0; p < kNumAutomationParams; ++p)
        recordAutomation ((AutomationParam) p, false, 0.0f);

    // If a popup editor is still open when the strip dies, destroy its body
    // NOW (synchronously) rather than via close()'s deferred callAsync: on the
    // app-quit path the message loop has already exited, so a deferred body
    // teardown never runs (leak) or fires during MessageManager shutdown after
    // members are gone. The I/O popup additionally re-parents this strip's live
    // modeSelector / midiActivityLed children, so its body must be gone while
    // those members are still alive - closeAndDeleteBodyNow() runs here, before
    // any member destructs. Same variant MainComponent uses for shutdown.
    shutDownEqEditor();
    auxEditorModal.closeAndDeleteBodyNow();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // The native windows go synchronously here; no deferred message-loop tick is
    // involved, so a quit with one open is safe.
    compEditor.reset();
    compEditorDim.reset();
    builtinEditorWindow.reset();
    builtinEditorDim.reset();
    sfzLibraryWindow.reset();
    sfzLibraryDim.reset();
    sfzLibraryHider.restore();
   #endif
    ioConfigModal.closeAndDeleteBodyNow();
    // FreezeDialog's destructor cancels a BounceEngine render against the
    // engine and the HW-insert editor talks to the strip - both must run
    // now, not on a deferred message-loop tick after members are gone.
    hardwareInsertModal.closeAndDeleteBodyNow();
    freezeModal.closeAndDeleteBodyNow();
    // Drop the cached editor BEFORE the strip's PluginSlot destructs,
    // since the editor's destructor calls editorBeingDeleted on its
    // owning AudioProcessor. dropPluginEditor() also closes the modal.
    dropPluginEditor (NativeEditorTeardown::Destroy);
}

void ChannelStripComponent::rebuildMidiInputDropdown()
{
    midiInputSelector.clear (juce::dontSendNotification);
    midiInputSelector.addItem ("None", 1);
    const auto& inputs = engine.getMidiInputDevices();
    for (int i = 0; i < (int) inputs.size(); ++i)
        midiInputSelector.addItem (juce::String (inputs[i].name), 2 + i);

    // Prefer identifier-based selection when we have one - it survives
    // device-list reordering. Fall back to the raw index for older
    // sessions / never-touched tracks.
    int idx = -1;
    if (track.midiInputIdentifier.isNotEmpty())
    {
        for (int i = 0; i < (int) inputs.size(); ++i)
        {
            if (track.midiInputIdentifier == juce::String (inputs[i].identifier))
            {
                idx = i; break;
            }
        }
    }
    else
    {
        idx = track.midiInputIndex.load (std::memory_order_relaxed);
        if (idx >= (int) inputs.size()) idx = -1;
    }
    track.midiInputIndex.store (idx, std::memory_order_relaxed);
    midiInputSelector.setSelectedId (idx >= 0 ? (2 + idx) : 1,
                                      juce::dontSendNotification);
}

void ChannelStripComponent::rebuildMidiOutputDropdown()
{
    // Mirror of rebuildMidiInputDropdown for the output side. ID 1 =
    // "None" (= idx -1, no external output); 2..N = device index.
    midiOutputSelector.clear (juce::dontSendNotification);
    midiOutputSelector.addItem ("None", 1);
    const auto& outs = engine.getMidiOutputDevices();
    for (int i = 0; i < (int) outs.size(); ++i)
        midiOutputSelector.addItem (juce::String (outs[i].name), 2 + i);

    int idx = -1;
    if (track.midiOutputIdentifier.isNotEmpty())
    {
        for (int i = 0; i < (int) outs.size(); ++i)
        {
            if (track.midiOutputIdentifier == juce::String (outs[i].identifier))
            {
                idx = i; break;
            }
        }
    }
    else
    {
        idx = track.midiOutputIndex.load (std::memory_order_relaxed);
        if (idx >= (int) outs.size()) idx = -1;
    }
    track.midiOutputIndex.store (idx, std::memory_order_relaxed);
    midiOutputSelector.setSelectedId (idx >= 0 ? (2 + idx) : 1,
                                        juce::dontSendNotification);
}

void ChannelStripComponent::layoutEqSection (decltype (eqArea)& stripArea)
{
    static constexpr int kHeaderHeight = 16;
    static constexpr int kModeHeight = 16;
    static constexpr int kPanelPadding = 3;
    const int bandControlHeight = compactMode ? kEqCompactBandControlHeight : kEqRegularBandControlHeight;
    const int bandHeight = kEqBandHeadingHeight + (compactMode ? 1 : 3) * (bandControlHeight + kEqLegendHeight);
    const int graphHeight = std::clamp ((stripArea.getWidth() - 8) * 5 / 11, 52, compactMode ? 72 : 76);
    const int panelHeight = kHeaderHeight + kModeHeight + bandHeight + kEqFilterHeight + kPanelPadding;
    static constexpr int kCompactSpaceForFaderAndOtherModules = 290;
    const int compactEqBudget = stripArea.getHeight() - kCompactSpaceForFaderAndOtherModules;
    const int minimumGraph = timelineExpanded ? 34 : 0;
    const bool controlsFit = ! compactMode || (stripArea.getWidth() >= 96 && compactEqBudget >= panelHeight + minimumGraph);
    const bool showPanel = controlsFit && (! timelineExpanded || timelineEqControlsExpanded);
    const bool showPreview = timelineExpanded && ! showPanel;
    const bool showHeader = showPanel || showPreview;
    // Keep the editable controls when the graph would take space from the fader.
    const bool graphFits = ! compactMode || compactEqBudget >= panelHeight + graphHeight;
    const bool showToggle = timelineExpanded ? controlsFit : showPanel && graphFits;

    hpfKnob.setVisible (showPanel);
    hpfSwitch.setVisible (showPanel);
    lpfKnob.setVisible (showPanel);
    lpfSwitch.setVisible (showPanel);
    eqGraphButton.setVisible (showToggle);
    if (showToggle)
    {
        const bool expanded = timelineExpanded ? showPanel : showEqGraph;
        const char* title = timelineExpanded ? (expanded ? "Collapse EQ controls" : "Expand EQ controls")
                                            : (expanded ? "Hide EQ response graph" : "Show EQ response graph");
        eqGraphButton.setButtonText (timelineExpanded ? (expanded ? L"▴" : L"▾") : L"∿");
        eqGraphButton.setTitle (getTitle() + " " + title);
        eqGraphButton.setTooltip (title);
    }
    eqHeaderBtn->setVisible (showHeader);
    eqCompactButton.setVisible (! showHeader);
    eqShapeCells = {};
    for (std::size_t i = 0; i < eqRows.size(); ++i)
    {
        auto& row = eqRows[i];
        const bool showBand = showPanel && (! compactMode || i == compactEqBand);
        row.gain->setVisible (showBand);
        row.freq->setVisible (showBand);
        if (row.q != nullptr) row.q->setVisible (showBand);
        row.rowLabel.setVisible (showPanel);
    }

    eqGraphArea = {};
    if (! showHeader)
    {
        const auto header = stripArea.removeFromTop (20).reduced (4, 0);
        eqCompactButton.setBounds (header);
        eqModeArea = stripArea.removeFromTop (kModeHeight).reduced (4, 0);
        eqArea = header.getUnion (eqModeArea);
        eqBandArea = {};
        eqFilterArea = {};
        layoutEqModeButtons();
        stripArea.removeFromTop (4);
        return;
    }

    static constexpr int headerHeight = kHeaderHeight + kModeHeight + kPanelPadding;
    const int visibleGraphHeight = showPreview ? std::clamp (compactEqBudget - headerHeight, 34, std::min (60, graphHeight))
                                 : timelineExpanded ? std::min (graphHeight, compactEqBudget - panelHeight)
                                 : graphFits && showEqGraph ? graphHeight : 0;
    eqArea = stripArea.removeFromTop ((showPanel ? panelHeight : headerHeight) + visibleGraphHeight);
    stripArea.removeFromTop (compactMode ? 4 : 3);
    auto body = eqArea.reduced (3, 0);
    auto header = body.removeFromTop (kHeaderHeight);
    const int titleCentre = header.getCentreX();
    if (showToggle)
        eqGraphButton.setBounds (header.removeFromRight (22).reduced (1));
    eqHeaderBtn->setLabelCentreOffset (titleCentre - header.getCentreX());
    eqHeaderBtn->setBounds (header);

    eqModeArea = body.removeFromTop (kModeHeight);
    layoutEqModeButtons();
    if (visibleGraphHeight > 0)
        eqGraphArea = body.removeFromTop (visibleGraphHeight).reduced (1, 1);
    if (! showPanel)
    {
        eqBandArea = {};
        eqFilterArea = {};
        refreshEqGraph();
        return;
    }

    eqBandArea = body.removeFromTop (bandHeight);
    auto controls = eqBandArea;
    auto headings = controls.removeFromTop (kEqBandHeadingHeight);
    for (std::size_t i = eqRows.size(); i > 0; --i)
        eqRows[i - 1].rowLabel.setBounds (headings.removeFromLeft (headings.getWidth() / static_cast<int> (i)));

    if (compactMode)
    {
        auto& row = eqRows[compactEqBand];
        auto captions = controls.removeFromTop (kEqLegendHeight);
        for (int i = 0; i < 3; ++i)
            eqLegends[static_cast<std::size_t> (i)] = captions.removeFromLeft (captions.getWidth() / (3 - i));
        row.freq->setBounds (controls.removeFromLeft (eqLegends[0].getWidth()));
        const auto middle = controls.removeFromLeft (eqLegends[1].getWidth());
        if (row.q != nullptr) row.q->setBounds (middle);
        else eqShapeCells[compactEqBand] = middle;
        row.gain->setBounds (controls);
    }
    else
    {
        for (std::size_t axis = 0; axis < eqLegends.size(); ++axis)
        {
            eqLegends[axis] = controls.removeFromTop (kEqLegendHeight);
            auto cells = controls.removeFromTop (bandControlHeight);
            for (std::size_t i = eqRows.size(); i > 0; --i)
            {
                auto& row = eqRows[i - 1];
                const auto cell = cells.removeFromLeft (cells.getWidth() / static_cast<int> (i));
                if (axis == 0) row.freq->setBounds (cell);
                else if (axis == 2) row.gain->setBounds (cell);
                else if (row.q != nullptr) row.q->setBounds (cell);
                else eqShapeCells[i - 1] = cell;
            }
        }
    }

    eqFilterArea = body.removeFromTop (kEqFilterHeight);
    const int toggleWidth = std::clamp (eqFilterArea.getWidth() / 4 - 2, 0, imgui::kConsoleToggleMaxWidth);
    const auto placeFilter = [toggleWidth] (auto cell, auto& knob, auto& button)
    {
        cell.reduce (1, 1);
        cell = cell.withSizeKeepingCentre (std::min (cell.getWidth(), toggleWidth + 36), cell.getHeight());
        const auto switchArea = cell.removeFromLeft (toggleWidth);
        button.setBounds (switchArea.withSizeKeepingCentre (switchArea.getWidth(), imgui::kConsoleToggleHeight));
        knob.setBounds (cell);
    };
    auto filterCells = eqFilterArea;
    placeFilter (filterCells.removeFromLeft (filterCells.getWidth() / 2), hpfKnob, hpfSwitch);
    placeFilter (filterCells, lpfKnob, lpfSwitch);
    refreshEqGraph();
}

void ChannelStripComponent::layoutEqModeButtons()
{
    auto row = eqModeArea.reduced (1, 0);
    const bool fullLabels = row.getWidth() >= 144;
    const bool shortLabels = ! fullLabels && row.getWidth() >= 82;
    eqDigitalButton.setButtonText (fullLabels ? "Digital" : (shortLabels ? "DIGITAL" : "D"));
    eqETypeButton.setButtonText (fullLabels ? "E-Type" : "E");
    eqGTypeButton.setButtonText (fullLabels ? "G-Type" : "G");
    eqDigitalButton.setBounds (row.removeFromLeft (shortLabels ? 49 : row.getWidth() / 3));
    eqETypeButton.setBounds (row.removeFromLeft (row.getWidth() / 2));
    eqGTypeButton.setBounds (row);
}

void ChannelStripComponent::setCompSectionVisible (bool visible)
{
    if (compModeButton != nullptr) compModeButton->setVisible (visible);
    optoGainKnob    .setVisible (visible);  optoGainLabel   .setVisible (visible);
    optoLimitButton .setVisible (visible);
    fetOutputKnob   .setVisible (visible);  fetOutputLabel  .setVisible (visible);
    fetAttackKnob   .setVisible (visible);  fetAttackLabel  .setVisible (visible);
    fetReleaseKnob  .setVisible (visible);  fetReleaseLabel .setVisible (visible);
    fetRatioKnob    .setVisible (visible);  fetRatioLabel   .setVisible (visible);
    vcaRatioKnob    .setVisible (visible);  vcaRatioLabel   .setVisible (visible);
    vcaOutputKnob   .setVisible (visible);  vcaOutputLabel  .setVisible (visible);

    // Re-apply the per-mode filter so only the active mode's knobs are
    // shown. Without this, flipping out of TIMELINE (or any path that
    // re-shows the section) leaves every mode's knobs visible at the
    // same physical positions and they overlap.
    if (visible)
    {
        refreshCompModeButtonState();
        refreshCompKnobVisibility();
    }
    else if (compModeButton != nullptr)
    {
        for (const auto face : kChannelCompFaces)
            if (auto* primary = compModeButton->compressorPrimary (face))
            {
                primary->knob.setVisible (false);
                primary->label.setVisible (false);
            }
    }
}

void ChannelStripComponent::setAuxSectionVisible (bool visible)
{
    for (auto& l : auxIndexLabels)  l.setVisible (visible);
    for (auto& k : auxKnobs)        if (k != nullptr) k->setVisible (visible);
    for (auto& l : auxKnobLabels)   l.setVisible (visible);
}

void ChannelStripComponent::setCompactMode (bool compact, bool timelineShown)
{
    if (compactMode == compact && timelineExpanded == timelineShown) return;
    compactMode = compact;
    timelineExpanded = timelineShown;

    setCompSectionVisible (! compact);
    compCompactButton.setVisible (compact);

    if (compact)
    {
        setAuxSectionVisible (false);
        auxCompactButton.setVisible (true);
    }
    else
    {
        auxCompactButton.setVisible (false);
        setAuxSectionVisible (true);
    }

    resized();
    repaint();
}

void ChannelStripComponent::setMixingMode (bool mixing)
{
    if (mixingMode == mixing) return;
    mixingMode = mixing;

    // The mode/input/IN/ARM/PRINT block is hidden in Mixing - those controls
    // are tracking-stage only. The aux send knobs take that real estate.
    // ioConfigButton must hide too: resized() only re-lays-out the I/O region
    // when !mixingMode, so left visible it keeps its stale recording-mode
    // bounds and bleeds out behind the Insert button (still clickable).
    ioConfigButton     .setVisible (! mixing);
    modeSelector       .setVisible (! mixing);
    monitorButton      .setVisible (! mixing);
    armButton          .setVisible (! mixing);
    printButton        .setVisible (! mixing);
    // The 6 input / MIDI selectors are also mode-dependent (a mono track has
    // no R-input selector, an audio track no MIDI selectors). Don't force them
    // all visible here - refreshInputSelectorVisibility() is the single source
    // of truth, gating on BOTH mixingMode and track mode, so it's correct
    // entering AND leaving Mixing. (A plain setVisible(!mixing) here left
    // phantom rows when leaving Mixing onto a mono / MIDI strip.)
    refreshInputSelectorVisibility();

    if (compactMode)
    {
        setAuxSectionVisible (false);
        auxCompactButton.setVisible (true);
    }
    else
    {
        setAuxSectionVisible (true);
        auxCompactButton.setVisible (false);
    }

    resized();
    repaint();
}

// Click semantics for the compact-mode placeholder buttons:
//   - Click while no popup is open -> open this section's popup
//   - Click while THIS popup is already open -> close it (toggle off)
//   - Click while the OTHER popup is open -> close the other, open this one
// The mutual-exclusion path lets the user move quickly between EQ and COMP
// without first having to dismiss the open dialog manually.
void ChannelStripComponent::openPluginPicker()
{
    // MIDI tracks need an instrument plugin (synth / sampler) - the strip
    // routes per-track MIDI events into the slot. Mono / Stereo tracks
    // route audio through the slot, which only makes sense for effect
    // plugins; instrument plugins ignore the audio input entirely and
    // (in the case of some VSTGUI-based instruments) fail to render
    // their UI when loaded as an audio insert. A FROZEN MIDI track is an
    // audio source (the baked WAV), so its slot takes effects and the
    // hardware insert - the instrument is baked in and stays bypassed.
    const bool isMidiTrack =
        track.mode.load (std::memory_order_relaxed) == (int) Track::Mode::Midi;
    const bool frozenNow = track.frozen.load (std::memory_order_relaxed);
    const auto kind = (isMidiTrack && ! frozenNow)
                        ? pluginpicker::PluginKind::Instruments
                        : pluginpicker::PluginKind::Effects;

    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    auto openHwEditor = [safe]
    {
        if (auto* self = safe.getComponent())
            self->openHardwareInsertEditor();
    };

    // Two-step flow: chooser modal first (Hardware / Soundfont / Plugin)
    // so the plugin list isn't the user's only path. Picking "Plugin"
    // from the chooser routes to the existing openPickerMenu - same
    // callbacks below.
    auto onChange = [safe]
                                    {
                                        auto* self = safe.getComponent();
                                        if (self == nullptr) return;
   #if DUSKSTUDIO_HAS_MULTISAMPLE
                                        self->engine.cancelNativeMultisampleLoad (self->trackIndex);
   #endif
                                        // Picking a plugin flips the strip back to Plugin mode
                                        // (overriding any prior Hardware selection on this slot).
                                        auto& chStrip = self->engine.getChannelStrip (self->trackIndex);
                                        chStrip.insertMode.store (ChannelStrip::kInsertPlugin,
                                                                  std::memory_order_release);

                                        // One host per insert: a successful JUCE load evicts any
                                        // native slot - the audio chain checks natives first, so a
                                        // lingering native would silently shadow the picked plugin.
                                        const bool hadLiveNative = chStrip.isNativeClapLoaded()
                                            || chStrip.isNativeLv2Loaded()
                                            || chStrip.isNativeVst3Loaded()
                                            || chStrip.isNativeAuLoaded()
                                            || chStrip.isNativeMultisampleLoaded()
                                            || chStrip.isBuiltinLoaded();
                                        if (self->pluginSlot.isLoaded()
                                            && (hadLiveNative
                                                || chStrip.nativeInsertRestoreFailed()))
                                        {
   #if DUSKSTUDIO_HAS_NATIVE_CLAP
                                            self->clapEditor.reset();   // references the dying instance
   #endif
   #if DUSKSTUDIO_HAS_NATIVE_LV2
                                            self->lv2Editor.reset();
   #endif
   #if DUSKSTUDIO_HAS_NATIVE_VST3
                                            self->vst3Editor.reset();
   #endif
   #if DUSKSTUDIO_HAS_NATIVE_AU
                                            self->auEditor.reset();
   #endif
   #if DUSKSTUDIO_HAS_MULTISAMPLE
                                            self->drainMultisampleLoads();
                                            self->multisampleEditor.reset();
                                            self->multisampleEditorOwner = nullptr;
   #endif
                                            if (hadLiveNative) self->engine.suspendProcessing();
                                            chStrip.unloadNativeClap();
                                            chStrip.unloadNativeLv2();
                                            chStrip.unloadNativeVst3();
                                            chStrip.unloadNativeAu();
                                            chStrip.unloadNativeMultisample();
                                            chStrip.unloadBuiltin();
                                            if (hadLiveNative) self->engine.resumeProcessing();
                                            self->track.nativeClapPath = {};
                                            self->track.nativeClapPluginId = {};
                                            self->track.nativeClapStateBase64 = {};
                                            self->track.nativeLv2Path = {};
                                            self->track.nativeLv2PluginId = {};
                                            self->track.nativeLv2StateBase64 = {};
                                            self->track.nativeVst3Path = {};
                                            self->track.nativeVst3PluginId = {};
                                            self->track.nativeVst3StateBase64 = {};
                                            self->track.nativeAuIdentifier = {};
                                            self->track.nativeAuStateBase64 = {};
                                            self->track.nativeMultisamplePath = {};
                                            self->track.nativeMultisampleStateBase64 = {};
                                            self->track.nativeMultisampleLocator.reset();
                                            self->track.builtinUnitId.clear();
                                            self->track.builtinStateBase64.clear();
                                        }

                                        // Loading an instrument (soundfont or VST/LV2 synth) on a
                                        // non-MIDI track leaves the strip silent - instrument
                                        // ignores audio input, no MIDI source feeds it. Flip the
                                        // track to MIDI automatically so the user doesn't have to.
                                        // setSelectedId on the mode selector fires its own change
                                        // handler which publishes the new mode atomically and
                                        // refreshes I/O / slot button visibility consistently.
                                        if (self->pluginSlot.isLoadedPluginInstrument())
                                            self->adoptInstrumentTrackDefaults();

                                        // Close the modal synchronously so the cached editor
                                        // (still bound to the just-replaced processor) gets
                                        // detached from the parent component before the next
                                        // paint cycle. The cached editor unique_ptr is dropped
                                        // by refreshPluginSlotButton when it sees the slot's
                                        // processor pointer change.
                                        //
                                        // Defer that drop + the slot-button refresh by one
                                        // message-loop tick so it doesn't run inside the
                                        // picker's own dismissal stack. Plugin destructors on
                                        // Linux frequently do X11 / OpenGL cleanup that
                                        // confuses Mutter when fired during another widget's
                                        // teardown - this single-tick gap is what stops the
                                        // Replace plugin... action from crashing the DAW (or
                                        // the entire compositor).
                                        //
                                        // Auto-open the new plugin's editor so a pick / replace
                                        // immediately surfaces the GUI. Sequence each step on its
                                        // own message-loop tick: close (now) -> refresh (next
                                        // tick) -> open (the tick after that). The two-tick gap
                                        // separates the old editor's destruction from the new
                                        // editor's construction so plugins with fragile lifecycle
                                        // teardown (Diva, MininnDrum) don't see destroy+create
                                        // collapse into a single frame.
                                        self->closePluginEditor();
                                        juce::Component::SafePointer<ChannelStripComponent> deferred (self);
                                        dusk::callAsync ([deferred]
                                        {
                                            auto* s = deferred.getComponent();
                                            if (s == nullptr) return;
                                            s->refreshPluginSlotButton();
                                            juce::Component::SafePointer<ChannelStripComponent> openLater (s);
                                            dusk::callAsync ([openLater]
                                            {
                                                auto* ss = openLater.getComponent();
                                                if (ss == nullptr) return;
                                                if (ss->pluginSlot.isLoaded())
                                                    ss->openEditorForPick();
                                            });
                                        });
                                    };

    // The loaders never open an editor, so session restores and scripted loads
    // stay closed; a pick opens one here, or from onChange for standard-host rows.
    const auto loadThenOpen = [safe] (auto load)
    {
        return [safe, load] (const auto&... args)
        {
            if (auto* self = safe.getComponent(); self != nullptr && (self->*load) (args...))
                self->openEditorForPick();
        };
    };

    // Native CLAP route - effects and instruments both load through the channel's
    // native host (the picker merges whichever kind fits the slot). Without the
    // host the callback stays empty so the picker shows no CLAP rows.
    std::function<void (const juce::File&, const juce::String&)> onClap;
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    onClap = loadThenOpen (&ChannelStripComponent::loadNativeClapForChannel);
#endif
    // Native LV2 route - same shape; native rows replace the JUCE LV2 rows.
    std::function<void (const juce::File&, const juce::String&)> onLv2;
#if DUSKSTUDIO_HAS_NATIVE_LV2
    onLv2 = loadThenOpen (&ChannelStripComponent::loadNativeLv2ForChannel);
#endif
    // Native VST3 route - same shape; native rows replace the JUCE VST3 rows.
    std::function<void (const juce::File&, const juce::String&)> onVst3;
#if DUSKSTUDIO_HAS_NATIVE_VST3
    onVst3 = loadThenOpen (&ChannelStripComponent::loadNativeVst3ForChannel);
#endif

    // Soundfont route - the native multisample rung; instruments only.
    std::function<void (const juce::File&)> onSoundfont;
#if DUSKSTUDIO_HAS_MULTISAMPLE
    onSoundfont = [safe] (const auto& file)
    {
        if (auto* self = safe.getComponent())
            self->loadNativeMultisampleForChannel (
                std::filesystem::u8path (file.getFullPathName().toStdString()), {}, true);
    };
#endif

    std::function<void (const juce::String&)> onAu;
#if DUSKSTUDIO_HAS_NATIVE_AU
    onAu = loadThenOpen (&ChannelStripComponent::loadNativeAuForChannel);
#endif

    std::function<void (const std::string&)> onBuiltin =
        loadThenOpen (&ChannelStripComponent::loadBuiltinForChannel);
    std::function<void()> onSfzLibrary;
#if DUSKSTUDIO_HAS_MULTISAMPLE && DUSKSTUDIO_HAS_NATIVE_UI
    onSfzLibrary = [safe] { if (auto* self = safe.getComponent()) self->openSfzLibrary(); };
#endif

    pluginpicker::openInsertChooser (pluginSlot,
                                      pluginSlotButton,
                                      std::move (onChange),
                                      kind,
                                      std::move (openHwEditor),
                                      std::move (onClap),
                                      std::move (onLv2),
                                      std::move (onVst3),
                                      std::move (onSoundfont),
                                      std::move (onAu),
                                      std::move (onBuiltin), std::move (onSfzLibrary));
}

void ChannelStripComponent::openHardwareInsertEditor()
{
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    engine.cancelNativeMultisampleLoad (trackIndex);
   #endif
    // Replacing an offline native placeholder with hardware is an explicit
    // recovery choice. Clear the preserved native reference first; otherwise
    // its failure flag wins the slot label/menu and the next save resurrects
    // the plug-in alongside the hardware insert.
    if (engine.getChannelStrip (trackIndex).nativeInsertRestoreFailed())
        unloadPluginSlot();

    // Flip the strip to Hardware mode FIRST so the audio thread's
    // crossfade gate (Phase 3) starts ramping in even before the user
    // touches a control. The editor itself mutates `track.hardwareInsert`
    // via AtomicSnapshot::publish + scalar atomic stores.
    engine.getChannelStrip (trackIndex)
        .insertMode.store (ChannelStrip::kInsertHardware,
                            std::memory_order_release);
    refreshPluginSlotButton();

    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    auto editor = std::make_unique<HardwareInsertEditor> (
        track.hardwareInsert,
        engine.getDeviceManager(),
        [safe]
        {
            if (auto* self = safe.getComponent())
            {
                self->hardwareInsertModal.close();
                self->refreshPluginSlotButton();
            }
        },
        /*embedded*/ false,
        /*allowMono*/ track.mode.load (std::memory_order_relaxed)
                          == (int) Track::Mode::Mono);

    // Top-level host like every sibling modal - hosting on the immediate
    // parent (ConsoleView) leaves the transport and menu clickable outside
    // the dim, and a stage switch hides the modal with the view.
    auto* parent = getTopLevelComponent();
    hardwareInsertModal.show (*parent, std::move (editor));
}

void ChannelStripComponent::removeHardwareInsert()
{
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    engine.cancelNativeMultisampleLoad (trackIndex);
   #endif
    // The crossfade gate ramps the insert out click-free on the mode flip;
    // enabled=false parks the params so a later re-engage starts clean.
    engine.getChannelStrip (trackIndex)
        .insertMode.store (ChannelStrip::kInsertEmpty, std::memory_order_release);
    track.hardwareInsert.enabled.store (false, std::memory_order_relaxed);
    refreshPluginSlotButton();
}

void ChannelStripComponent::unloadPluginSlot()
{
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    engine.cancelNativeMultisampleLoad (trackIndex);
   #endif
    // Close any open editor BEFORE the plugin is destroyed - the editor
    // holds a reference back to the AudioProcessor and would crash on
    // teardown otherwise.
    closePluginEditor();

    // Native CLAP insert: drop our editor + tear down the slot under the engine
    // gate, then return the strip to the empty-insert resting state. Linux-only.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    auto& strip = engine.getChannelStrip (trackIndex);
    if (strip.isNativeClapLoaded())
    {
        clapEditor.reset();
        engine.suspendProcessing();
        strip.unloadNativeClap();
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
        engine.resumeProcessing();
        track.nativeClapPath = {};
        track.nativeClapPluginId = {};
        track.nativeClapStateBase64 = {};
        refreshPluginSlotButton();
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    {
        auto& lv2Strip = engine.getChannelStrip (trackIndex);
        if (lv2Strip.isNativeLv2Loaded())
        {
            lv2Editor.reset();   // references the dying instance
            engine.suspendProcessing();
            lv2Strip.unloadNativeLv2();
            lv2Strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
            engine.resumeProcessing();
            track.nativeLv2Path = {};
            track.nativeLv2PluginId = {};
            track.nativeLv2StateBase64 = {};
            refreshPluginSlotButton();
            return;
        }
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    {
        auto& vst3Strip = engine.getChannelStrip (trackIndex);
        if (vst3Strip.isNativeVst3Loaded())
        {
            vst3Editor.reset();   // references the dying instance
            engine.suspendProcessing();
            vst3Strip.unloadNativeVst3();
            vst3Strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
            engine.resumeProcessing();
            track.nativeVst3Path = {};
            track.nativeVst3PluginId = {};
            track.nativeVst3StateBase64 = {};
            refreshPluginSlotButton();
            return;
        }
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    {
        auto& auStrip = engine.getChannelStrip (trackIndex);
        if (auStrip.isNativeAuLoaded())
        {
            auEditor.reset();
            engine.suspendProcessing();
            auStrip.unloadNativeAu();
            auStrip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
            engine.resumeProcessing();
            track.nativeAuIdentifier = {};
            track.nativeAuStateBase64 = {};
            refreshPluginSlotButton();
            return;
        }
    }
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    {
        auto& msStrip = engine.getChannelStrip (trackIndex);
        if (msStrip.isNativeMultisampleLoaded())
        {
            drainMultisampleLoads();     // join the loader before parking audio
            multisampleEditor.reset();   // references the dying instance
            multisampleEditorOwner = nullptr;
            engine.suspendProcessing();
            msStrip.unloadNativeMultisample();
            msStrip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
            engine.resumeProcessing();
            track.nativeMultisamplePath = {};
            track.nativeMultisampleStateBase64 = {};
            track.nativeMultisampleLocator.reset();
            refreshPluginSlotButton();
            return;
        }
    }
#endif

    {
        auto& builtinStrip = engine.getChannelStrip (trackIndex);
        if (builtinStrip.isBuiltinLoaded())
        {
            // The editor's view holds the slot by reference, so it goes first.
            closeBuiltinEditorPopup();
            engine.suspendProcessing();
            builtinStrip.unloadBuiltin();
            builtinStrip.insertMode.store (ChannelStrip::kInsertPlugin,
                                           std::memory_order_release);
            engine.resumeProcessing();
            track.builtinUnitId.clear();
            track.builtinStateBase64.clear();
            refreshPluginSlotButton();
            return;
        }
    }

    // A failed load can leave only the preserved session reference, with no
    // native instance for the format-specific branches above to match.
    auto& failedStrip = engine.getChannelStrip (trackIndex);
    if (failedStrip.nativeInsertRestoreFailed())
    {
        failedStrip.unloadNativeClap();
        failedStrip.unloadNativeLv2();
        failedStrip.unloadNativeVst3();
        failedStrip.unloadNativeAu();
        failedStrip.unloadNativeMultisample();
        failedStrip.unloadBuiltin();
        track.nativeClapPath = {};
        track.nativeClapPluginId = {};
        track.nativeClapStateBase64 = {};
        track.nativeLv2Path = {};
        track.nativeLv2PluginId = {};
        track.nativeLv2StateBase64 = {};
        track.nativeVst3Path = {};
        track.nativeVst3PluginId = {};
        track.nativeVst3StateBase64 = {};
        track.nativeAuIdentifier = {};
        track.nativeAuStateBase64 = {};
        track.nativeMultisamplePath = {};
        track.nativeMultisampleStateBase64 = {};
        track.nativeMultisampleLocator.reset();
        track.builtinUnitId.clear();
        track.builtinStateBase64.clear();
        refreshPluginSlotButton();
        return;
    }

    pluginSlot.unload();
    refreshPluginSlotButton();
}

void ChannelStripComponent::showPluginSlotMenu()
{
    juce::PopupMenu menu;
    const bool nativeLoaded = engine.getChannelStrip (trackIndex).isNativeClapLoaded()
                           || engine.getChannelStrip (trackIndex).isNativeLv2Loaded()
                           || engine.getChannelStrip (trackIndex).isNativeVst3Loaded()
                           || engine.getChannelStrip (trackIndex).isNativeAuLoaded()
                           || engine.getChannelStrip (trackIndex).isNativeMultisampleLoaded()
                           || engine.getChannelStrip (trackIndex).isBuiltinLoaded();
    if (pluginSlot.isLoaded() || nativeLoaded)
    {
        // Editor toggle headline so right-click ALSO becomes a way to open
        // the plugin GUI (some users find right-click more discoverable).
        const bool builtinLoaded = engine.getChannelStrip (trackIndex).isBuiltinLoaded();
        const bool editorOpen = builtinLoaded ? isBuiltinEditorOpen() : isPluginEditorOpen();
        menu.addItem (2001, editorOpen ? "Close editor" : "Open editor");
        menu.addSeparator();
        menu.addItem (2002, "Replace insert...");
        menu.addItem (2003, "Remove plugin");
        // Crash/auto-bypass recovery is a JUCE-slot concept (native hosts run
        // in-process without the watchdog).
        if (! nativeLoaded)
        {
            if (pluginSlot.wasCrashed())
                menu.addItem (2004, "Re-enable plugin (crashed)");
            else if (pluginSlot.wasAutoBypassed())
                menu.addItem (2004, "Re-enable plugin (auto-bypassed)");
        }
        // MIDI Learn for the last parameter the user touched via the plugin's
        // own UI. Disabled when no parameter has been touched since the slot
        // loaded (no last-touched stamp to bind to). Native slots track
        // touches from their editors.
        {
            const int lastParam = engine.getChannelStrip (trackIndex)
                                        .insertLastTouchedParamIndex();
            menu.addSeparator();
            menu.addItem (2005,
                           "MIDI Learn last-touched parameter",
                           lastParam >= 0);
        }
    }
    else if (pluginSlot.wasCrashed())
    {
        // The reaper drops the dead connection, so a crashed slot does not
        // read as loaded. Without its own branch the recovery the button's
        // label points at would not be on the menu at all.
        menu.addItem (2002, "Replace insert...");
        menu.addItem (2003, "Remove plugin");
        menu.addItem (2004, "Re-enable plugin (crashed)");
    }
    else if (engine.getChannelStrip (trackIndex).nativeInsertRestoreFailed())
    {
        menu.addItem (2002, "Replace insert...");
        menu.addItem (2003, "Remove plugin");
    }
    else if (engine.getChannelStrip (trackIndex).insertMode.load (std::memory_order_acquire)
                 == ChannelStrip::kInsertHardware)
    {
        menu.addItem (2006, "Edit hardware insert...");
        menu.addSeparator();
        menu.addItem (2002, "Replace insert...");
        menu.addItem (2007, "Remove hardware insert");
    }
    else
    {
        menu.addItem (2010, "Add insert...");
    }
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    menu.addSeparator();
    menu.addItem (2011, "SFZ Manager...");
   #endif

    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    showContextMenu (menu, pluginSlotButton,
        [safe] (int result)
        {
            auto* self = safe.getComponent();
            if (self == nullptr || result <= 0) return;
            switch (result)
            {
                case 2001:
                    if (self->engine.getChannelStrip (self->trackIndex).isBuiltinLoaded())
                        self->openBuiltinEditorPopup();
                    else
                        self->togglePluginEditor();
                    break;
                case 2002: self->openPluginPicker(); break;
                case 2003: self->unloadPluginSlot();               break;
                case 2006: self->openHardwareInsertEditor();       break;
                case 2007: self->removeHardwareInsert();           break;
                case 2004: self->pluginSlot.clearAutoBypass();     break;
                case 2005:
                    // Fire the MIDI Learn workflow targeting THIS
                    // track's plugin slot. The pending state stores
                    // only the track; the resolve site (TransportBar's
                    // timer) reads the slot's last-touched param at
                    // the moment a MIDI source arrives so the param
                    // index reflects what the user moved between
                    // clicking Learn and triggering the controller.
                    midilearn::showLearnMenu (
                        self->pluginSlotButton, self->session,
                        MidiBindingTarget::TrackPluginParam,
                        self->trackIndex);
                    break;
                case 2010: self->openPluginPicker(); break;
                case 2011: self->openSfzLibrary(); break;
                default: break;
            }
        });
}

void ChannelStripComponent::refreshInsertButtonForCapture()
{
    refreshPluginSlotButton();
    if (insertBypassLed != nullptr) insertBypassLed->refresh();
    repaint();
}

void ChannelStripComponent::refreshMetersForCapture()
{
    timerCallback();
}

LevelBarDraw ChannelStripComponent::inputBarFor (const LevelBallistics& level, float span) const
{
    return inputBarDraw (level.displayed, inputMeterFrac (level.displayed),
                         level.peak, inputMeterFrac (level.peak), span);
}

float ChannelStripComponent::inputMeterFrac (float db) const
{
    const auto& faderRange = faderSlider.getNormalisableRange();
    const double clamped = jlimit ((double) faderRange.start,
                                   (double) faderRange.end,
                                   (double) db);
    return (float) jlimit (0.0, 1.0, faderRange.convertTo0to1 (clamped));
}

bool ChannelStripComponent::insertSlotOccupied() const
{
    auto& st = engine.getChannelStrip (trackIndex);
    if (st.isNativeClapLoaded() || st.isNativeLv2Loaded() || st.isNativeVst3Loaded()
        || st.isNativeAuLoaded()
        || st.isNativeMultisampleLoaded()
        || st.isBuiltinLoaded())
        return true;
    if (pluginSlot.isLoaded())
        return true;
    return st.insertMode.load (std::memory_order_acquire) == ChannelStrip::kInsertHardware;
}

bool ChannelStripComponent::hardwareInsertUnrouted() const
{
    if (engine.getChannelStrip (trackIndex).insertMode.load (std::memory_order_acquire)
            != ChannelStrip::kInsertHardware)
        return false;
    const auto routing = track.hardwareInsert.routing.current();
    return routing.outputChL < 0 && routing.outputChR < 0
        && routing.inputChL < 0 && routing.inputChR < 0;
}

void ChannelStripComponent::refreshPluginSlotButton()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // Every load and unload path lands here, so this is the one place that has
    // to notice the editor is showing a unit the slot no longer holds. The
    // view holds the slot by reference.
    if (builtinEditorWindow != nullptr && builtinEditorWindow->isOpen()
        && ! engine.getChannelStrip (trackIndex).isBuiltinLoaded())
        closeBuiltinEditorPopup();
   #endif

    // Before any of the per-rung early-returns below: a clone / undo replay can
    // destroy or replace an instance without going through the UI, and the editors
    // hold a reference to it on a live timer.
    syncNativeEditorOwners();
#if DUSKSTUDIO_HAS_MULTISAMPLE
    syncMultisampleEditorOwner();
#endif
    auto nativeLabel = [] (const juce::String& name, bool offline)
    {
        return offline
            ? juce::String (juce::CharPointer_UTF8 ("\xe2\x9a\xa0 ")) + name + " (offline)"
            : juce::String (juce::CharPointer_UTF8 ("\xe2\x96\xbe ")) + name;
    };
    auto setNativeTooltip = [this] (bool offline)
    {
        pluginSlotButton.setTooltip (offline
            ? "This plug-in is offline after a restore or reactivation failure. "
              "Its saved reference and state will be preserved. Right-click to "
              "replace or remove it."
            : "Click to toggle the plug-in editor; right-click for Replace / Remove.");
    };
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    if (engine.hasPendingMultisampleLoad (trackIndex))
    {
        const auto name = engine.pendingMultisampleName (trackIndex);
        const auto label = (name.empty() ? std::string ("Soundfont") : name) + " (loading)";
        pluginSlotButton.setTooltip ("The soundfont is loading. Wait for loading to finish before rendering.");
        if (label == lastSlotName) return;
        lastSlotName = label;
        pluginSlotButton.setButtonText (label);
        return;
    }
   #endif
    // Native CLAP insert - name from the loaded .clap bundle. The JUCE pluginSlot is
    // empty for a native insert, so this must precede the slot-based bookkeeping below
    // (which would otherwise mislabel "Insert" and drop the live clap editor). Linux-only.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (engine.getChannelStrip (trackIndex).isNativeClapLoaded())
    {
        const auto nm = juce::File (engine.getChannelStrip (trackIndex)
                                      .getNativeClapSlot().getPath())
                          .getFileNameWithoutExtension();
        const bool offline = engine.getChannelStrip (trackIndex).nativeClapReloadFailed();
        const auto label = nativeLabel (nm, offline);
        setNativeTooltip (offline);
        if (label == lastSlotName) return;
        lastSlotName = label;
        pluginSlotButton.setButtonText (label);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    if (engine.getChannelStrip (trackIndex).isNativeLv2Loaded())
    {
        // Bundle directory name minus the ".lv2" suffix.
        const auto nm = juce::File (engine.getChannelStrip (trackIndex)
                                      .getNativeLv2Slot().getPath())
                          .getFileNameWithoutExtension();
        const bool offline = engine.getChannelStrip (trackIndex).nativeLv2ReloadFailed();
        const auto label = nativeLabel (nm, offline);
        setNativeTooltip (offline);
        if (label == lastSlotName) return;
        lastSlotName = label;
        pluginSlotButton.setButtonText (label);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    if (engine.getChannelStrip (trackIndex).isNativeVst3Loaded())
    {
        const auto nm = juce::File (engine.getChannelStrip (trackIndex)
                                      .getNativeVst3Slot().getPath())
                          .getFileNameWithoutExtension();
        const bool offline = engine.getChannelStrip (trackIndex).nativeVst3ReloadFailed();
        const auto label = nativeLabel (nm, offline);
        setNativeTooltip (offline);
        if (label == lastSlotName) return;
        lastSlotName = label;
        pluginSlotButton.setButtonText (label);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    if (engine.getChannelStrip (trackIndex).isNativeAuLoaded())
    {
        auto nm = juce::String::fromUTF8 (engine.getChannelStrip (trackIndex)
                                              .getNativeAuSlot().displayName().c_str());
        if (nm.isEmpty()) nm = "Audio Unit";
        const bool offline = engine.getChannelStrip (trackIndex).nativeAuReloadFailed();
        const auto label = nativeLabel (nm, offline);
        setNativeTooltip (offline);
        if (label == lastSlotName) return;
        lastSlotName = label;
        pluginSlotButton.setButtonText (label);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    if (engine.getChannelStrip (trackIndex).isNativeMultisampleLoaded())
    {
        const auto nm = juce::File (juce::String::fromUTF8 (
                            engine.getChannelStrip (trackIndex)
                                  .getNativeMultisampleSlot().getLoadedSoundfontPath().c_str()))
                          .getFileNameWithoutExtension();
        // Clearing the soundfont in the editor leaves the rung loaded but empty -
        // show the generic label rather than a bare arrow. Handled in-branch so a
        // loaded multisample never reaches the JUCE-slot bookkeeping below, which
        // describes an insert this strip isn't running.
        const bool offline = engine.getChannelStrip (trackIndex)
                                   .nativeMultisampleReloadFailed();
        const auto label = nm.isNotEmpty() ? nativeLabel (nm, offline)
                                           : juce::String ("Insert");
        setNativeTooltip (offline);
        if (label == lastSlotName) return;
        lastSlotName = label;
        pluginSlotButton.setButtonText (label);
        return;
    }
#endif

    if (engine.getChannelStrip (trackIndex).isBuiltinLoaded())
    {
        const auto nm = engine.getChannelStrip (trackIndex).getBuiltinSlot().displayName();
        const bool offline = engine.getChannelStrip (trackIndex).builtinReloadFailed();
        const auto label = nativeLabel (nm, offline);
        setNativeTooltip (offline);
        if (label == lastSlotName) return;
        lastSlotName = label;
        pluginSlotButton.setButtonText (label);
        return;
    }

    // A failed session restore may have unloaded the instance completely. The
    // saved path/state still belong to this slot, so keep an explicit offline
    // placeholder instead of making it look empty and healthy.
    if (engine.getChannelStrip (trackIndex).nativeInsertRestoreFailed())
    {
        juce::String name ("native plug-in");
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        if (engine.getChannelStrip (trackIndex).nativeClapReloadFailed())
            name = juce::File (track.nativeClapPath).getFileNameWithoutExtension();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        if (engine.getChannelStrip (trackIndex).nativeLv2ReloadFailed())
            name = juce::File (track.nativeLv2Path).getFileNameWithoutExtension();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        if (engine.getChannelStrip (trackIndex).nativeVst3ReloadFailed())
            name = juce::File (track.nativeVst3Path).getFileNameWithoutExtension();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        if (engine.getChannelStrip (trackIndex).nativeAuReloadFailed())
            name = track.nativeAuIdentifier;
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
        if (engine.getChannelStrip (trackIndex).nativeMultisampleReloadFailed())
            name = juce::File (track.nativeMultisamplePath).getFileNameWithoutExtension();
#endif
        if (engine.getChannelStrip (trackIndex).builtinReloadFailed())
            name = track.builtinUnitId;
        if (name.isEmpty()) name = "native plug-in";

        // A clone / undo replay can empty the JUCE slot while marking the native
        // restore failed, leaving the cached editor on a dying AudioProcessor.
        // The slot-based bookkeeping at the tail never runs on this path.
        if (pluginEditor != nullptr && pluginSlot.getLoadedName().isEmpty())
            dropPluginEditor (NativeEditorTeardown::Destroy);

        const auto label = nativeLabel (name, true);
        setNativeTooltip (true);
        if (label != lastSlotName)
        {
            lastSlotName = label;
            pluginSlotButton.setButtonText (label);
        }
        return;
    }

    const int mode = engine.getChannelStrip (trackIndex)
                       .insertMode.load (std::memory_order_relaxed);
    juce::String label;
    if (mode == ChannelStrip::kInsertHardware)
    {
        // Loaded hardware: show the routed channel pair so the user knows
        // at a glance where the strip is patched. Each side (out / in) is
        // formatted independently - mono when only L is assigned, stereo
        // when both are - and the label falls back to "HW (unrouted)" when
        // neither side has audio routing.
        const auto routing = track.hardwareInsert.routing.current();
        auto formatPair = [] (int l, int r) -> std::string
        {
            if (l < 0 && r < 0) return {};
            if (r < 0)          return dusk::text::format ("%d", l + 1);   // mono
            if (l < 0)          return dusk::text::format ("%d", r + 1);   // mono on R only
            if (l == r)         return dusk::text::format ("%d", l + 1);   // same channel both
            return dusk::text::format ("%d-%d", l + 1, r + 1);             // stereo pair
        };
        const auto out = formatPair (routing.outputChL, routing.outputChR);
        const auto in  = formatPair (routing.inputChL,  routing.inputChR);
        if (out.empty() && in.empty())
            label = "HW (unrouted)";
        else
            label = "HW: out " + (out.empty() ? std::string ("-") : out)
                  + " / in "   + (in.empty()  ? std::string ("-") : in);
    }
    else
    {
        const auto name = pluginSlot.getLoadedName();
        if (name.isNotEmpty())
        {
            // A crashed or stalled insert says so on the button itself, the
            // same two labels the aux lanes paint.
            if (pluginSlot.wasCrashed())
                label = "! " + name + " (crashed)";
            else if (pluginSlot.wasAutoBypassed())
                label = "! " + name + " (stalled)";
            else
                label = juce::String (juce::CharPointer_UTF8 ("\xe2\x96\xbe ")) + name;
        }
        else if (pluginSlot.isOffline())
        {
            // Slot held a plugin in the saved session but couldn't be
            // re-instantiated (plugin missing / moved / format unsupported).
            // Show the saved name with a warning marker so the user knows
            // the slot's saved state is preserved on disk and that
            // reinstalling the plugin will restore it.
            const auto offline = pluginSlot.getOfflineName();
            label = juce::String (juce::CharPointer_UTF8 ("\xe2\x9a\xa0 "))
                  + (offline.isNotEmpty() ? offline : juce::String ("offline"))
                  + " (offline)";
        }
        else
            label = "Insert";
    }

    if (label == lastSlotName) return;
    lastSlotName = label;
    pluginSlotButton.setButtonText (label);

    // Re-fetch the plugin name for the dropPluginEditor / cached-editor
    // bookkeeping below (kept on the same atomic field the old code used).
    const auto name = pluginSlot.getLoadedName();

    // If the plugin was unloaded out from under an open editor (e.g. via
    // the right-click menu's Remove), the cached editor references a
    // now-being-destructed AudioProcessor. Drop it before that processor
    // disappears so we don't leave a dangling pointer in pluginEditor.
    if (name.isEmpty())
        dropPluginEditor (NativeEditorTeardown::Destroy);
    else if (pluginEditor != nullptr
             && pluginEditorOwner != pluginSlot.getInstance())
    {
        // Plugin was Replaced - the cached editor belongs to the prior
        // instance. Drop it so the next Open Editor builds a fresh one
        // for the new instance.
        dropPluginEditor (NativeEditorTeardown::Destroy);
    }
}

void ChannelStripComponent::togglePluginEditor()
{
    // Toggle: if the editor is up, close it; otherwise open. Same shape as
    // the EQ / COMP popup buttons in compact mode.
    if (isPluginEditorOpen())
        closePluginEditor();
    else
        openPluginEditor();
}


bool ChannelStripComponent::isPluginEditorOpen() const noexcept
{
    return pluginEditorModal.isOpen();
}

void ChannelStripComponent::parentHierarchyChanged()
{
    if (pluginEditorModal.hasSeparatePeer())
    {
        if (auto* peer = getPeer()) lastSeenPeerId = peer->getUniqueID();
        return;
    }
    // A fullscreen transition can briefly remove the top-level peer before the
    // replacement arrives. Keep cached editors alive across that null interval,
    // and rebuild only when there is a genuinely different realised peer.
    const auto& modalStack = EmbeddedModal::activeModalStack();
    const bool pluginEditorModalIsTopmost = ! modalStack.empty()
        && modalStack.back() == &pluginEditorModal;
    auto* peer = getPeer();
    const auto transition = observeNativeEditorPeer (
        lastSeenPeerId,
        peer != nullptr ? peer->getUniqueID() : 0,
        static_cast<const void*> (pluginEditorModal.getBody()),
        pluginEditorModalIsTopmost,
        {
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            static_cast<const void*> (clapEditor.get()),
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
            static_cast<const void*> (lv2Editor.get()),
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
            static_cast<const void*> (vst3Editor.get()),
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
            static_cast<const void*> (auEditor.get()),
#endif
        });
    const bool isPeerBoundStandardVst3 = pluginEditor != nullptr
        && (bool) pluginEditor->getProperties().getWithDefault (
            kPeerBoundStandardVst3EditorTag, false);
    const auto standardVst3Reborrow = decidePeerBoundEditorReborrow (
        isPeerBoundStandardVst3,
        pluginEditorModal.getBody() == pluginEditor.get(),
        transition.rebuildNativeEditors,
        pluginEditorModalIsTopmost,
        pluginEditorModalIsTopmost,
        pluginEditorModal.showGeneration(),
        pluginEditorModal.showGeneration());

    if (! transition.rebuildNativeEditors)
        return;

    // Only reopen when the modal is actually borrowing one of the peer-bound
    // editor bodies. OOP and multisample editors do not use these wrappers and
    // must remain undisturbed by this peer-repair path.
    // EmbeddedModal borrows its body, so detach it before destroying a wrapper.
    // Hidden cached wrappers also need rebuilding: their native child remains
    // tied to the old peer even though the modal is currently closed.
    if (transition.reopenNativeEditorNow || transition.deferNativeEditorReopen
        || standardVst3Reborrow.reopenNow || standardVst3Reborrow.deferReopen)
        pluginEditorModal.close();

#if DUSKSTUDIO_HAS_NATIVE_CLAP
    clapEditor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    lv2Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    vst3Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    auEditor.reset();
#endif

    if (standardVst3Reborrow.deferReopen || transition.deferNativeEditorReopen)
        nativeEditorReopenPending = true;
    else if (standardVst3Reborrow.reopenNow || transition.reopenNativeEditorNow)
    {
        nativeEditorReopenPending = false;
        openPluginEditor();
    }
}

bool ChannelStripComponent::openPluginEditorForScenario()
{
    openPluginEditor();
    return isPluginEditorOpen();
}

void ChannelStripComponent::closePluginEditorForScenario()
{
    closePluginEditor();
}

bool ChannelStripComponent::hasOpenPluginEditorForScenario() const noexcept
{
    return isPluginEditorOpen();
}

bool ChannelStripComponent::pluginWindowMissingForScenario() const noexcept
{
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    return clapEditor != nullptr && clapEditor->pluginWindowMissing();
#else
    return false;
#endif
}

std::uint64_t ChannelStripComponent::remoteEditorReportedWindowForScenario() const noexcept
{
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    return remoteEditorReportedWindowId;
   #else
    return 0;
   #endif
}

bool ChannelStripComponent::remoteEditorWindowEmbeddedForScenario() const
{
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    if (remoteEditorEmbed == nullptr || ! isPluginEditorOpen()) return false;
    auto* peer = remoteEditorEmbed->getPeer();
    return peer != nullptr
        && platform::x11WindowIsInside (
               remoteEditorReportedWindowId,
               (std::uint64_t) reinterpret_cast<std::uintptr_t> (peer->getNativeHandle()));
   #else
    return false;
   #endif
}

void ChannelStripComponent::clickMuteForScenario() { muteButton.triggerClick(); }
void ChannelStripComponent::clickSoloForScenario() { soloButton.triggerClick(); }

void ChannelStripComponent::openPluginEditor()
{
    if (isPluginEditorOpen()) return;

    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    auto* parent = getTopLevelComponent();
    if (parent == nullptr) parent = this;

    auto onClose = [safe]
    {
        if (auto* self = safe.getComponent())
            self->closePluginEditor();
    };

    auto requireForeignDisplay = [parent]
    {
       #if JUCE_LINUX
        if (! platform::hasUsableX11Display())
        {
            showDuskAlert (*parent, "Plug-in editor needs Xwayland",
                           "Enable Xwayland to open this plug-in's editor. Audio processing can continue without it.");
            return false;
        }
       #else
        (void) parent;
       #endif
        return true;
    };

    // Native CLAP insert - show our editor (shared instance) borrowed in the modal,
    // so closing hides (not destroys) it. Takes precedence over the JUCE editor. Linux-only.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (engine.getChannelStrip (trackIndex).isNativeClapLoaded())
    {
        if (! requireForeignDisplay()) return;
        auto& slot = engine.getChannelStrip (trackIndex).getNativeClapSlot();
        auto* inst = slot.getInstance();
        if (inst == nullptr) return;
        if (clapEditor == nullptr)
        {
            clapEditor = std::make_unique<ClapPluginEditorComponent>();
            if (! attachNativePluginEditor (
                    *clapEditor, *inst, *this, hosting::NativeEditorFormat::Clap,
                    hosting::nativePluginName (slot.getPath(), slot.getPluginId())))
            {
                clapEditor.reset();
                return;
            }
            clapEditor->bindOwner (slot);
        }
        pluginEditorModal.showBorrowed (*parent, *clapEditor, onClose, {},
                                        EmbeddedModal::BorrowedPresentation::foreignPlugin);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    if (engine.getChannelStrip (trackIndex).isNativeLv2Loaded())
    {
        if (! requireForeignDisplay()) return;
        auto& slot = engine.getChannelStrip (trackIndex).getNativeLv2Slot();
        auto* inst = slot.getInstance();
        if (inst == nullptr) return;
        if (lv2Editor == nullptr)
        {
            lv2Editor = std::make_unique<Lv2PluginEditorComponent>();
            if (! attachNativePluginEditor (
                    *lv2Editor, *inst, *this, hosting::NativeEditorFormat::Lv2,
                    hosting::nativePluginName (slot.getPath(), slot.getPluginId())))
            {
                lv2Editor.reset();
                return;
            }
            lv2Editor->bindOwner (slot);
        }
        pluginEditorModal.showBorrowed (*parent, *lv2Editor, onClose, {},
                                        EmbeddedModal::BorrowedPresentation::foreignPlugin);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    if (engine.getChannelStrip (trackIndex).isNativeVst3Loaded())
    {
        if (! requireForeignDisplay()) return;
        auto& slot = engine.getChannelStrip (trackIndex).getNativeVst3Slot();
        auto* inst = slot.getInstance();
        if (inst == nullptr) return;
        if (vst3Editor == nullptr)
        {
            vst3Editor = std::make_unique<Vst3PluginEditorComponent>();
            if (! attachNativePluginEditor (
                    *vst3Editor, *inst, *this, hosting::NativeEditorFormat::Vst3,
                    hosting::nativePluginName (slot.getPath(), slot.getPluginId())))
            {
                vst3Editor.reset();
                return;
            }
            vst3Editor->bindOwner (slot);
        }
        pluginEditorModal.showBorrowed (*parent, *vst3Editor, onClose, {},
                                        EmbeddedModal::BorrowedPresentation::foreignPlugin);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    if (engine.getChannelStrip (trackIndex).isNativeAuLoaded())
    {
        auto& slot = engine.getChannelStrip (trackIndex).getNativeAuSlot();
        auto* inst = slot.getInstance();
        if (inst == nullptr) return;
        if (auEditor == nullptr)
        {
            auEditor = std::make_unique<AuPluginEditorComponent>();
            auto pluginName = slot.displayName();
            if (pluginName.empty())
                pluginName = hosting::nativePluginName (slot.getPath(), slot.getPluginId());
            if (! attachNativePluginEditor (
                    *auEditor, *inst, *this, hosting::NativeEditorFormat::AudioUnit,
                    pluginName))
            {
                auEditor.reset();
                return;
            }
            auEditor->bindOwner (slot);
        }
        pluginEditorModal.showBorrowed (*parent, *auEditor, onClose);
        return;
    }
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    if (engine.getChannelStrip (trackIndex).isNativeMultisampleLoaded())
    {
        auto* inst = engine.getChannelStrip (trackIndex).getNativeMultisampleSlot().getInstance();
        if (inst == nullptr) return;
        if (multisampleEditor == nullptr)
        {
            StripSafePointer editorOwner (this);
            multisampleEditor = std::make_unique<DuskMultisampleEditor> (*inst,
                [editorOwner] { if (auto* self = editorOwner.getComponent()) self->openSfzLibrary(); },
                [editorOwner]
                {
                    if (auto* self = editorOwner.getComponent())
                    {
                        self->adoptInstrumentTrackDefaults();
                        self->refreshPluginSlotButton();
                        self->openEditorForPick();
                    }
                },
                [editorOwner]
                {
                    if (auto* self = editorOwner.getComponent())
                    {
                        self->engine.cancelNativeMultisampleLoad (self->trackIndex);
                        self->track.nativeMultisamplePath = {};
                        self->track.nativeMultisampleStateBase64 = {};
                        self->track.nativeMultisampleLocator.reset();
                        self->refreshPluginSlotButton();
                    }
                });
            multisampleEditorOwner = inst;
            multisampleEditorRelease = std::make_shared<std::function<void()>> (
                [editorOwner] { if (auto* self = editorOwner.getComponent()) self->dropMultisampleEditor(); });
            engine.getChannelStrip (trackIndex).getNativeMultisampleSlot()
                .setInstanceReleaseHook (multisampleEditorRelease);
        }
        pluginEditorModal.showBorrowed (*parent, *multisampleEditor, onClose);
        return;
    }
#endif

   #if DUSKSTUDIO_HAS_OOP_PLUGINS
    if (pluginSlot.isRemote())
    {
        if (! requireForeignDisplay()) return;
        // Linux and Windows ask the child to show its editor and then
        // embed the reported native handle. macOS first tries the
        // parent-process shell editor below; only its fallback presents
        // the child's floating window.
        std::uint64_t windowId = 0;
        int w = 0, h = 0;
       #if ! JUCE_MAC
        if (! pluginSlot.showRemoteEditor (windowId, w, h)) return;
        if (windowId == 0) return;
       #endif

       #if JUCE_LINUX
        remoteEditorReportedWindowId = windowId;
        // HideEditor destroys the child's window, so a reopen reports a new
        // one and the kept embed would hold the dead window.
        if (remoteEditorEmbed != nullptr && remoteEditorWindowId != windowId)
            resetRemoteEditorEmbed();
        if (remoteEditorEmbed == nullptr)
        {
            // XEmbedComponent ctor: takes a Window (unsigned long) and
            // adopts it as the foreign client.
            // wantsKeyboardFocus = true so plugin GUIs receive key events.
            platform::withX11PeerCreation ([&]
            {
                remoteEditorEmbed = std::make_unique<juce::XEmbedComponent> (
                    (unsigned long) windowId,
                    /*wantsKeyboardFocus*/ true,
                    /*allowForeignWidgetToResizeComponent*/ false);
            });
            remoteEditorWindowId = windowId;
            remoteEditorEmbed->setSize (std::max (200, w),
                                          std::max (200, h));
            // Tag so EmbeddedModal hides this XEmbed window for the
            // lifetime of any subsequent settings / quit modal - native
            // X11 z-order otherwise paints the plugin window above the
            // JUCE-rendered modal.
            remoteEditorEmbed->getProperties().set (kPluginEditorTag, true);
        }
        pluginEditorModal.showBorrowed (*parent, *remoteEditorEmbed, onClose, {},
                                        EmbeddedModal::BorrowedPresentation::foreignPlugin);
       #elif JUCE_MAC
        // Mac OOP: dual-load shell pattern (3c-2). DSP stays in the
        // child; the editor lives in this process via PluginSlot's
        // shell instance. Do not send ShowEditor before trying the shell:
        // that RPC presents the child-process window, while state sync uses
        // its own GetState RPC and does not require a visible child editor.
        if (remoteForeignEmbed != nullptr)
        {
            // The shell wrapper is cached when its modal closes. Reuse it
            // instead of asking createShellEditor() for a second owner. Hide
            // any child fallback that may still be visible before reopening.
            (void) pluginSlot.hideRemoteEditor();
            pluginEditorModal.showBorrowed (*parent, *remoteForeignEmbed, onClose);
            return;
        }

        std::unique_ptr<juce::Component> embed;
        juce::String shellErr;
        if (pluginSlot.ensureShellInstanceForEditor (shellErr))
        {
            // First-open state sync (3c-3b). Pulls the child's live
            // AudioProcessor state and applies it to the shell BEFORE
            // we hand the editor off to the modal. Without this the
            // shell editor would show its default state, not the
            // running DSP's state - confusing UX after a session
            // reload + immediate editor open. Failure logs + continues;
            // the user can still drive the mirror by moving knobs.
            juce::String syncErr;
            if (! pluginSlot.syncShellStateFromChild (syncErr))
            {
                std::fprintf (stderr,
                              "[Dusk Studio/ChannelStripComponent] shell state-sync "
                              "failed: %s - shell editor opens with defaults.\n",
                              syncErr.toRawUTF8());
            }

            // Take ownership of the raw editor immediately so a factory
            // return-nullptr (bad_alloc on the wrapper, or a future
            // failure branch in createInProcessEditorHost) doesn't leak
            // the editor. JUCE's contract: deleting an AudioProcessor
            // Editor fires AudioProcessor::editorBeingDeleted on the
            // shell instance, which is the correct cleanup path for an
            // editor we never wrapped. On success we .release() the
            // unique_ptr - ownership transfers into the wrapper's own
            // unique_ptr<AudioProcessorEditor> member.
            std::unique_ptr<juce::AudioProcessorEditor> shellEditor (
                pluginSlot.createShellEditor());
            if (shellEditor != nullptr)
            {
                embed = duskstudio::platform::createInProcessEditorHost (shellEditor.get());
                if (embed != nullptr)
                {
                    shellEditor.release();  // ownership now in wrapper
                    // Register the wrapper with PluginSlot so it can
                    // refuse a second concurrent editor + defer shell
                    // release until this wrapper destructs. SafePointer
                    // auto-nulls on wrapper dtor - no explicit "released"
                    // callback needed.
                    pluginSlot.notifyShellEditorWrapper (embed.get());
                }
                // else: shellEditor's unique_ptr dtor runs at scope exit,
                // deleting the JUCE editor and firing editorBeingDeleted.
            }
        }
        else if (shellErr.isNotEmpty())
        {
            std::fprintf (stderr,
                          "[Dusk Studio/ChannelStripComponent] Mac shell-editor "
                          "load failed: %s - falling back to floating child window.\n",
                          shellErr.toRawUTF8());
        }

        // A prior shell attempt may have fallen back to the child window. The
        // shell remains usable even when that child no longer answers HideEditor.
        if (embed != nullptr)
            (void) pluginSlot.hideRemoteEditor();

        if (embed != nullptr)
        {
            embed->setSize (std::max (200, embed->getWidth()),
                            std::max (200, embed->getHeight()));
            // Tag so a later settings / quit modal hides the shell-editor
            // wrapper too (same reason as the Linux XEmbed + in-process
            // paths): its native peer can otherwise cover a JUCE modal.
            embed->getProperties().set (kPluginEditorTag, true);
            pluginEditorModal.showBorrowed (*parent, *embed, onClose);
            remoteForeignEmbed = std::move (embed);
        }
        else
        {
            // Fallback: only now ask the child to create and present its
            // native-titlebar top-level. A successful shell path never sends
            // ShowEditor, so it cannot leave a second visible editor behind.
            if (! pluginSlot.showRemoteEditor (windowId, w, h)) return;
            if (windowId == 0) return;

            // Subsequent clicks re-fire ShowEditor and the child raises
            // the existing window. NOTE: this floating window lives in the
            // child process and is NOT a child of our parent, so EmbeddedModal
            // cannot hide it under a settings/quit modal - that needs an
            // explicit IPC HideEditor/ShowEditor round-trip driven by modal
            // open/close, deferred to the tracked NSView-embed work.
        }
       #else
        // Windows: cross-process HWND reparenting via SetParent
        // (ForeignHwndEmbed). The child created its window with
        // WS_OVERLAPPEDWINDOW; the wrapper strips chrome bits on attach
        // and SetParent's the HWND back to desktop on destruct.
        auto embed = duskstudio::platform::createForeignNativeWindowEmbed (windowId);
        if (embed != nullptr)
        {
            embed->setSize (std::max (200, w), std::max (200, h));
            // Tag so a later settings / quit modal hides the reparented HWND
            // wrapper too - native window z-order otherwise paints the plugin
            // above the JUCE-rendered modal.
            embed->getProperties().set (kPluginEditorTag, true);
            pluginEditorModal.showBorrowed (*parent, *embed, onClose);
            remoteForeignEmbed = std::move (embed);
        }
       #endif
        return;
    }
   #endif

    auto* instance = pluginSlot.getInstance();
    if (instance == nullptr) return;

    if (pluginEditor != nullptr && pluginEditorOwner != instance)
        dropPluginEditor (NativeEditorTeardown::Destroy);

    if (pluginEditor != nullptr && pluginEditorIsCustom && ! requireForeignDisplay()) return;

    if (pluginEditor == nullptr)
    {
        std::unique_ptr<juce::AudioProcessorEditor> fresh;
        if (instance->hasEditor())
        {
            if (! requireForeignDisplay()) return;
            // Dry-pass this strip while the editor constructs - sampler
            // editors can block processBlock on their internal loader lock
            // for seconds, which would stall the whole audio callback.
            const juce::SpinLock::ScopedLockType processExclusion (
                pluginSlot.getProcessLock());
            duskstudio::platform::withX11PeerCreation ([&]
            {
                fresh.reset (instance->createEditorIfNeeded());
            });
        }
        const bool isCustomEditor = fresh != nullptr;
        pluginEditorIsCustom = isCustomEditor;
        if (fresh == nullptr)
            fresh = std::make_unique<juce::GenericAudioProcessorEditor> (*instance);
        pluginEditor      = std::move (fresh);
        pluginEditorOwner = instance;
#if JUCE_LINUX
        constexpr bool isLinux = true;
#else
        constexpr bool isLinux = false;
#endif
        pluginEditor->getProperties().set (
            kPeerBoundStandardVst3EditorTag,
            isPeerBoundStandardVst3Editor (
                isLinux, pluginSlot.isLoadedStandardVst3(), isCustomEditor));
    }

    // Tag so EmbeddedModal hides the editor when a settings / quit /
    // alert modal opens. In-process plugin editors with GL contexts or
    // foreign-window embeds can paint above the modal otherwise.
    pluginEditor->getProperties().set (kPluginEditorTag, true);

    auto* expectedEditor = pluginEditor.get();
    auto onEditorHostResized = [safe, expectedEditor] (
        unsigned long long borrowGeneration, bool editorWasTopmost)
    {
        dusk::callAsync ([safe, expectedEditor, borrowGeneration, editorWasTopmost]
        {
            auto* self = safe.getComponent();
            if (self == nullptr || self->pluginEditor.get() != expectedEditor)
                return;

            const bool isPeerBoundStandardVst3 = (bool) expectedEditor
                ->getProperties().getWithDefault (
                    kPeerBoundStandardVst3EditorTag, false);
            const auto& modalStack = EmbeddedModal::activeModalStack();
            const bool editorIsCurrentlyTopmost = ! modalStack.empty()
                && modalStack.back() == &self->pluginEditorModal;
            const auto disposition = decidePeerBoundEditorReborrow (
                    isPeerBoundStandardVst3,
                    self->pluginEditorModal.getBody() == expectedEditor,
                    true,
                    editorWasTopmost,
                    editorIsCurrentlyTopmost,
                    borrowGeneration,
                    self->pluginEditorModal.showGeneration());
            if (! disposition.reopenNow && ! disposition.deferReopen)
                return;

            self->pluginEditorModal.close();
            self->nativeEditorReopenPending = disposition.deferReopen;
            if (disposition.reopenNow)
                self->openPluginEditor();
        });
    };
    pluginEditorModal.showBorrowed (*parent, *pluginEditor, onClose,
                                    std::move (onEditorHostResized),
                                    pluginEditorIsCustom ? EmbeddedModal::BorrowedPresentation::foreignPlugin
                                                         : EmbeddedModal::BorrowedPresentation::embedded);
}

void ChannelStripComponent::closePluginEditor()
{
    // Cancels a peer-recreation reopen deferred behind another modal. The peer
    // callback closes EmbeddedModal directly so its internal repair survives.
    nativeEditorReopenPending = false;

   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    // Mac OOP floating-window path (no embed available): the editor
    // window lives in the child process; the parent has no modal body
    // to tear down - just send HideEditor.
    if (pluginSlot.isRemote() && remoteForeignEmbed == nullptr)
    {
        pluginSlot.hideRemoteEditor();
        return;
    }
   #endif

    pluginEditorModal.close();

   #if DUSKSTUDIO_HAS_OOP_PLUGINS
   #if JUCE_LINUX
    const bool hasRemoteEditorEmbed = remoteEditorEmbed != nullptr;
   #elif JUCE_WINDOWS
    const bool hasRemoteEditorEmbed = remoteForeignEmbed != nullptr;
   #else
    constexpr bool hasRemoteEditorEmbed = false;
   #endif
    if (pluginSlot.isRemote() || hasRemoteEditorEmbed)
    {
        // Tell the child to dismiss the editor before our embed
        // (XEmbedComponent on Linux / ForeignHwndEmbed on Windows)
        // destructs. On Linux this lets the XEmbed reparent dance
        // wind down cleanly; on Windows the ~ForeignHwndEmbed call
        // SetParent's the HWND back to desktop, then hideRemoteEditor
        // tells the OOP host to hide the window.
        pluginSlot.hideRemoteEditor();
    }

   #if JUCE_LINUX
    if (pluginSlot.wasCrashed() && hasRemoteEditorEmbed)
        resetRemoteEditorEmbed();
   #elif JUCE_WINDOWS
    if (pluginSlot.wasCrashed() && hasRemoteEditorEmbed)
        remoteForeignEmbed.reset();
   #endif
   #endif
}

#if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
void ChannelStripComponent::resetRemoteEditorEmbed()
{
    duskstudio::platform::runX11EditorTeardown (
        remoteEditorWindowId, [this] { remoteEditorEmbed.reset(); });
    remoteEditorWindowId = 0;
}
#endif

void ChannelStripComponent::closeEditorsForTrackMove()
{
    shutDownEqEditor();
    auxEditorModal.closeAndDeleteBodyNow();
    ioConfigModal.closeAndDeleteBodyNow();
    hardwareInsertModal.closeAndDeleteBodyNow();
    closeCompEditorPopup();
    closeBuiltinEditorPopup();
    closeSfzLibrary();
    dropPluginEditor (NativeEditorTeardown::Destroy);
}

void ChannelStripComponent::dropPluginEditor (NativeEditorTeardown teardown)
{
    closePluginEditor();

    // Only an exiting process leaks the plugin GUI (u-he hangs in gui->destroy);
    // the instance is leaked to match by the engine's shutdown loop. Linux-only.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (clapEditor != nullptr)
    {
        if (teardown == NativeEditorTeardown::LeakForExit)          clapEditor->leakForShutdown();
        else if (teardown == NativeEditorTeardown::AbandonInstance) clapEditor->abandonInstance();
        clapEditor.reset();
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    if (lv2Editor != nullptr)
    {
        if (teardown == NativeEditorTeardown::LeakForExit)          lv2Editor->leakForShutdown();
        else if (teardown == NativeEditorTeardown::AbandonInstance) lv2Editor->abandonInstance();
        lv2Editor.reset();
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    if (vst3Editor != nullptr)
    {
        // In-process C++ teardown - no leak path needed.
        if (teardown == NativeEditorTeardown::AbandonInstance) vst3Editor->abandonInstance();
        vst3Editor.reset();
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    if (auEditor != nullptr)
    {
        if (teardown == NativeEditorTeardown::AbandonInstance) auEditor->abandonInstance();
        auEditor.reset();
    }
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    dropMultisampleEditor();
#endif
    // ~AudioProcessorEditor tears down the plugin's internal X11
    // children synchronously (colour pickers, preset browsers,
    // transient popups). On a Wayland session, any of those could
    // theoretically be mutter's focus_window. A yield via
    // requestFocusOnMainWaylandSurface lets the compositor process
    // any pending unmaps before the synchronous destruction lands.
    //
    // Why not defer pluginEditor.reset() into a callAsync the same way
    // closePluginEditor defers the wrapper window: the pluginEditor
    // destructor calls editorBeingDeleted on its AudioProcessor. The
    // AudioProcessor is only kept alive across ONE swap by PluginSlot's
    // previousInstance keep-alive; two quick "Replace plugin" actions
    // within the deferred-reset window would destroy the processor
    // before the deferred reset, turning a rare focus race into a
    // certain use-after-free.
    duskstudio::platform::requestFocusOnMainWaylandSurface();
    pluginEditor.reset();
    pluginEditorOwner = nullptr;

   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    // Drop the OOP-side embed too. The XEmbedComponent's destructor
    // tells the foreign X11 client to detach; the child has already
    // been told to hide the editor by closePluginEditor above (or by
    // unloadPluginSlot which calls dropPluginEditor before
    // pluginSlot.unload). Either way the X client is safe to release.
    resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    // Windows: ~ForeignHwndEmbed (in PlatformWindowing_Windows.cpp)
    // SetParent's the child HWND back to desktop so the OOP host can
    // hide/destroy it cleanly. Mac: nullptr - no-op.
    remoteForeignEmbed.reset();
   #endif
}

void ChannelStripComponent::adoptInstrumentTrackDefaults()
{
    if (track.mode.load (std::memory_order_relaxed) != (int) Track::Mode::Midi)
        modeSelector.setSelectedId ((int) Track::Mode::Midi + 1,
                                    juce::sendNotificationSync);

    // No MIDI input bound yet? Route the Virtual Keyboard so the user can
    // immediately audition the freshly loaded instrument without hunting
    // through the input dropdown. ID convention (see rebuildMidiInputDropdown):
    // 1 = (none), 2 + deviceIndex = real input N.
    if (track.midiInputIndex.load (std::memory_order_relaxed) < 0)
    {
        const int vkbIdx = engine.getVirtualKeyboardInputIndex();
        if (vkbIdx >= 0)
        {
            midiInputSelector.setSelectedId (2 + vkbIdx, juce::sendNotificationSync);
            // IN defaults off so a live audio input cannot feed back through the
            // master. A MIDI track's live input cannot, and without IN the
            // keyboard just bound here plays nothing.
            track.inputMonitor.store (true, std::memory_order_relaxed);
            monitorButton.setToggleState (true, juce::dontSendNotification);
        }
    }
}

#if DUSKSTUDIO_HAS_NATIVE_CLAP
bool ChannelStripComponent::loadNativeClapForChannel (const juce::File& clapFile,
                                                       const juce::String& pluginId)
{
    auto& strip = engine.getChannelStrip (trackIndex);

    // One insert per strip - tear down whatever editor is open first. The app is
    // alive here (not shutdown), so a plain reset destroys the old clap editor
    // cleanly; only shutdown needs the leak path.
    closePluginEditor();
    clapEditor.reset();
#if DUSKSTUDIO_HAS_NATIVE_LV2
    lv2Editor.reset();   // an evicted LV2's UI must not outlive its instance
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    vst3Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    auEditor.reset();
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    multisampleEditor.reset();
    multisampleEditorOwner = nullptr;
#endif
    pluginEditor.reset();
    pluginEditorOwner = nullptr;
    // Release any OOP-side embed too - replacing a remote (OOP) plugin with a native
    // CLAP would otherwise leave the foreign X11 / HWND wrapper behind (mirrors
    // dropPluginEditor's teardown).
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    remoteForeignEmbed.reset();
   #endif

    // NativeClapSlot::load is NOT RT-safe (tears down + rebuilds the instance), so
    // fence the audio thread with the engine process gate around the swap.
    std::string err;
#if DUSKSTUDIO_HAS_MULTISAMPLE
    drainMultisampleLoads();   // the load below evicts it; join outside the gate
#endif
    engine.suspendProcessing();
    pluginSlot.unload();                       // ensure no JUCE plugin lingers
    const bool ok = strip.loadNativeClap (clapFile, err, pluginId);
    if (ok)
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
    engine.resumeProcessing();

    if (! ok)
    {
        std::fprintf (stderr, "[chan clap] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load CLAP plugin",
                       clapFile.getFileNameWithoutExtension() + ":\n" + juce::String (err));
        // The runtime slot is now empty - clear the persisted native-CLAP refs so a
        // save doesn't carry a stale path/state for a slot the user sees as empty.
        track.nativeClapPath = {};
        track.nativeClapPluginId = {};
        track.nativeClapStateBase64 = {};
        return false;
    }

    if (strip.getNativeClapSlot().isLoadedInstrument())
        adoptInstrumentTrackDefaults();
    track.nativeClapPath     = clapFile.getFullPathName();
    track.nativeClapPluginId = strip.getNativeClapSlot().getPluginId();
    // Fresh bundle: don't reuse the previous plugin's state blob. The next save
    // re-captures this plugin's real state.
    track.nativeClapStateBase64 = {};
    // The load evicted the other native hosts in this insert - drop their refs too.
    track.nativeLv2Path = {};
    track.nativeLv2PluginId = {};
    track.nativeLv2StateBase64 = {};
    track.nativeVst3Path = {};
    track.nativeVst3PluginId = {};
    track.nativeVst3StateBase64 = {};
    track.nativeAuIdentifier = {};
    track.nativeAuStateBase64 = {};
    track.nativeMultisamplePath = {};
    track.nativeMultisampleStateBase64 = {};
    track.nativeMultisampleLocator.reset();
    refreshPluginSlotButton();
    return true;
}
#endif // DUSKSTUDIO_HAS_NATIVE_CLAP

#if DUSKSTUDIO_HAS_NATIVE_LV2
bool ChannelStripComponent::loadNativeLv2ForChannel (const juce::File& bundleDir,
                                                      const juce::String& pluginId)
{
    auto& strip = engine.getChannelStrip (trackIndex);

    // One insert per strip - tear down whatever editor is open first (the CLAP
    // editor references an instance the load below evicts). Mirrors
    // loadNativeClapForChannel.
    closePluginEditor();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    clapEditor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    vst3Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    auEditor.reset();
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    multisampleEditor.reset();
    multisampleEditorOwner = nullptr;
#endif
    lv2Editor.reset();
    pluginEditor.reset();
    pluginEditorOwner = nullptr;
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    remoteForeignEmbed.reset();
   #endif

#if DUSKSTUDIO_HAS_MULTISAMPLE
    drainMultisampleLoads();   // the load below evicts it; join outside the gate
#endif
    // NativeLv2Slot::load is NOT RT-safe; fence the audio thread around the swap.
    // loadNativeLv2 itself evicts the CLAP + JUCE occupants.
    std::string err;
    engine.suspendProcessing();
    const bool ok = strip.loadNativeLv2 (bundleDir, err, pluginId);
    if (ok)
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
    engine.resumeProcessing();

    if (! ok)
    {
        std::fprintf (stderr, "[chan lv2] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load LV2 plugin",
                       bundleDir.getFileNameWithoutExtension() + ":\n" + juce::String (err));
        track.nativeLv2Path = {};
        track.nativeLv2PluginId = {};
        track.nativeLv2StateBase64 = {};
        return false;
    }

    if (strip.getNativeLv2Slot().isLoadedInstrument())
        adoptInstrumentTrackDefaults();
    track.nativeLv2Path     = bundleDir.getFullPathName();
    track.nativeLv2PluginId = strip.getNativeLv2Slot().getPluginId();
    track.nativeLv2StateBase64 = {};
    track.nativeClapPath = {};
    track.nativeClapPluginId = {};
    track.nativeClapStateBase64 = {};
    track.nativeVst3Path = {};
    track.nativeVst3PluginId = {};
    track.nativeVst3StateBase64 = {};
    track.nativeAuIdentifier = {};
    track.nativeAuStateBase64 = {};
    track.nativeMultisamplePath = {};
    track.nativeMultisampleStateBase64 = {};
    track.nativeMultisampleLocator.reset();
    refreshPluginSlotButton();
    return true;
}
#endif // DUSKSTUDIO_HAS_NATIVE_LV2

#if DUSKSTUDIO_HAS_NATIVE_VST3
bool ChannelStripComponent::loadNativeVst3ForChannel (const juce::File& vst3File,
                                                       const juce::String& pluginId)
{
    auto& strip = engine.getChannelStrip (trackIndex);

    // One insert per strip - tear down whatever editor is open first (any open
    // editor references an instance the load below evicts). Mirrors
    // loadNativeClapForChannel.
    closePluginEditor();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    clapEditor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    lv2Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    auEditor.reset();
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    multisampleEditor.reset();
    multisampleEditorOwner = nullptr;
#endif
    vst3Editor.reset();
    pluginEditor.reset();
    pluginEditorOwner = nullptr;
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    remoteForeignEmbed.reset();
   #endif

#if DUSKSTUDIO_HAS_MULTISAMPLE
    drainMultisampleLoads();   // the load below evicts it; join outside the gate
#endif
    // NativeVst3Slot::load is NOT RT-safe; fence the audio thread around the swap.
    // loadNativeVst3 itself evicts the CLAP + LV2 + JUCE occupants.
    std::string err;
    engine.suspendProcessing();
    const bool ok = strip.loadNativeVst3 (vst3File, err, pluginId);
    if (ok)
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
    engine.resumeProcessing();

    if (! ok)
    {
        std::fprintf (stderr, "[chan vst3] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load VST3 plugin",
                       vst3File.getFileNameWithoutExtension() + ":\n" + juce::String (err));
        track.nativeVst3Path = {};
        track.nativeVst3PluginId = {};
        track.nativeVst3StateBase64 = {};
        return false;
    }

    if (strip.getNativeVst3Slot().isLoadedInstrument())
        adoptInstrumentTrackDefaults();
    track.nativeVst3Path     = vst3File.getFullPathName();
    track.nativeVst3PluginId = strip.getNativeVst3Slot().getPluginId();
    track.nativeVst3StateBase64 = {};
    track.nativeClapPath = {};
    track.nativeClapPluginId = {};
    track.nativeClapStateBase64 = {};
    track.nativeLv2Path = {};
    track.nativeLv2PluginId = {};
    track.nativeLv2StateBase64 = {};
    track.nativeAuIdentifier = {};
    track.nativeAuStateBase64 = {};
    track.nativeMultisamplePath = {};
    track.nativeMultisampleStateBase64 = {};
    track.nativeMultisampleLocator.reset();
    refreshPluginSlotButton();
    return true;
}
#endif // DUSKSTUDIO_HAS_NATIVE_VST3

#if DUSKSTUDIO_HAS_NATIVE_AU
bool ChannelStripComponent::loadNativeAuForChannel (const juce::String& componentId)
{
    auto& strip = engine.getChannelStrip (trackIndex);

    closePluginEditor();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    clapEditor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    lv2Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    vst3Editor.reset();
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    multisampleEditor.reset();
    multisampleEditorOwner = nullptr;
    drainMultisampleLoads();
#endif
    auEditor.reset();
    pluginEditor.reset();
    pluginEditorOwner = nullptr;
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    remoteForeignEmbed.reset();
   #endif

    std::string err;
    engine.suspendProcessing();
    const bool ok = strip.loadNativeAu (componentId, err);
    if (ok)
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
    engine.resumeProcessing();

    if (! ok)
    {
        std::fprintf (stderr, "[chan au] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load Audio Unit", componentId + ":\n" + juce::String (err));
        // loadNativeAu evicts every other host before it can fail, so the whole
        // insert is empty now - drop all of the slot's persisted references, not
        // just the AU pair (matches AuxLaneComponent::loadNativeAuForSlot).
        track.pluginDescriptor.reset();
        track.pluginLegacyDescriptionXml.clear();
        track.pluginStateBase64.clear();
        track.nativeAuIdentifier = {};
        track.nativeAuStateBase64 = {};
        track.nativeClapPath = {};
        track.nativeClapPluginId = {};
        track.nativeClapStateBase64 = {};
        track.nativeLv2Path = {};
        track.nativeLv2PluginId = {};
        track.nativeLv2StateBase64 = {};
        track.nativeVst3Path = {};
        track.nativeVst3PluginId = {};
        track.nativeVst3StateBase64 = {};
        track.nativeMultisamplePath = {};
        track.nativeMultisampleStateBase64 = {};
        track.nativeMultisampleLocator.reset();
        refreshPluginSlotButton();
        return false;
    }

    if (strip.getNativeAuSlot().isLoadedInstrument())
        adoptInstrumentTrackDefaults();
    track.nativeAuIdentifier = juce::String::fromUTF8 (
        strip.getNativeAuSlot().getPluginId().c_str());
    track.nativeAuStateBase64 = {};
    track.nativeClapPath = {};
    track.nativeClapPluginId = {};
    track.nativeClapStateBase64 = {};
    track.nativeLv2Path = {};
    track.nativeLv2PluginId = {};
    track.nativeLv2StateBase64 = {};
    track.nativeVst3Path = {};
    track.nativeVst3PluginId = {};
    track.nativeVst3StateBase64 = {};
    track.nativeMultisamplePath = {};
    track.nativeMultisampleStateBase64 = {};
    track.nativeMultisampleLocator.reset();
    track.pluginDescriptor.reset();
    track.pluginLegacyDescriptionXml.clear();
    track.pluginStateBase64.clear();
    refreshPluginSlotButton();
    return true;
}
#endif // DUSKSTUDIO_HAS_NATIVE_AU

bool ChannelStripComponent::loadBuiltinForChannel (const std::string& unitId)
{
    auto& strip = engine.getChannelStrip (trackIndex);

    closePluginEditor();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    clapEditor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    lv2Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    vst3Editor.reset();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    auEditor.reset();
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    multisampleEditor.reset();
    multisampleEditorOwner = nullptr;
    drainMultisampleLoads();
#endif
    pluginEditor.reset();
    pluginEditorOwner = nullptr;
   #if JUCE_LINUX && DUSKSTUDIO_HAS_OOP_PLUGINS
    resetRemoteEditorEmbed();
   #endif
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_LINUX
    remoteForeignEmbed.reset();
   #endif

    closeBuiltinEditorPopup();

    std::string err;
    engine.suspendProcessing();
    const bool ok = strip.loadBuiltin (unitId, err);
    if (ok)
        strip.insertMode.store (ChannelStrip::kInsertPlugin, std::memory_order_release);
    engine.resumeProcessing();

    // loadBuiltin evicts every other host before it can fail, so a failure
    // leaves the whole insert empty - drop every persisted reference, not just
    // the built-in pair (matches loadNativeAuForChannel).
    track.pluginDescriptor.reset();
    track.pluginLegacyDescriptionXml.clear();
    track.pluginStateBase64.clear();
    track.nativeClapPath = {};
    track.nativeClapPluginId = {};
    track.nativeClapStateBase64 = {};
    track.nativeLv2Path = {};
    track.nativeLv2PluginId = {};
    track.nativeLv2StateBase64 = {};
    track.nativeVst3Path = {};
    track.nativeVst3PluginId = {};
    track.nativeVst3StateBase64 = {};
    track.nativeAuIdentifier = {};
    track.nativeAuStateBase64 = {};
    track.nativeMultisamplePath = {};
    track.nativeMultisampleStateBase64 = {};
    track.nativeMultisampleLocator.reset();
    track.builtinUnitId.clear();
    track.builtinStateBase64.clear();

    if (! ok)
    {
        std::fprintf (stderr, "[chan builtin] load failed: %s\n", err.c_str());
        showDuskAlert (*this, "Couldn't load built-in unit", unitId + ":\n" + err);
        refreshPluginSlotButton();
        return false;
    }

    if (strip.getBuiltinSlot().isLoadedInstrument())
        adoptInstrumentTrackDefaults();
    track.builtinUnitId = strip.getBuiltinSlot().getPluginId();
    refreshPluginSlotButton();
    return true;
}

void ChannelStripComponent::openEditorForPick()
{
    if (engine.getChannelStrip (trackIndex).isBuiltinLoaded())
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        // The popup toggles, so one already up must not be asked again.
        if (! isBuiltinEditorOpen())
            openBuiltinEditorPopup();
       #endif
        return;
    }
    openPluginEditor();
}

void ChannelStripComponent::syncNativeEditorOwners()
{
    // Dismiss the modal FIRST - it borrows the body by raw pointer, so leaving it
    // showing (or re-showable) past the reset is a second use-after-free.
    [[maybe_unused]] auto dismiss = [this] (auto& body)
    {
        if (pluginEditorModal.getBody() == &body)
            pluginEditorModal.close();
    };
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    syncNativeEditorOwner (clapEditor, dismiss);
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    syncNativeEditorOwner (lv2Editor, dismiss);
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    syncNativeEditorOwner (vst3Editor, dismiss);
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    syncNativeEditorOwner (auEditor, dismiss);
#endif
}

#if DUSKSTUDIO_HAS_MULTISAMPLE
void ChannelStripComponent::dropMultisampleEditor()
{
    multisampleEditorRelease.reset();
    if (multisampleEditor != nullptr && pluginEditorModal.getBody() == multisampleEditor.get())
        pluginEditorModal.closeAndDeleteBodyNow();
    multisampleEditor.reset();
    multisampleEditorOwner = nullptr;
}

void ChannelStripComponent::syncMultisampleEditorOwner()
{
    if (multisampleEditor == nullptr) { multisampleEditorOwner = nullptr; return; }

    auto* live = engine.getChannelStrip (trackIndex).getNativeMultisampleSlot().getInstance();
    if (live != nullptr && live == multisampleEditorOwner) return;

    // The instance the editor references is gone or was swapped. Dismiss the
    // modal FIRST - it borrows the body by raw pointer, so leaving it showing
    // (or re-showable) past the reset is a second use-after-free.
    dropMultisampleEditor();
}

void ChannelStripComponent::drainMultisampleLoads()
{
    engine.cancelNativeMultisampleLoad (trackIndex);
    engine.getChannelStrip (trackIndex).getNativeMultisampleSlot().drainPendingLoads();
}

bool ChannelStripComponent::loadNativeMultisampleForChannel (const std::filesystem::path& soundfont,
    std::optional<sfz::ManagedSfzLocator> locator, bool openEditor)
{
    StripSafePointer safe (this);
    const bool started = engine.requestNativeMultisampleLoad (trackIndex, soundfont, std::move (locator),
        [safe, openEditor] (bool success, const std::string& error)
        {
            auto* self = safe.getComponent();
            if (self == nullptr) return;
            if (! success)
            {
                showDuskAlert (*self, "Couldn't load soundfont", error.c_str());
                return;
            }
            self->dropPluginEditor (NativeEditorTeardown::Destroy);
            self->adoptInstrumentTrackDefaults();
            self->refreshPluginSlotButton();
            if (openEditor)
            {
                self->closeSfzLibrary();
                self->openEditorForPick();
            }
        }, -1, false, {},
        [safe]
        {
            if (auto* self = safe.getComponent()) self->dropPluginEditor (NativeEditorTeardown::Destroy);
        });
    if (! started)
    {
        showDuskAlert (*this, "Couldn't load soundfont", "The soundfont load could not be queued. Try again after other library work finishes.");
    }
    return started;
}
#endif // DUSKSTUDIO_HAS_MULTISAMPLE

namespace
{
constexpr int kIoPopupW    = 290;
constexpr int kIoInset     = 8;
constexpr int kIoRowH      = 24;
constexpr int kIoRowGap    = 6;
constexpr int kIoTitleH    = 20;
constexpr int kIoTitleGap  = 8;
constexpr int kIoGutterW   = 90;   // right-justified caption column
constexpr int kIoGutterGap = 6;

int ioConfigRows (int mode) { return mode == 2 ? 4 : mode == 1 ? 3 : 2; }

int ioConfigBodyHeight (int mode)
{
    const int rows = ioConfigRows (mode);
    return kIoInset + kIoTitleH + kIoTitleGap
         + rows * kIoRowH + (rows - 1) * kIoRowGap + kIoInset;
}

// Popup body for the I/O config button. Re-parents the 6 inline ComboBoxes
// (+ MIDI activity LED) into a labelled column. When the popup closes the
// widgets become orphans; ChannelStripComponent retains ownership and
// state lives on Track atoms, so reopening the popup just re-parents. The
// title + caption labels are owned by the popup and die with it.
class IoConfigPopup : public juce::Component
{
public:
    IoConfigPopup (const juce::String& trackName, int trackIndex,
                    juce::ComboBox& mode, juce::ComboBox& in, juce::ComboBox& inR,
                    juce::ComboBox& mIn, juce::ComboBox& mCh, juce::ComboBox& mOut,
                    juce::Component& led)
        : modeSelector (mode), inputSelector (in), inputSelectorR (inR),
          midiInputSelector (mIn), midiChannelSelector (mCh),
          midiOutputSelector (mOut), activityLed (led)
    {
        addAndMakeVisible (modeSelector);
        addAndMakeVisible (inputSelector);
        addAndMakeVisible (inputSelectorR);
        addAndMakeVisible (midiInputSelector);
        addAndMakeVisible (midiChannelSelector);
        addAndMakeVisible (midiOutputSelector);
        addAndMakeVisible (activityLed);

        const auto title = trackName.isNotEmpty() ? trackName
                                                   : "Track " + juce::String (trackIndex + 1);
        titleLabel.setText (title + " \xe2\x80\x94 Input", juce::dontSendNotification);
        titleLabel.setJustificationType (juce::Justification::centredLeft);
        titleLabel.setColour (juce::Label::textColourId, juce::Colour (0xffe0e0e6));
        titleLabel.setFont (juce::Font (juce::FontOptions (14.0f, juce::Font::bold)));
        addAndMakeVisible (titleLabel);

        auto styleCaption = [this] (juce::Label& l, const juce::String& text, float pt)
        {
            l.setText (text, juce::dontSendNotification);
            l.setJustificationType (juce::Justification::centredRight);
            l.setColour (juce::Label::textColourId, juce::Colour (0xff909094));
            l.setFont (juce::Font (juce::FontOptions (pt)));
            addAndMakeVisible (l);
        };
        styleCaption (modeCaption,     "Mode",      11.0f);
        styleCaption (inputCaption,    "Input",     11.0f);
        styleCaption (inputRCaption,   "Input R",   11.0f);
        styleCaption (midiPortCaption, "MIDI port", 11.0f);
        styleCaption (channelCaption,  "Channel",   11.0f);
        styleCaption (midiOutCaption,  "MIDI out",  11.0f);
        styleCaption (activityCaption, "activity",  10.0f);

        setSize (kIoPopupW, ioConfigBodyHeight (jlimit (0, 2, modeSelector.getSelectedId() - 1)));
    }

    void resized() override
    {
        const int mode = jlimit (0, 2, modeSelector.getSelectedId() - 1);

        inputSelector      .setVisible (mode == 0 || mode == 1);
        inputSelectorR     .setVisible (mode == 1);
        midiInputSelector  .setVisible (mode == 2);
        midiChannelSelector.setVisible (mode == 2);
        midiOutputSelector .setVisible (mode == 2);
        activityLed        .setVisible (mode == 2);

        inputCaption   .setVisible (mode == 0 || mode == 1);
        inputRCaption  .setVisible (mode == 1);
        midiPortCaption.setVisible (mode == 2);
        channelCaption .setVisible (mode == 2);
        midiOutCaption .setVisible (mode == 2);
        activityCaption.setVisible (mode == 2);
        inputCaption.setText (mode == 1 ? "Input L" : "Input", juce::dontSendNotification);

        auto area = getLocalBounds().reduced (kIoInset);

        // Title row. In MIDI mode the activity LED + its caption ride the row's
        // right edge so every combo below stays equal width.
        auto titleRow = area.removeFromTop (kIoTitleH);
        if (mode == 2)
        {
            activityLed.setBounds (titleRow.removeFromRight (kIoTitleH).withSizeKeepingCentre (12, 12));
            titleRow.removeFromRight (4);
            activityCaption.setBounds (titleRow.removeFromRight (50));
        }
        titleLabel.setBounds (titleRow);
        area.removeFromTop (kIoTitleGap);

        auto layoutRow = [&] (juce::Label& cap, juce::Component& combo)
        {
            auto row = area.removeFromTop (kIoRowH);
            cap.setBounds (row.removeFromLeft (kIoGutterW));
            row.removeFromLeft (kIoGutterGap);
            combo.setBounds (row);
            area.removeFromTop (kIoRowGap);
        };

        layoutRow (modeCaption, modeSelector);

        if (mode == 0)
        {
            layoutRow (inputCaption, inputSelector);
        }
        else if (mode == 1)
        {
            layoutRow (inputCaption,  inputSelector);
            layoutRow (inputRCaption, inputSelectorR);
        }
        else
        {
            layoutRow (midiPortCaption, midiInputSelector);
            layoutRow (channelCaption,  midiChannelSelector);
            layoutRow (midiOutCaption,  midiOutputSelector);
        }
    }

private:
    juce::Label titleLabel;
    juce::Label modeCaption, inputCaption, inputRCaption;
    juce::Label midiPortCaption, channelCaption, midiOutCaption, activityCaption;

    juce::ComboBox& modeSelector;
    juce::ComboBox& inputSelector;
    juce::ComboBox& inputSelectorR;
    juce::ComboBox& midiInputSelector;
    juce::ComboBox& midiChannelSelector;
    juce::ComboBox& midiOutputSelector;
    juce::Component& activityLed;
};
} // namespace

// Inputs the open device does not offer stay listed, greyed, so a session made
// on a bigger interface still shows what it was set to. R's follow item pairs
// with wherever L resolves, as Session::resolveInputRForTrack does.
void ChannelStripComponent::refreshInputAvailability()
{
    const int width = session.deviceCaptureChannels.load (std::memory_order_relaxed);
    const auto offered = [width] (int channel)
        { return width == Session::kCaptureWidthUnknown || (channel >= 0 && channel < width); };
    const int leftSource = track.inputSource.load (std::memory_order_relaxed);
    const int resolvedLeft = leftSource == -2 ? trackIndex : leftSource;
    inputSelector.setItemEnabled (1, offered (trackIndex));
    inputSelectorR.setItemEnabled (1, resolvedLeft >= 0 && offered (resolvedLeft + 1));
    // The item was named at construction, from the track's own index; the input
    // it stands for moves with L, and the strip header reads this text back.
    const std::string followR = resolvedLeft >= 0
        ? "In " + std::to_string (resolvedLeft + 2) + " (follow)"
        : std::string ("(follow)");
    // Read before the rename: getSelectedId() reports nothing once the item's
    // text and the box's own text differ, and the reselect is what repaints it.
    const bool followShown = inputSelectorR.getSelectedId() == 1;
    inputSelectorR.changeItemText (1, followR);
    if (followShown)
        inputSelectorR.setSelectedId (1, juce::dontSendNotification);
    for (int i = 0; i < Session::kNumTracks; ++i)
    {
        inputSelector.setItemEnabled (100 + i, offered (i));
        inputSelectorR.setItemEnabled (100 + i, offered (i));
    }
}

void ChannelStripComponent::openIoConfigPopup()
{
    if (ioConfigModal.isOpen()) { ioConfigModal.close(); return; }

    refreshInputAvailability();

    auto panel = std::make_unique<IoConfigPopup> (track.name, trackIndex,
                                                   modeSelector, inputSelector, inputSelectorR,
                                                   midiInputSelector, midiChannelSelector,
                                                   midiOutputSelector, midiActivityLed);
    const int mode = jlimit (0, 2, modeSelector.getSelectedId() - 1);
    panel->setSize (kIoPopupW, ioConfigBodyHeight (mode));

    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr) topLevel = this;

    // The panel borrows this strip's live combo children; owning show() re-parents
    // them into the panel. On close the panel is destroyed and the combos are left
    // parentless (still owned as strip members, so they survive) - invisible until
    // the next open re-parents them, which is what we want: compact mode shows the
    // ioConfigButton, never the bare combos. The DuskComboBox dropdowns render as
    // nested in-window modals, so no CallOutBox-style "sticky while a native popup
    // is up" guard is needed.
    ioConfigModal.show (*topLevel, std::move (panel),
                        /*onDismiss*/ {}, /*dismissOnClickOutside*/ true,
                        /*dismissOnEscape*/ true, kEditorDimAlpha);
    // show() parks focus on the body; move it to the mode combo so keyboard
    // users land on the first control.
    modeSelector.grabKeyboardFocus();
}

juce::Component* ChannelStripComponent::openIoConfigPopupForCapture (int mode)
{
    if (ioConfigModal.isOpen()) ioConfigModal.close();
    showTrackMode (jlimit (0, 2, track.mode.load (std::memory_order_relaxed)));
    modeSelector.setSelectedId (jlimit (0, 2, mode) + 1, juce::sendNotificationSync);
    openIoConfigPopup();
    return ioConfigModal.getBody();
}

void ChannelStripComponent::closeIoConfigPopupForCapture()
{
    if (ioConfigModal.isOpen()) ioConfigModal.close();
}

void ChannelStripComponent::refreshAuxSendLabel (int auxIdx)
{
    if (auxIdx < 0 || auxIdx >= (int) auxKnobLabels.size()) return;
    // Read the LIVE (animated) value so the label matches the knob, which is
    // driven from liveAuxSendDb (lane value in Read/Touch, setpoint in Off);
    // reading auxSendDb left the text stale during automation / MIDI moves.
    const float dB    = track.strip.liveAuxSendDb[(size_t) auxIdx]
                              .load (std::memory_order_relaxed);
    const bool  isPre = track.strip.auxSendPreFader[(size_t) auxIdx]
                              .load (std::memory_order_relaxed);

    auxKnobLabels[(size_t) auxIdx].setText (duskstudio::auxSendCaption (dB, isPre),
                                            juce::dontSendNotification);

    // Outline-colour cue mirrors the PRE text - bright amber ring when
    // pre-fader, dim default when post. Updated here (not just in ctor)
    // so the right-click PRE/POST toggle reflects on the knob ring
    // without needing a strip rebuild.
    if (auxIdx < (int) auxKnobs.size() && auxKnobs[(size_t) auxIdx] != nullptr)
    {
        auxKnobs[(size_t) auxIdx]->setColour (
            juce::Slider::rotarySliderOutlineColourId,
            isPre ? juce::Colour (0xffffc060)
                  : juce::Colour (0xff404048));
        auxKnobs[(size_t) auxIdx]->repaint();
    }
}

void ChannelStripComponent::refreshPrintButtonForMode()
{
    const bool isMidi = (track.mode.load (std::memory_order_relaxed)
                        == (int) Track::Mode::Midi);
    const bool frozen = track.frozen.load (std::memory_order_relaxed);

    // The button is FREEZE for any MIDI track, and for an audio track once it
    // has a recorded take - at that point PRINT (a capture-time decision) is
    // moot and you'd rather bake the insert + EQ/comp to reclaim CPU (a big win
    // at high oversampling). An empty audio track keeps PRINT. Driven each timer
    // tick, so the button flips to FREEZE the moment a recording lands.
    const bool showFreeze = frozen || isMidi || ! track.regions.empty();

    if (! showFreeze)
    {
        // Empty audio track: PRINT toggle (capture post-EQ/comp into the take).
        printButton.setClickingTogglesState (true);
        printButton.setEnabled (true);
        printButton.setButtonText ("PRINT");
        printButton.setColour (juce::TextButton::buttonColourId,  kControlBackground);
        printButton.setColour (juce::TextButton::textColourOffId, kControlOffText);
        printButton.setToggleState (track.printEffects.load (std::memory_order_relaxed),
                                     juce::dontSendNotification);
        printButton.setTooltip ("PRINT - when on, the recorded WAV captures "
                                  "the post-EQ/post-comp signal (effects baked "
                                  "in). Off = clean input recorded; effects "
                                  "only at playback.");
        // Restore the PRINT-specific a11y metadata - otherwise a FREEZE->PRINT flip
        // leaves the stale "Freeze track" title/help for assistive tech.
        printButton.setTitle ("Print effects on record");
        printButton.setHelpText (printButton.getTooltip());
        return;
    }

    // FREEZE: render the track (MIDI instrument or recorded audio, plus its
    // insert + EQ + comp) to a WAV and bypass that DSP to free CPU. A frozen
    // track shows a snowflake; click toggles freeze/unfreeze.
    const juce::String what = isMidi ? "instrument + EQ + comp"
                                      : "insert + EQ + comp";
    printButton.setClickingTogglesState (false);
    // Clear any leftover toggle bit from a prior PRINT-ON state - otherwise the
    // button paints with buttonOnColourId/textColourOnId (the orange PRINT-on
    // look) instead of the FREEZE/snowflake colours set below.
    printButton.setToggleState (false, juce::dontSendNotification);
    printButton.setEnabled (true);
    printButton.setButtonText (frozen
        ? juce::String::charToString ((juce::juce_wchar) 0x2744)   // ❄ snowflake
        : juce::String ("FREEZE"));
    printButton.setColour (juce::TextButton::buttonColourId,
                            frozen ? juce::Colour (0xff2a5a78) : kControlBackground);
    printButton.setColour (juce::TextButton::textColourOffId,
                            frozen ? juce::Colour (0xffbfe4ff) : kControlOffText);
    printButton.setTooltip (frozen
        ? "FROZEN - the " + what + " are rendered to audio and bypassed to free "
          "CPU. Click to unfreeze and edit again."
        : "FREEZE - render this track (" + what + ") to audio and bypass that "
          "DSP to free CPU. Click again to unfreeze.");
    // Keep assistive-tech metadata in step with the current mode (not the old
    // "print effects on record" label).
    printButton.setTitle (frozen ? "Unfreeze track" : "Freeze track");
    printButton.setHelpText (printButton.getTooltip());
}

void ChannelStripComponent::handleFreezeClick()
{
    // Freeze/unfreeze rebuild playback and the freeze render detaches the
    // audio callback - mid-take that kills the recording, mid-playback it
    // glitches. Same isStopped gate as the other offline operations.
    if (! engine.getTransport().isStopped())
    {
        showDuskAlert (*this, "Transport is rolling",
                       "Stop playback or recording before freezing or "
                       "unfreezing a track.");
        return;
    }

    // Unfreeze is cheap (no render) - do it inline and refresh the button.
    if (track.frozen.load (std::memory_order_relaxed))
    {
        engine.unfreezeTrack (trackIndex);
        refreshPrintButtonForMode();
        return;
    }

    // Freeze renders offline; run it async behind a progress + cancel modal so a
    // long render never wedges the UI. The dialog commits the freeze on success;
    // we just refresh the button (snowflake) when it closes.
    auto dialog = std::make_unique<FreezeDialog> (engine, session, trackIndex);
    dialog->setSize (440, 150);

    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    dialog->onRequestClose = [safe]
    {
        if (auto* self = safe.getComponent())
        {
            self->freezeModal.close();
            self->refreshPrintButtonForMode();
        }
    };

    // Top-level host: on the immediate parent (ConsoleView) a stage switch
    // hides the running render's only Cancel / Close controls with the view.
    auto* parent = getTopLevelComponent();
    // Non-dismissable by stray click / Escape: only the dialog's Cancel / Close
    // buttons drive teardown, so a render is never torn down out from under the
    // worker (which would join the thread on the message thread mid-render).
    freezeModal.show (*parent, std::move (dialog), {}, false, false);
}

void ChannelStripComponent::refreshIoConfigButton()
{
    const int mode = jlimit (0, 2, track.mode.load (std::memory_order_relaxed));
    juce::String text;
    if (mode == 0)        // Mono
    {
        text = "Mono ";
        const auto in = inputSelector.getText();
        text += in.isEmpty() ? "None" : in;
    }
    else if (mode == 1)   // Stereo
    {
        const auto inL = inputSelector .getText();
        const auto inR = inputSelectorR.getText();
        text = "Stereo " + (inL.isEmpty() ? juce::String ("?") : inL)
                + " / " + (inR.isEmpty() ? juce::String ("?") : inR);
    }
    else                  // MIDI
    {
        auto port = midiInputSelector.getText();
        const auto ch = midiChannelSelector.getText();
        if (port.isEmpty()) port = "None";
        // U+00B7 middle dot via CharPointer_UTF8 - juce::String's char*
        // ctor uses the system locale which mangles UTF-8 on Linux.
        const juce::String midDot (juce::CharPointer_UTF8 ("\xc2\xb7"));
        text = "MIDI " + port + " " + midDot + " "
                + (ch.isEmpty() ? juce::String ("Omni") : ch);
    }
    if (ioConfigButton.getButtonText() != text)
        ioConfigButton.setButtonText (text);
}

void ChannelStripComponent::openEqEditorPopup()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
    if (isEqEditorOpen())
    {
        closeEqEditor();
        return;
    }
    closeCompEditorPopup();
    auxEditorModal.close();
    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr) topLevel = this;
    const auto parent = embedscale::nativeParentHandle (*topLevel);
    if (parent == 0)
    {
        showDuskAlert (*topLevel, "Multi-Q 2", "The editor cannot open because the main window is not ready.");
        return;
    }

    if (auto hook = EmbeddedModal::beforeModalShown())
        hook();

    if (eqEditor == nullptr)
    {
        eqEditorView = std::make_unique<builtin::ChannelEqEditorView>();
        const auto refreshResponse = [this]
        {
            const double rate = engine.getTimelineSampleRate();
            const int factor = session.oversamplingFactor.load (std::memory_order_relaxed);
            if (eqResponse.update (track.strip, rate * factor) && ! eqGraphArea.isEmpty())
                repaint (eqGraphArea);
        };
        eqEditorView->response = [this, refreshResponse]
        {
            refreshResponse();
            return eqResponse.total();
        };
        eqEditorView->digitalInstance = &engine.getChannelStrip (trackIndex).getDigitalEq();
        eqEditorView->oversamplingFactor = [this] { return session.oversamplingFactor.load (std::memory_order_relaxed); };
        eqEditorView->effectiveSampleRate = [this]
        {
            return engine.getTimelineSampleRate() * session.oversamplingFactor.load (std::memory_order_relaxed);
        };
        eqEditorView->uiPresets = [this]
        {
            const auto& indices = track.strip.digitalEq.presets;
            return std::to_string (indices[0]) + "," + std::to_string (indices[1]) + "," + std::to_string (indices[2]);
        };
        eqEditorView->trackName = [this] { return track.name; };
        eqEditorView->britGraphVisible = [this] { return eqEditorGraphShown; };
        eqEditorView->toggleBritGraph = [this] { eqEditorGraphShown = ! eqEditorGraphShown; };
        eqEditor = std::make_unique<imgui::DafEditorHost> (
            "channel-eq-editor", "The Multi-Q 2 editor", imgui::firstFrameMarkerPath ("channel-eq-editor"));

        imgui::DafEditorHost::Unit unit;
        unit.createEditor = [this] (std::uintptr_t nativeParent, std::uint32_t width,
                                    std::uint32_t height, double scale,
                                    builtin::DafEditorCallbacks callbacks, std::string&)
        {
            callbacks.stateEdited = [this] (const std::string& key, const std::string& value)
            {
                std::array<int, 3> indices {};
                if (key == "uiPresets" && std::sscanf (value.c_str(), "%d,%d,%d", &indices[0], &indices[1], &indices[2]) == 3)
                    track.strip.digitalEq.presets = indices;
            };
            return builtin::createChannelEqEditor (nativeParent, width, height, scale,
                                                    eqEditorView->effectiveSampleRate(), *eqEditorView,
                                                    std::move (callbacks));
        };
        unit.paramCount = imgui::channelEqDaf::parameterCount;
        unit.paramValue = [this] (int index)
        {
            if (index == kParamHqEnabled)
            {
                const int factor = eqEditorView->oversamplingFactor();
                return factor == 4 ? 2.0f : factor == 2 ? 1.0f : 0.0f;
            }
            return imgui::channelEqDaf::value (track.strip, index);
        };
        unit.setParam = [this] (int index, float value)
        {
            imgui::channelEqDaf::edit (track.strip, index, value);
            if (index == kParamEqType && track.strip.eqMode() != ChannelStripParams::EqMode::Digital)
                engine.getChannelStrip (trackIndex).getDigitalEq().setSolo (-1, false);
            repaint (eqArea);
        };
        unit.reflectConformedEdits = true;
        eqEditor->setUnit (std::move (unit));

        imgui::DafEditorHost::Callbacks callbacks;
        callbacks.closed = [this] { finishEqEditorClose(); };
        callbacks.gestureEnded = []
        {
            if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
                target->grabKeyboardFocus();
        };
        callbacks.geometry = [this] { return eqEditorGeometry(); };
        eqEditor->setCallbacks (std::move (callbacks));
    }

    eqEditorDim = std::make_unique<DimOverlay> (kEditorDimAlpha);
    eqEditorDim->setBounds (topLevel->getLocalBounds());
    eqEditorDim->onClick = [this] { closeEqEditor(); };
    topLevel->addAndMakeVisible (eqEditorDim.get());
    eqEditorHider.hideUnder (*topLevel, { eqEditorDim.get() });

    if (eqEditor->open (parent, eqEditorGeometry()))
        return;

    finishEqEditorClose();
    const auto& why = eqEditor->lastOpenFailure();
    showDuskAlert (*topLevel, "Multi-Q 2",
                   why.empty() ? "The editor cannot open on this display backend." : why.c_str());
   #else
    showDuskAlert (*this, "Multi-Q 2", "The editor needs the built-in native UI.");
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
imgui::DafEditorHost::Geometry ChannelStripComponent::eqEditorGeometry()
{
    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr) return {};
    const bool digital = track.strip.eqMode() == ChannelStripParams::EqMode::Digital;
    const auto fitted = embedscale::fittedChildGeometry (*topLevel, builtin::ChannelEqEditorView::designWidth(),
        builtin::ChannelEqEditorView::designHeight (eqEditorGraphShown, digital));
    if (eqEditorDim != nullptr)
    {
        eqEditorDim->setBounds (topLevel->getLocalBounds());
        eqEditorDim->setNativeChildArea (fitted.logical.expanded (1));
    }
    const auto& g = fitted.geometry;
    return { g.x, g.y, g.width, g.height, g.scale };
}

void ChannelStripComponent::finishEqEditorClose()
{
    engine.getChannelStrip (trackIndex).getDigitalEq().setSolo (-1, false);
    eqEditorDim.reset();
    eqEditorHider.restore();
    if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
        target->grabKeyboardFocus();
}
#endif

bool ChannelStripComponent::isEqEditorOpen() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
    return eqEditor != nullptr && eqEditor->isOpen();
   #else
    return false;
   #endif
}

void ChannelStripComponent::closeEqEditor()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
    if (isEqEditorOpen())
        eqEditor->close();
   #endif
}

void ChannelStripComponent::shutDownEqEditor()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
    if (eqEditor != nullptr)
    {
        // shutdown() skips the closed callback, which is what clears a band solo.
        eqEditor->shutdown();
        engine.getChannelStrip (trackIndex).getDigitalEq().setSolo (-1, false);
    }
    eqEditorDim.reset();
    eqEditorHider.restore();
   #endif
}

void ChannelStripComponent::openEqEditorForCapture()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
    if (! isEqEditorOpen())
    {
        eqEditorGraphShown = true;
        openEqEditorPopup();
    }
   #endif
}

void ChannelStripComponent::captureEqEditor (const std::string& capturePath)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
    if (eqEditorDrawnForScenario()
        && duskstudio::platform::captureNativeWindowToPpm (eqEditor->nativeWindow(), capturePath))
        return;
    std::remove (capturePath.c_str());
    std::fprintf (stderr, "[capture] the Multi-Q 2 editor gave no frame for %s\n", capturePath.c_str());
   #else
    (void) capturePath;
   #endif
}

void ChannelStripComponent::openCompEditorForCapture()
{
    if (! isCompEditorOpen())
        openCompEditorPopup();
}

bool ChannelStripComponent::compEditorDrawnForCapture() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return isCompEditorOpen() && compEditor->hasRenderedFrame();
   #else
    return false;
   #endif
}

void ChannelStripComponent::captureCompEditor (const std::string& capturePath)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // A partial file, or one left by an earlier run, would still be converted
    // into a manual figure.
    if (! compEditorDrawnForCapture()
        || ! duskstudio::platform::captureNativeWindowToPpm (compEditor->nativeWindow(), capturePath))
    {
        std::remove (capturePath.c_str());
        std::fprintf (stderr, "[capture] the compressor editor gave no frame for %s\n",
                      capturePath.c_str());
    }
   #else
    (void) capturePath;
   #endif
}

bool ChannelStripComponent::inputPanelForScenario (const std::string& input)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (builtinEditorWindow != nullptr && builtinEditorWindow->isOpen())
        return builtinEditorWindow->inputForScenario (input);
   #else
    (void) input;
   #endif
    return false;
}

bool ChannelStripComponent::moduleEditorOpenForScenario (int module) const
{
    if (module == 0) return isEqEditorOpen();
    if (module == 2) return auxEditorModal.isOpen();
    return isCompEditorOpen();
}

bool ChannelStripComponent::isCompEditorOpen() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return compEditor != nullptr && compEditor->isOpen();
   #else
    return false;
   #endif
}

std::string ChannelStripComponent::moduleEditorTitleForScenario (int module) const
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
    return module == 0 && eqEditorDrawnForScenario() ? eqEditorView->trackName() : std::string {};
   #else
    (void) module;
    return {};
   #endif
}

bool ChannelStripComponent::eqEditorDrawnForScenario() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
    return isEqEditorOpen() && eqEditor->hasRenderedFrame();
   #else
    return false;
   #endif
}

bool ChannelStripComponent::editEqEditorForScenario (std::string_view symbol, float value)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
    return isEqEditorOpen() && eqEditor->editForScenario (imgui::channelEqDaf::parameterIndex (symbol), value);
   #else
    (void) symbol;
    (void) value;
    return false;
   #endif
}

std::optional<float> ChannelStripComponent::eqEditorValueForScenario (std::string_view symbol) const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_DUSK_DSP
    if (isEqEditorOpen())
        return eqEditor->shownValueForScenario (imgui::channelEqDaf::parameterIndex (symbol));
   #else
    (void) symbol;
   #endif
    return std::nullopt;
}

void ChannelStripComponent::closeModuleEditorsForScenario()
{
    closeEqEditor();
    auxEditorModal.close();
    closeCompEditorPopup();
}

void ChannelStripComponent::closeCompEditorForCapture()
{
    closeCompEditorPopup();
}

void ChannelStripComponent::closeCompEditorPopup()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (compEditor != nullptr && compEditor->isOpen())
        compEditor->close();
   #endif
}

void ChannelStripComponent::closeBuiltinEditorPopup()
{
    closeSfzLibrary();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (builtinEditorWindow != nullptr && builtinEditorWindow->isOpen())
        builtinEditorWindow->close();
    if (builtinPluginEditor != nullptr && builtinPluginEditor->isOpen())
        builtinPluginEditor->close();
   #endif
}

void ChannelStripComponent::closeSfzLibrary()
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (sfzLibraryWindow != nullptr && sfzLibraryWindow->isOpen()) sfzLibraryWindow->close();
   #endif
}

bool ChannelStripComponent::isSfzLibraryOpen() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return sfzLibraryWindow != nullptr && sfzLibraryWindow->isOpen();
   #else
    return false;
   #endif
}

bool ChannelStripComponent::offerSfzLibraryKey (const std::string& description, std::uint32_t character)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return sfzLibraryWindow != nullptr && sfzLibraryWindow->offerShellKey (description, character);
   #else
    (void) description; (void) character;
    return false;
   #endif
}

bool ChannelStripComponent::sfzLibraryPointerForScenario (const std::string& control, float position, bool pressed)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return sfzLibraryWindow != nullptr && sfzLibraryWindow->pointerControlForScenario (control, position, pressed);
   #else
    (void) control; (void) position; (void) pressed;
    return false;
   #endif
}

bool ChannelStripComponent::sfzLibraryInputForScenario (const std::string& input)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return sfzLibraryWindow != nullptr && sfzLibraryWindow->inputForScenario (input);
   #else
    (void) input;
    return false;
   #endif
}

void ChannelStripComponent::captureSfzLibrary (const std::string& capturePath)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (sfzLibraryWindow != nullptr && sfzLibraryWindow->isOpen()) sfzLibraryWindow->captureNextFrameTo (capturePath);
   #else
    (void) capturePath;
   #endif
}

void ChannelStripComponent::openSfzLibrary()
{
   #if ! (DUSKSTUDIO_HAS_NATIVE_UI && DUSKSTUDIO_HAS_MULTISAMPLE)
    showDuskAlert (*this, "SFZ Manager", "The SFZ Manager needs the native UI and Multisample support.");
   #else
    if (isSfzLibraryOpen()) return;
    closeCompEditorPopup();
    closeBuiltinEditorPopup();
    closePluginEditor();
    pluginEditorModal.closeAndDeleteBodyNow();
    closeEqEditor();
    if (auxEditorModal.isOpen()) auxEditorModal.close();
    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr) topLevel = this;
    const auto parentHandle = embedscale::nativeParentHandle (*topLevel);
    if (parentHandle == 0)
    {
        showDuskAlert (*topLevel, "SFZ Manager", "The manager cannot open: the main window is not ready.");
        return;
    }
    if (auto hook = EmbeddedModal::beforeModalShown()) hook();
    if (sfzLibraryWindow == nullptr)
    {
        sfzLibraryWindow = std::make_unique<imgui::DuskPanelWindow> (
            "dusk-studio-sfz-library", "sfz-library", "SFZ Manager");
        sfzLibraryWindow->setShellKeys (imgui::PanelShellKeys::dialog);
        imgui::DuskPanelWindow::Callbacks callbacks;
        callbacks.dismissed = [this] { closeSfzLibrary(); };
        callbacks.closed = [this]
        {
            sfzLibraryDim.reset();
            sfzLibraryHider.restore();
            if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent()) target->grabKeyboardFocus();
        };
        callbacks.shortcut = [] (imgui::ShellShortcut shortcut) { return dispatchShellShortcut (shortcut); };
        callbacks.geometry = [this]
        {
            auto* const top = getTopLevelComponent();
            if (top == nullptr || sfzLibraryWindow == nullptr) return imgui::DuskPanelWindow::Geometry {};
            const auto plate = sfzLibraryWindow->plateSize();
            const auto bounds = embedscale::centredChildBounds (*top, plate.width, plate.height);
            if (sfzLibraryDim != nullptr)
            {
                sfzLibraryDim->setBounds (top->getLocalBounds());
                sfzLibraryDim->setNativeChildArea (bounds.expanded (1));
            }
            const auto geometry = embedscale::childGeometryFor (*top, bounds);
            return imgui::DuskPanelWindow::Geometry { geometry.x, geometry.y, geometry.width, geometry.height, geometry.scale };
        };
        sfzLibraryWindow->setCallbacks (std::move (callbacks));
    }
    StripSafePointer safe (this);
    auto offlineLocator = engine.getSession().track (trackIndex).nativeMultisampleLocator;
    if (const auto* instance = engine.getChannelStrip (trackIndex).getNativeMultisampleSlot().getInstance();
        instance != nullptr && instance->hasLoadedRuntime()) offlineLocator.reset();
    sfzLibraryWindow->setView (imgui::makeSfzRepositoryView (engine.getSfzLibrary(),
        [safe] (const auto& pack, const auto& instrument)
        {
            if (auto* self = safe.getComponent())
                self->loadNativeMultisampleForChannel (
                    pack.directory / std::filesystem::u8path (instrument.relativePath), pack.locatorFor (instrument), true);
        },
        [safe]
        {
            if (auto* self = safe.getComponent()) return self->engine.managedSfzInUse();
            return std::vector<sfz::ManagedSfzLocator> {};
        },
        [safe, sourceOpen = sfzSourceOpenForScenario] (const std::string& url)
        {
            if (auto* self = safe.getComponent())
            {
                if (sourceOpen) sourceOpen (url);
                else if (! dusk::desktop::openHttpsUrl (url))
                    showDuskAlert (*self, "SFZ Manager", "The source website could not be opened.");
            }
        },
        [safe]
        {
            auto* self = safe.getComponent();
            if (self == nullptr) return;
            self->closeSfzLibrary();
            sfzlibrary::show (*self,
                [safe] (const auto& file)
                {
                    if (auto* target = safe.getComponent())
                        target->loadNativeMultisampleForChannel (
                            std::filesystem::u8path (file.getFullPathName().toStdString()), {}, true);
                },
                [safe]
                {
                    auto* target = safe.getComponent();
                    if (target == nullptr) return;
                    filebrowser::open (*target, { "Load soundfont (.sfz / .sf2 / .bank.xml)", {}, "*.sfz;*.sf2;*.bank.xml", filebrowser::Mode::Open },
                        [safe] (const auto& file)
                        {
                            if (auto* owner = safe.getComponent(); owner != nullptr
                                && filebrowser::isAcceptableChoice (file.getFullPathName().toStdString(),
                                                                     filebrowser::Mode::Open, false, false))
                            {
                                auto soundfont = file;
                                if (file.getFileName().toLowerCase().endsWith (".bank.xml"))
                                {
                                    const auto bank = AriaBank::tryLoadFromSfz (file);
                                    if (! bank || bank->programs.empty())
                                    {
                                        showDuskAlert (*owner, "Bank load failed", "Bank manifest had no programs.");
                                        return;
                                    }
                                    soundfont = bank->programs.front().sfzFile;
                                }
                                owner->loadNativeMultisampleForChannel (
                                    std::filesystem::u8path (soundfont.getFullPathName().toStdString()), {}, true);
                            }
                        });
                });
        }, std::move (offlineLocator),
        [safe] (const auto& pack, const auto& instrument)
        {
            if (auto* self = safe.getComponent())
            {
                const bool queued = self->engine.requestManagedSfzRelink (self->trackIndex, pack.locatorFor (instrument),
                    [safe] (bool success, std::string error)
                    {
                        if (auto* target = safe.getComponent())
                        {
                            if (! success) { showDuskAlert (*target, "Couldn't relink soundfont", error.c_str()); return; }
                            target->refreshPluginSlotButton();
                            target->closeSfzLibrary();
                            target->openEditorForPick();
                        }
                    }, [safe]
                    {
                        if (auto* target = safe.getComponent()) target->dropPluginEditor (NativeEditorTeardown::Destroy);
                    });
                if (! queued) showDuskAlert (*self, "Couldn't relink soundfont",
                    "Select an installed version of the same pack for an offline slot. Its saved instrument state must be readable.");
            }
        }));
    const auto plate = sfzLibraryWindow->plateSize();
    const auto bounds = embedscale::centredChildBounds (*topLevel, plate.width, plate.height);
    sfzLibraryDim = std::make_unique<DimOverlay> (sfzLibraryWindow->dimAlpha());
    sfzLibraryDim->setBounds (topLevel->getLocalBounds());
    sfzLibraryDim->setNativeChildArea (bounds.expanded (1));
    sfzLibraryDim->onClick = [this] { closeSfzLibrary(); };
    topLevel->addAndMakeVisible (sfzLibraryDim.get());
    sfzLibraryHider.hideUnder (*topLevel, { sfzLibraryDim.get() });
    const auto geometry = embedscale::childGeometryFor (*topLevel, bounds);
    if (! sfzLibraryWindow->open (parentHandle,
        { geometry.x, geometry.y, geometry.width, geometry.height, geometry.scale }))
    {
        sfzLibraryDim.reset();
        sfzLibraryHider.restore();
        const auto& error = sfzLibraryWindow->lastOpenFailure();
        showDuskAlert (*topLevel, "SFZ Manager", error.empty() ? "The manager cannot open on this display backend." : error.c_str());
    }
   #endif
}

bool ChannelStripComponent::isBuiltinEditorOpen() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return (builtinEditorWindow != nullptr && builtinEditorWindow->isOpen())
        || (builtinPluginEditor != nullptr && builtinPluginEditor->isOpen());
   #else
    return false;
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI
imgui::DafEditorHost::Geometry ChannelStripComponent::builtinPluginEditorGeometry()
{
    auto* const topLevel = getTopLevelComponent();
    if (topLevel == nullptr)
        return {};

    auto& slot = engine.getChannelStrip (trackIndex).getBuiltinSlot();
    const int designWidth = (int) slot.pluginEditorWidth();
    const int designHeight = (int) slot.pluginEditorHeight();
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

    if (builtinEditorDim != nullptr)
    {
        builtinEditorDim->setBounds (topLevel->getLocalBounds());
        builtinEditorDim->setNativeChildArea (logical.expanded (1));
    }

    auto geometry = embedscale::childGeometryFor (*topLevel, logical);
    geometry.scale *= fit;
    return { geometry.x, geometry.y, geometry.width, geometry.height, geometry.scale };
}

void ChannelStripComponent::openBuiltinPluginEditor (std::uintptr_t parentHandle)
{
    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr)
        topLevel = this;

    if (builtinPluginEditor == nullptr)
    {
        builtinPluginEditor = std::make_unique<imgui::DafEditorHost> (
            "builtin-plugin-editor", "The unit's editor",
            imgui::firstFrameMarkerPath ("builtin-plugin-editor"));

        // The strip outlives the host it owns, and the slot is the strip's, so the
        // wiring reaches both through the engine rather than capturing either.
        imgui::DafEditorHost::Unit unit;
        unit.createEditor = [this] (std::uintptr_t parent, std::uint32_t width,
                                    std::uint32_t height, double scale,
                                    builtin::DafEditorCallbacks callbacks,
                                    std::string& error)
        {
            return engine.getChannelStrip (trackIndex).getBuiltinSlot()
                       .createPluginEditor (parent, width, height, scale,
                                            std::move (callbacks), error);
        };
        unit.paramCount = [this]
            { return engine.getChannelStrip (trackIndex).getBuiltinSlot().paramCount(); };
        unit.paramValue = [this] (int index)
            { return engine.getChannelStrip (trackIndex).getBuiltinSlot().getParamValue (index); };
        unit.setParam = [this] (int index, float value)
            { engine.getChannelStrip (trackIndex).getBuiltinSlot().setParamValue (index, value); };
        unit.noteTouched = [this] (int index)
            { engine.getChannelStrip (trackIndex).getBuiltinSlot().noteParamTouched (index); };
        builtinPluginEditor->setUnit (std::move (unit));

        // Raw `this`: the strip owns the host, and the host drops its callbacks
        // before its own teardown, so none of them outlives the strip.
        imgui::DafEditorHost::Callbacks callbacks;
        callbacks.closed = [this] { finishBuiltinPluginEditorClose(); };
        // A click into the editor takes the keyboard with it, so the shell takes it
        // back at the end of every gesture and the transport keys keep working.
        callbacks.gestureEnded = []
        {
            if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
                target->grabKeyboardFocus();
        };
        callbacks.geometry = [this] { return builtinPluginEditorGeometry(); };
        builtinPluginEditor->setCallbacks (std::move (callbacks));
    }

    builtinEditorDim = std::make_unique<DimOverlay> (0.28f);
    builtinEditorDim->setBounds (topLevel->getLocalBounds());
    builtinEditorDim->onClick = [this] { closeBuiltinEditorPopup(); };
    topLevel->addAndMakeVisible (builtinEditorDim.get());
    builtinEditorHider.hideUnder (*topLevel, { builtinEditorDim.get() });

    const auto geometry = builtinPluginEditorGeometry();
    if (geometry.width >= 2 && geometry.height >= 2
        && builtinPluginEditor->open (parentHandle, geometry))
    {
        // The editor dereferences the unit's DSP on every pump, so the insert is
        // told how to end it before it frees that DSP - on a remove, on a
        // replacement, and on whatever a later caller invents. The strip owns
        // the only reference to that teardown, so nothing reaches the strip
        // through it once the strip has gone.
        builtinPluginEditorRelease = std::make_shared<std::function<void()>> (
            [this] { dropBuiltinPluginEditor(); });
        engine.getChannelStrip (trackIndex).getBuiltinSlot()
              .setInstanceReleaseHook (builtinPluginEditorRelease);
        return;
    }

    builtinEditorDim.reset();
    builtinEditorHider.restore();
    const auto& why = builtinPluginEditor->lastOpenFailure();
    showDuskAlert (*topLevel, "Built-in unit",
                   why.empty() ? "The editor cannot open on this display backend."
                               : why.c_str());
}

void ChannelStripComponent::dropBuiltinPluginEditor()
{
    builtinPluginEditorRelease.reset();
    if (builtinPluginEditor == nullptr) return;

    const bool wasOpen = builtinPluginEditor->isOpen();
    builtinPluginEditor->shutdown();
    if (wasOpen)
        finishBuiltinPluginEditorClose();
}

void ChannelStripComponent::finishBuiltinPluginEditorClose()
{
    builtinEditorDim.reset();
    builtinEditorHider.restore();
    if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
        target->grabKeyboardFocus();
}
#endif

bool ChannelStripComponent::openBuiltinEditorForCapture (const std::string& capturePath)
{
    openBuiltinEditorPopup();
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (builtinEditorWindow == nullptr || ! builtinEditorWindow->isOpen())
        return false;
    builtinEditorWindow->captureNextFrameTo (capturePath);
    return true;
   #else
    (void) capturePath;
    return false;
   #endif
}

bool ChannelStripComponent::builtinPluginEditorReadyForCapture() const noexcept
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    return builtinPluginEditor == nullptr || ! builtinPluginEditor->isOpen()
        || builtinPluginEditor->hasRenderedFrame();
   #else
    return true;
   #endif
}

void ChannelStripComponent::captureBuiltinPluginEditor (const std::string& capturePath)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    if (builtinPluginEditor == nullptr || ! builtinPluginEditor->isOpen())
        return;

    // A partial file, or one left by an earlier run, would still be converted
    // into a manual figure.
    if (! builtinPluginEditor->hasRenderedFrame())
    {
        std::remove (capturePath.c_str());
        std::fprintf (stderr, "[capture] the unit editor had not drawn a frame for %s\n",
                      capturePath.c_str());
        return;
    }

    if (! duskstudio::platform::captureNativeWindowToPpm (
              builtinPluginEditor->nativeWindow(), capturePath))
    {
        std::remove (capturePath.c_str());
        std::fprintf (stderr, "[capture] could not read the unit editor back to %s\n",
                      capturePath.c_str());
    }
   #else
    (void) capturePath;
   #endif
}

bool ChannelStripComponent::builtinPointerForScenario (const std::string& control, float position, bool pressed)
{
   #if DUSKSTUDIO_HAS_NATIVE_UI
    // A unit with an editor of its own takes the press as one whole gesture on
    // the named control, through the callbacks that editor was handed.
    if (builtinPluginEditor != nullptr && builtinPluginEditor->isOpen())
    {
        if (! pressed) return true;
        const auto& slot = engine.getChannelStrip (trackIndex).getBuiltinSlot();
        for (int i = 0; i < slot.paramCount(); ++i)
            if (const auto* info = slot.paramInfo (i); info != nullptr && info->id != nullptr && control == info->id)
                return builtinPluginEditor->editForScenario (
                    i, info->minValue + std::clamp (position, 0.0f, 1.0f) * (info->maxValue - info->minValue));
        return false;
    }
    return builtinEditorWindow != nullptr && builtinEditorWindow->pointerControlForScenario (control, position, pressed);
   #else
    (void) control; (void) position; (void) pressed;
    return false;
   #endif
}

void ChannelStripComponent::openBuiltinEditorPopup()
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    showDuskAlert (*this, "Built-in unit",
                   "The built-in unit editor needs the native UI, which this build "
                   "was made without.");
   #else
    auto& strip = engine.getChannelStrip (trackIndex);
    if (! strip.isBuiltinLoaded())
        return;

    if (builtinEditorWindow != nullptr && builtinEditorWindow->isOpen())
    {
        builtinEditorWindow->close();
        return;
    }
    if (builtinPluginEditor != nullptr && builtinPluginEditor->isOpen())
    {
        builtinPluginEditor->close();
        return;
    }

    closeCompEditorPopup();
    closeEqEditor();
    if (auxEditorModal.isOpen()) auxEditorModal.close();

    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr) topLevel = this;
    const auto parentHandle = embedscale::nativeParentHandle (*topLevel);
    if (parentHandle == 0)
    {
        showDuskAlert (*topLevel, "Built-in unit",
                       "The editor cannot open: the main window is not ready.");
        return;
    }

    if (auto hook = EmbeddedModal::beforeModalShown())
        hook();

    // A unit that is one of Dusk's own plug-ins opens the plug-in's own editor.
    // The rest are drawn from their parameter table.
    if (strip.getBuiltinSlot().hasPluginEditor())
    {
        openBuiltinPluginEditor (parentHandle);
        return;
    }

    if (builtinEditorWindow == nullptr)
    {
        builtinEditorWindow = std::make_unique<imgui::DuskPanelWindow> (
            "dusk-studio-builtin-editor", "builtin-editor", "Built-in unit");
        builtinEditorWindow->setShellKeys (imgui::PanelShellKeys::dialog);

        // Raw `this`: the strip owns the window, and the window's teardown drops
        // the host's callbacks before anything can fire.
        imgui::DuskPanelWindow::Callbacks callbacks;
        callbacks.dismissed = [this] { closeBuiltinEditorPopup(); };
        callbacks.closed = [this]
        {
            builtinEditorDim.reset();
            builtinEditorHider.restore();
            if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
                target->grabKeyboardFocus();
        };
        callbacks.shortcut = [] (imgui::ShellShortcut shortcut)
        {
            return dispatchShellShortcut (shortcut);
        };
        callbacks.geometry = [this]
        {
            auto* const top = getTopLevelComponent();
            if (top == nullptr || builtinEditorWindow == nullptr)
                return imgui::DuskPanelWindow::Geometry {};

            const auto plate = builtinEditorWindow->plateSize();
            const auto bounds = embedscale::centredChildBounds (*top, plate.width,
                                                                plate.height);
            if (builtinEditorDim != nullptr)
            {
                builtinEditorDim->setBounds (top->getLocalBounds());
                builtinEditorDim->setNativeChildArea (bounds.expanded (1));
            }
            const auto g = embedscale::childGeometryFor (*top, bounds);
            return imgui::DuskPanelWindow::Geometry { g.x, g.y, g.width, g.height, g.scale };
        };
        builtinEditorWindow->setCallbacks (std::move (callbacks));
    }

    auto& slot = strip.getBuiltinSlot();
    builtinEditorWindow->setView (imgui::makeBuiltinUnitView (
        slot, slot.displayName(),
        [&slot] (int paramIndex) { slot.noteParamTouched (paramIndex); }));

    const auto plate = builtinEditorWindow->plateSize();
    const auto logical = embedscale::centredChildBounds (*topLevel, plate.width, plate.height);

    builtinEditorDim = std::make_unique<DimOverlay> (builtinEditorWindow->dimAlpha());
    builtinEditorDim->setBounds (topLevel->getLocalBounds());
    builtinEditorDim->setNativeChildArea (logical.expanded (1));
    builtinEditorDim->onClick = [this] { closeBuiltinEditorPopup(); };
    topLevel->addAndMakeVisible (builtinEditorDim.get());
    builtinEditorHider.hideUnder (*topLevel, { builtinEditorDim.get() });

    const auto geometry = embedscale::childGeometryFor (*topLevel, logical);
    if (! builtinEditorWindow->open (parentHandle,
                                     { geometry.x, geometry.y, geometry.width,
                                       geometry.height, geometry.scale }))
    {
        builtinEditorDim.reset();
        builtinEditorHider.restore();
        const auto& why = builtinEditorWindow->lastOpenFailure();
        showDuskAlert (*topLevel, "Built-in unit",
                       why.empty() ? "The editor cannot open on this display backend."
                                   : why.c_str());
    }
   #endif
}

#if DUSKSTUDIO_HAS_NATIVE_UI
imgui::DafEditorHost::Geometry ChannelStripComponent::compEditorGeometry()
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

void ChannelStripComponent::finishCompEditorClose()
{
    compEditorDim.reset();
    compEditorHider.restore();
    if (auto* target = EmbeddedModal::focusRestoreTarget().getComponent())
        target->grabKeyboardFocus();
}
#endif

void ChannelStripComponent::openCompEditorPopup()
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    showDuskAlert (*this, "Compressor",
                   "The compressor editor needs the native UI, which this build "
                   "was made without.");
   #else
    if (isCompEditorOpen())
    {
        closeCompEditorPopup();
        return;
    }

    closeEqEditor();
    if (auxEditorModal.isOpen()) auxEditorModal.close();

    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr) topLevel = this;
    const auto parentHandle = embedscale::nativeParentHandle (*topLevel);
    if (parentHandle == 0)
    {
        showDuskAlert (*topLevel, "Compressor",
                       "The compressor editor cannot open: the main window is not ready.");
        return;
    }

    // A modal centred over an embedded native child lands inside it, so the notepad
    // and every other native editor go before this one takes the window.
    if (auto hook = EmbeddedModal::beforeModalShown())
        hook();

    if (compEditor == nullptr)
    {
        // A mono block runs the mono instance and every other block the stereo
        // one. The editor follows the width the strip last ran, which the
        // track's mode alone can miss, so its meters read the instance that
        // plays; before the strip has run, it follows the mode.
        imgui::CompEditorTarget binding;
        binding.comp       = &track.strip.comp;
        binding.engaged    = &track.strip.compEnabled;
        binding.stripMode  = &track.strip.compMode;
        binding.modePicked = &track.strip.compModePicked;
        compEditor = std::make_unique<imgui::CompEditorHost> (
            [this]() -> MultiCompStage&
            {
                const bool stereo = track.mode.load (std::memory_order_relaxed) != (int) Track::Mode::Mono
                                 || track.frozen.load (std::memory_order_relaxed);
                return engine.getChannelStrip (trackIndex).getEditorCompressor (stereo);
            },
            binding);

        // Raw `this`: the strip owns the host and destroys it before its own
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
    // Native plugin editors paint above any framework child regardless of z-order,
    // so they hide for the editor's lifetime exactly as under an embedded modal.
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

namespace
{
// Compact-mode popup body for the AUX sends. Mirrors the inline 4-knob row's
// behaviour: same param atoms (track.strip.auxSendDb), same colour grammar,
// same off-sentinel mapping. Sized so the 4 knobs sit at a comfortable
// editing diameter - bigger than the inline strip's 24 px rotaries.
class AuxSendsCompactPanel : public juce::Component, private dusk::Timer
{
public:
    AuxSendsCompactPanel (Track& t, Session& s) : track (t), sessionRef (s)
    {
        startTimerHz (15);   // poll the session aux names so an edit here
                              // syncs with renames elsewhere on the strip.
        static const juce::Colour colours[ChannelStripParams::kNumAuxSends] = {
            juce::Colour (0xff5a8ad0), juce::Colour (0xff9080c0),
            juce::Colour (0xffe0c050), juce::Colour (0xff60c060),
        };
        auto styleCaption = [] (juce::Label& l, juce::Colour colour, float fontHeight)
        {
            l.setJustificationType (juce::Justification::centred);
            l.setFont (juce::Font (juce::FontOptions (fontHeight, juce::Font::bold)));
            l.setColour (juce::Label::textColourId, colour);
        };

        // Which strip these sends belong to. No header controls to share the
        // row with, so the title takes one of its own above the knobs.
        titleLabel.setText (track.name, juce::dontSendNotification);
        styleCaption (titleLabel, juce::Colour (editorTitle::kColour), editorTitle::kFontSize);
        titleLabel.setMinimumHorizontalScale (1.0f);
        addAndMakeVisible (titleLabel);

        for (int i = 0; i < ChannelStripParams::kNumAuxSends; ++i)
        {
            auto& k = knobs[(size_t) i];
            k.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            k.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            k.setRange (ChannelStripParams::kAuxSendMinDb,
                          ChannelStripParams::kAuxSendMaxDb, 0.1);
            k.setSkewFactorFromMidPoint (-12.0);
            k.setColour (juce::Slider::rotarySliderFillColourId,    colours[i]);
            {
                const bool initialPre = track.strip.auxSendPreFader[(size_t) i]
                                              .load (std::memory_order_relaxed);
                k.setColour (juce::Slider::rotarySliderOutlineColourId,
                              initialPre ? juce::Colour (0xffffc060)
                                          : juce::Colour (0xff404048));
            }
            k.setDoubleClickReturnValue (true, ChannelStripParams::kAuxSendOffDb);
            k.setTooltip ("AUX " + std::to_string (i + 1) + " send level. "
                            "Double-click for OFF.");
            k.setTitle ("AUX editor aux " + std::to_string (i + 1) + " send");
            k.setHelpText ("Aux " + std::to_string (i + 1) + " send level in decibels; OFF when fully down.");
            k.textFromValueFunction = [] (double v) { return duskstudio::auxSendValueText (v); };
            k.valueFromTextFunction = [] (const auto& text) { return duskstudio::auxSendFromText (text.toStdString()); };

            const float initial = track.strip.auxSendDb[(size_t) i].load (std::memory_order_relaxed);
            k.setValue (initial <= ChannelStripParams::kAuxSendMinDb + 0.01f
                            ? ChannelStripParams::kAuxSendOffDb : initial,
                          juce::dontSendNotification);

            k.onValueChange = [this, i]
            {
                const float v = (float) knobs[(size_t) i].getValue();
                const float stored = (v <= ChannelStripParams::kAuxSendMinDb + 0.01f)
                                            ? ChannelStripParams::kAuxSendOffDb : v;
                track.strip.auxSendDb[(size_t) i].store (stored, std::memory_order_relaxed);
                const bool preFader = track.strip.auxSendPreFader[(size_t) i]
                                          .load (std::memory_order_relaxed);
                valueLabels[(size_t) i].setText (duskstudio::auxSendCaption (stored, preFader),
                                                    juce::dontSendNotification);
            };
            k.onDragStart = [this, i]
            {
                track.strip.auxSendTouched[(size_t) i].store (true, std::memory_order_release);
            };
            k.onDragEnd = [this, i]
            {
                track.strip.auxSendTouched[(size_t) i].store (false, std::memory_order_release);
            };
            addAndMakeVisible (k);

            auto& il = indexLabels[(size_t) i];
            il.setText (sessionRef.auxLane (i).name, juce::dontSendNotification);
            styleCaption (il, colours[i].brighter (0.2f), 11.0f);
            il.setMinimumHorizontalScale (0.5f);
            il.setTooltip ("Double-click to rename this AUX send.");
            il.setEditable (false, true, false);
            disableLabelEditorPopup (il);
            il.setColour (juce::Label::backgroundWhenEditingColourId, kControlBackground);
            il.setColour (juce::Label::textWhenEditingColourId,       juce::Colours::white);
            il.onTextChange = [this, i]
            {
                auto& lbl = indexLabels[(size_t) i];
                auto txt = lbl.getText().trim();
                if (txt.isEmpty())
                {
                    lbl.setText (sessionRef.auxLane (i).name, juce::dontSendNotification);
                    return;
                }
                constexpr int kAuxNameMaxChars = 12;
                if (txt.length() > kAuxNameMaxChars)
                    txt = txt.substring (0, kAuxNameMaxChars);
                sessionRef.auxLane (i).name = txt.toStdString();
                lbl.setText (txt, juce::dontSendNotification);
            };
            addAndMakeVisible (il);

            auto& vl = valueLabels[(size_t) i];
            styleCaption (vl, juce::Colour (0xffd8d8d8), 11.0f);
            {
                const bool initialPre = track.strip.auxSendPreFader[(size_t) i]
                                             .load (std::memory_order_relaxed);
                vl.setText (duskstudio::auxSendCaption (initial, initialPre),
                              juce::dontSendNotification);
            }
            addAndMakeVisible (vl);
        }

        setSize (260, 130 + kTitleRowH + kTitleRowGap);
    }

    ~AuxSendsCompactPanel() override { stopTimer(); }

    void resized() override
    {
        auto area = getLocalBounds().reduced (10);
        titleLabel.setBounds (area.removeFromTop (kTitleRowH));
        area.removeFromTop (kTitleRowGap);
        const int colW = area.getWidth() / ChannelStripParams::kNumAuxSends;
        for (int i = 0; i < ChannelStripParams::kNumAuxSends; ++i)
        {
            auto col = juce::Rectangle<int> (area.getX() + i * colW, area.getY(),
                                                colW, area.getHeight());
            indexLabels[(size_t) i].setBounds (col.removeFromTop (14));
            valueLabels[(size_t) i].setBounds (col.removeFromBottom (14));
            const int knobSize = std::min (col.getWidth() - 4, col.getHeight() - 4);
            const int kx = col.getCentreX() - knobSize / 2;
            const int ky = col.getCentreY() - knobSize / 2;
            knobs[(size_t) i].setBounds (kx, ky, knobSize, knobSize);
        }
    }

    void timerCallback() override
    {
        if (titleLabel.getText (false).toStdString() != track.name)
            titleLabel.setText (track.name, juce::dontSendNotification);

        for (int i = 0; i < ChannelStripParams::kNumAuxSends; ++i)
        {
            auto& lbl = indexLabels[(size_t) i];
            const auto& laneName = sessionRef.auxLane (i).name;
            if (! lbl.isBeingEdited() && lbl.getText (false).toStdString() != laneName)
                lbl.setText (laneName, juce::dontSendNotification);

            // Live value (lane in Read/Touch, setpoint in Off) so the compact
            // popup's text + knob outline match what's actually being sent,
            // not the stale setpoint, during automation / MIDI-driven moves.
            const float dB    = track.strip.liveAuxSendDb[(size_t) i]
                                    .load (std::memory_order_relaxed);
            const bool  isPre = track.strip.auxSendPreFader[(size_t) i]
                                    .load (std::memory_order_relaxed);

            // Mirror the knob to the live value (gated on not-dragging so we
            // don't fight a user gesture) - the label + outline below follow
            // liveAuxSendDb, and the knob must too or text and knob desync
            // during automation / MIDI-driven moves.
            if (! track.strip.auxSendTouched[(size_t) i].load (std::memory_order_acquire))
            {
                const float rawVal = (dB <= ChannelStripParams::kAuxSendMinDb + 0.01f)
                                          ? ChannelStripParams::kAuxSendOffDb : dB;
                // Clamp to the slider's range before comparing - the off
                // sentinel (-100) sits below the slider min (-60), so an
                // unclamped compare never converges and refires setValue every
                // tick while the send is off.
                const float knobVal = (float) jlimit (knobs[(size_t) i].getMinimum(),
                                                            knobs[(size_t) i].getMaximum(),
                                                            (double) rawVal);
                if (std::abs ((float) knobs[(size_t) i].getValue() - knobVal) > 0.05f)
                    knobs[(size_t) i].setValue (knobVal, juce::dontSendNotification);
            }

            const auto txt = duskstudio::auxSendCaption (dB, isPre);
            auto& vl = valueLabels[(size_t) i];
            if (vl.getText (false).toStdString() != txt)
                vl.setText (txt, juce::dontSendNotification);

            // Outline-colour cue mirrors the PRE text - bright amber
            // ring when pre-fader, dim default when post.
            const auto wantOutline = isPre ? juce::Colour (0xffffc060)
                                            : juce::Colour (0xff404048);
            auto& kk = knobs[(size_t) i];
            if (kk.findColour (juce::Slider::rotarySliderOutlineColourId) != wantOutline)
            {
                kk.setColour (juce::Slider::rotarySliderOutlineColourId, wantOutline);
                kk.repaint();
            }
        }
    }

private:
    static constexpr int kTitleRowH   = 16;
    static constexpr int kTitleRowGap = 4;

    Track&   track;
    Session& sessionRef;
    juce::Label titleLabel;
    std::array<juce::Slider, ChannelStripParams::kNumAuxSends> knobs;
    std::array<juce::Label,  ChannelStripParams::kNumAuxSends> indexLabels;
    std::array<juce::Label,  ChannelStripParams::kNumAuxSends> valueLabels;
};
} // namespace

void ChannelStripComponent::openAuxEditorPopup()
{
    if (auxEditorModal.isOpen()) { auxEditorModal.close(); return; }

    closeEqEditor();
    closeCompEditorPopup();

    // AuxSendsCompactPanel sizes itself in its ctor.
    auto panel = std::make_unique<AuxSendsCompactPanel> (track, session);

    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr) topLevel = this;

    auxEditorModal.show (*topLevel, std::move (panel),
                         /*onDismiss*/ {}, /*dismissOnClickOutside*/ true,
                         /*dismissOnEscape*/ true, kEditorDimAlpha);
}

int ChannelStripComponent::groupMasterIndex() const noexcept
{
    const int gid = track.strip.faderGroupId.load (std::memory_order_relaxed);
    if (gid == 0) return -1;
    for (int t = 0; t < Session::kNumTracks; ++t)
        if (session.track (t).strip.faderGroupId.load (std::memory_order_relaxed) == gid)
            return t;
    return -1;
}

void ChannelStripComponent::refreshFaderValueLabel()
{
    if (faderValueLabel.isBeingEdited()) return;
    const double db = faderSlider.getValue();
    faderValueLabel.setText (db <= -89.95 ? juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x9e"))   /* ∞ = -inf dB / fully off */
                                          : juce::String (db, 1),
                             juce::dontSendNotification);
}

void ChannelStripComponent::timerCallback()
{
   #if DUSKSTUDIO_HAS_OOP_PLUGINS && ! JUCE_MAC
   #if JUCE_LINUX
    const bool hasRemoteEditorEmbed = remoteEditorEmbed != nullptr;
   #else
    const bool hasRemoteEditorEmbed = remoteForeignEmbed != nullptr;
   #endif
    if (hasRemoteEditorEmbed && pluginSlot.wasCrashed())
        closePluginEditor();
   #endif

    // Runs shown or hidden: besides the slot button it drops any editor whose
    // instance a clone or undo replaced, and a plug-in editor's own window can
    // stay open while its strip is on another page or behind another stage.
    refreshPluginSlotButton();

    // A device that goes while the popup is open takes its inputs with it.
    if (ioConfigModal.isOpen())
        refreshInputAvailability();

    // A native editor that was covered during peer recreation must stay behind
    // that cover. Reopen only after every modal has gone, and consume the request
    // before attempting so a failed attach cannot retry forever.
    if (nativeEditorReopenPending && EmbeddedModal::activeModalStack().empty())
    {
        nativeEditorReopenPending = false;
        openPluginEditor();
    }

    // MIDI activity LED. Read-and-clear the engine's flag each tick - a
    // continuous stream sets it back to true on the next block, so the LED
    // stays lit while traffic flows and turns off ~33 ms after it stops.
    midiActivityFired = track.midiActivity.exchange (false, std::memory_order_relaxed);

    // Input level meter. Stereo mode also smooths the R channel so the second
    // LED bar can be drawn alongside.
    const int trackMode = track.mode.load (std::memory_order_relaxed);
    const bool stereoMode = trackMode == (int) Track::Mode::Stereo;

    // IN keeps its existing input-meter override in every stage. ARM adds the
    // same pre-fader view only where it is meaningful: an unfrozen audio track
    // in Recording. A retained ARM stays post-fader in Mixing, and MIDI ARM
    // never selects the audio-device meter. Mono output shows the hotter
    // channel so a hard pan doesn't read as silence.
    const bool inputMon = track.inputMonitor.load (std::memory_order_relaxed);
    const bool recordArmed = track.recordArmed.load (std::memory_order_relaxed);
    const bool frozen = track.frozen.load (std::memory_order_relaxed);
    const bool audioTrack = trackMode != (int) Track::Mode::Midi;
    const bool showInput = selectTrackMeterSource ({ inputMon, recordArmed,
                                                     ! mixingMode, audioTrack,
                                                     frozen })
                           == TrackMeterSource::Input;
    const float outL     = track.meterOutLDb.load (std::memory_order_relaxed);
    const float outR     = track.meterOutRDb.load (std::memory_order_relaxed);
    const float lDb = showInput ? track.meterInputDb.load (std::memory_order_relaxed)
                                : (stereoMode ? outL : std::max (outL, outR));
    inputL.step (lDb);
    const float rDb = showInput ? track.meterInputRDb.load (std::memory_order_relaxed) : outR;
    const auto now = std::chrono::steady_clock::now();
    if (lDb >= 0.0f || (stereoMode && rDb >= 0.0f))
        meterClipUntil = now + std::chrono::seconds (1);
    meterClipLit = now < meterClipUntil;
    meterStereo = stereoMode;

    if (stereoMode)
    {
        inputR.step (rDb);
    }
    else
    {
        // Bleed the R channel back to silence when the user flips out of
        // stereo so the dual-bar doesn't ghost-hold its last value.
        inputR.displayed = -100.0f;
        inputR.peak      = -100.0f;
    }

    // The levels above step while the strip is hidden, so its first paint after
    // showing draws them as they are; showing it refreshes the rest at once.
    if (shownInLayout (*this))
        syncShownView();
    else
        forgetPaintedMeter();

    // The automation mode's control lock and Write/Touch capture run whether or
    // not the strip shows: a hidden bank's fader can still be moved by MIDI, a
    // control surface or the lane itself.
    {
        const int amode = track.automationMode.load (std::memory_order_relaxed);
        applyAutoMode (amode);
        const bool isWrite = amode == (int) AutomationMode::Write;
        const bool isTouch = amode == (int) AutomationMode::Touch;
        const bool playing = engine.getTransport().isPlaying();
        const auto& sp = track.strip;
        recordAutomation (AutomationParam::FaderDb,
                          playing && (isWrite || (isTouch && sp.faderTouched.load (std::memory_order_relaxed))),
                          sp.faderDb.load (std::memory_order_relaxed));
        recordAutomation (AutomationParam::Pan,
                          playing && (isWrite || (isTouch && sp.panTouched.load (std::memory_order_relaxed))),
                          sp.pan.load (std::memory_order_relaxed));
        // Mute and solo are discrete, so they record in WRITE only.
        recordAutomation (AutomationParam::Mute, playing && isWrite,
                          sp.mute.load (std::memory_order_relaxed) ? 1.0f : 0.0f);
        recordAutomation (AutomationParam::Solo, playing && isWrite,
                          sp.solo.load (std::memory_order_relaxed) ? 1.0f : 0.0f);
        for (int i = 0; i < ChannelStripParams::kNumAuxSends; ++i)
            recordAutomation ((AutomationParam) ((int) AutomationParam::AuxSend1 + i),
                              playing && (isWrite || (isTouch && sp.auxSendTouched[(size_t) i].load (std::memory_order_relaxed))),
                              sp.auxSendDb[(size_t) i].load (std::memory_order_relaxed));
    }
    if (faderTextEditEnding && ! faderValueLabel.isBeingEdited())
    {
        faderTextEditEnding = false;
        faderSlider.onDragEnd();
        refreshFaderValueLabel();
    }
}

void ChannelStripComponent::syncShownView()
{
    if (compMeter != nullptr)
        compMeter->showStateChanged();

    // An import that switches the track, its undo and redo, and a session load
    // all store the mode without going through the selector. Measured against
    // the mode last shown, not the selector, which holds a pick of the user's
    // until its asynchronous change notice stores it.
    if (const int liveMode = jlimit (0, 2, track.mode.load (std::memory_order_relaxed));
        liveMode != shownTrackMode)
        showTrackMode (liveMode);

    // PRINT<->FREEZE flips on an audio track the moment a recording lands (or its
    // last region is deleted). Idempotent + cheap (setButtonText/Colour are
    // no-ops when unchanged), so polling here avoids a cross-component signal.
    refreshPrintButtonForMode();

    // Fader-group chip: relayout + repaint only when this strip's group, or
    // its master status, actually changes - the group can be edited from
    // another strip's context menu, so polling here keeps every strip's chip
    // (and which member is master) consistent without a cross-strip signal.
    {
        const int gid = track.strip.faderGroupId.load (std::memory_order_relaxed);
        const bool isMaster = (gid != 0 && groupMasterIndex() == trackIndex);
        if (gid != lastGroupId || isMaster != lastGroupMaster)
        {
            lastGroupId     = gid;
            lastGroupMaster = isMaster;
            resized();
            repaint();
        }
    }

    // Sync nameLabel with track.name when something external rewrites it
    // (e.g. an audio import auto-renames the track to the file's basename).
    // Skip while the user is mid-edit so their typed text isn't stomped.
    if (! nameLabel.isBeingEdited()
        && nameLabel.getText (false).toStdString() != track.name)
        nameLabel.setText (track.name, juce::dontSendNotification);

    if (lastTrackColour != track.colour)
    {
        lastTrackColour = track.colour;
        repaint();
    }

    // Aux send name sync - when another strip (or the AuxLaneComponent
    // header) renames an aux lane, every strip's matching label must
    // update so the rename reads as global.
    for (int i = 0; i < ChannelStripParams::kNumAuxSends; ++i)
    {
        auto& lbl = auxIndexLabels[(size_t) i];
        const auto& laneName = session.auxLane (i).name;
        if (! lbl.isBeingEdited() && lbl.getText (false).toStdString() != laneName)
            lbl.setText (laneName, juce::dontSendNotification);
    }

    if (midiActivityLed.lit != midiActivityFired)
    {
        midiActivityLed.lit = midiActivityFired;
        midiActivityLed.repaint();
    }

    // The knob-visibility filter fires only when compMode changed since the
    // last apply (catches session-load + MIDI-binding mode swaps that bypass
    // the popup-menu callback).
    {
        const int liveMode = jlimit (0, 2,
            track.strip.compMode.load (std::memory_order_relaxed));
        if (liveMode != lastAppliedCompMode)
        {
            lastAppliedCompMode = liveMode;
            refreshCompKnobVisibility();
            resized();   // re-layout so the new mode's knobs land in
                          // their cells instead of the prior mode's
                          // stale positions.
            repaint (compArea);
        }
    }
    // Sync the inline COMP and filter knobs with their underlying atoms so
    // writes from the meter-strip threshold drag, the popout editors, MIDI
    // or a control surface reflect here without the user having to reload.
    // Skip a knob the user is actively dragging - otherwise their drag would
    // snap back to the stored value mid-motion.
    {
        auto syncKnob = [] (juce::Slider& k, float target)
        {
            if (k.isMouseButtonDown()) return;
            if (std::abs ((float) k.getValue() - target) < 1.0e-4f) return;
            k.setValue (target, juce::dontSendNotification);
        };
        const auto& sp = track.strip;
        syncCompControls();
        syncKnob (hpfKnob,         sp.hpfFreq.load         (std::memory_order_relaxed));
        syncKnob (lpfKnob,         sp.lpfFreq.load         (std::memory_order_relaxed));
        for (size_t i = 0; i < eqRows.size(); ++i)
        {
            const auto& spec = bandSpecs()[i];
            auto& row = eqRows[i];
            if (row.gain != nullptr) syncKnob (*row.gain, spec.gainPtr (track.strip)->load (std::memory_order_relaxed));
            if (row.q != nullptr)    syncKnob (*row.q,    spec.qPtr (track.strip)->load (std::memory_order_relaxed));
            if (row.freq != nullptr) syncKnob (*row.freq, track.strip.eqFreq (spec.freq).load (std::memory_order_relaxed));
        }
    }

    // Detect bus-colour edits made via the aux strip's right-click menu and
    // re-skin the bus assignment buttons accordingly. Polling at 30 Hz is
    // negligible (16 strips × 4 buses).
    for (int i = 0; i < ChannelStripParams::kNumBuses; ++i)
    {
        const juce::Colour current (session.bus (i).colour);
        if (current.getARGB() != lastBusColours[(size_t) i])
        {
            lastBusColours[(size_t) i] = current.getARGB();
            if (auto& btn = busButtons[(size_t) i])
            {
                btn->setColour (juce::TextButton::buttonOnColourId, current);
                btn->setColour (juce::TextButton::textColourOffId,  current.brighter (0.15f));
                btn->repaint();
            }
        }
    }

    refreshShownView();

    // Motor-fader / motor-pan animation: when the audio engine is feeding
    // a live atom from the lane (Read, or Touch when not grabbed), mirror
    // it into the slider/knob visually. Gate on a small delta to avoid
    // setValue churn every tick when manual mode just mirrors the user's
    // setpoint. While the user is grabbing in Touch mode, their gesture
    // IS the value source, so we don't fight it.
    const int amode = track.automationMode.load (std::memory_order_relaxed);

    // Fader animate. Animate whenever liveFaderDb diverges from what we've
    // drawn AND the user isn't dragging - this covers automation Read/Touch
    // AS WELL AS external sources that mutate faderDb directly (MIDI Learn
    // bindings, MCU faders, future remote controls). Gating on
    // `isRead || isTouch` previously meant a CC-bound fader could move the
    // audio but leave the on-screen slider frozen in Off mode.
    {
        const float live    = track.strip.liveFaderDb.load (std::memory_order_relaxed);
        const bool  touched = track.strip.faderTouched.load (std::memory_order_relaxed);
        if (! touched && std::abs (live - displayedLiveFaderDb) > 0.05f)
        {
            displayedLiveFaderDb = live;
            faderSlider.setValue (live, juce::dontSendNotification);
            // dontSendNotification skips onValueChange, which is what
            // refreshes the standalone dB readout - do it explicitly so an
            // external fader move (MIDI binding / MCU / automation) updates
            // the value shown under the fader, not just the cap position.
            refreshFaderValueLabel();
        }
        else if (touched)
        {
            displayedLiveFaderDb = live;
        }
    }

    // Pan animate. Same shape as fader; threshold is in pan units (-1..+1),
    // so 0.005 = 0.25 % of the knob's travel, well below visible.
    {
        const float live    = track.strip.livePan.load (std::memory_order_relaxed);
        const bool  touched = track.strip.panTouched.load (std::memory_order_relaxed);
        if (! touched && std::abs (live - displayedLivePan) > 0.005f)
        {
            displayedLivePan = live;
            panKnob.setValue (live, juce::dontSendNotification);
        }
        else if (touched)
        {
            displayedLivePan = live;
        }
    }

    // Mute / Solo - discrete params. In Off / Write modes the button
    // is authoritative - read the manual atom so we don't race
    // against the audio thread's 1-block-stale liveSolo / liveMute
    // (which used to re-light the button right after the user
    // clicked, making solo / mute look "stuck"). Only Read / Touch
    // need the live atom because there the audio engine drives the
    // value from the automation lane.
    const bool laneDrivesMuteSolo =
           amode == (int) AutomationMode::Read
        || amode == (int) AutomationMode::Touch;
    {
        const bool effective = laneDrivesMuteSolo
            ? track.strip.liveMute.load (std::memory_order_relaxed)
            : track.strip.mute    .load (std::memory_order_relaxed);
        if (muteButton.getToggleState() != effective)
            muteButton.setToggleState (effective, juce::dontSendNotification);
    }
    {
        const bool effective = laneDrivesMuteSolo
            ? track.strip.liveSolo.load (std::memory_order_relaxed)
            : track.strip.solo    .load (std::memory_order_relaxed);
        if (soloButton.getToggleState() != effective)
            soloButton.setToggleState (effective, juce::dontSendNotification);
    }
    // ARM has no Live atom (no automation lane) - read recordArmed
    // directly. Needed so a MIDI-bound arm toggle reflects on screen.
    {
        const bool armed = track.recordArmed.load (std::memory_order_relaxed);
        if (armButton.getToggleState() != armed)
            armButton.setToggleState (armed, juce::dontSendNotification);
    }

    // Aux sends - animate in lockstep with fader / pan.
    // Threshold 0.1 dB on a -60..+6 dB knob (~0.15 % of travel).
    // Knob is null when the strip isn't in mixing mode (visible).
    // Same touched-only gate as fader/pan so MIDI-bound sends move
    // the on-screen knob regardless of automation mode.
    for (int i = 0; i < ChannelStripParams::kNumAuxSends; ++i)
    {
        const float live    = track.strip.liveAuxSendDb[(size_t) i].load (std::memory_order_relaxed);
        const bool  touched = track.strip.auxSendTouched[(size_t) i].load (std::memory_order_relaxed);
        if (! touched && std::abs (live - displayedLiveAuxSendDb[(size_t) i]) > 0.1f)
        {
            displayedLiveAuxSendDb[(size_t) i] = live;
            if (auto* knob = auxKnobs[(size_t) i].get())
                knob->setValue (live, juce::dontSendNotification);
            refreshAuxSendLabel (i);   // keep the dB text in step with the live knob
        }
        else if (touched)
        {
            displayedLiveAuxSendDb[(size_t) i] = live;
        }

        // External pre/post flips (TrackAuxSendPrePost MIDI binding,
        // undo, session reload) update the atom without touching the
        // UI - poll it here so the " PRE" label suffix + amber
        // outline ring stay in sync without needing a strip rebuild.
        const bool curPre = track.strip.auxSendPreFader[(size_t) i]
                                  .load (std::memory_order_relaxed);
        if (curPre != displayedAuxPreFader[(size_t) i])
        {
            displayedAuxPreFader[(size_t) i] = curPre;
            refreshAuxSendLabel (i);
        }
    }
}

void ChannelStripComponent::recordAutomation (AutomationParam param, bool recording, float value)
{
    auto& recorder = passRecorders[(size_t) param];
    auto& lane = track.automationLanes[(size_t) param];
    if (recording)
    {
        const auto position = engine.getTransport().getAutomationPosition();
        const bool touch = track.automationMode.load (std::memory_order_relaxed) == (int) AutomationMode::Touch;
        recorder.record (lane, position.samples, value,
                         session.tempoBpm.load (std::memory_order_relaxed),
                         position.locateSerial,
                         touch ? (std::int64_t) (engine.getCurrentSampleRate()
                                                 * AutomationPassRecorder::kTouchReturnSeconds)
                               : 0);
    }
    else
    {
        recorder.finish (lane);
    }
}

void ChannelStripComponent::showAutoModeMenu()
{
    const int cur = track.automationMode.load (std::memory_order_relaxed);
    juce::PopupMenu menu;
    menu.addItem (1, "Off",   true, cur == (int) AutomationMode::Off);
    menu.addItem (2, "Read",  true, cur == (int) AutomationMode::Read);
    menu.addItem (3, "Write", true, cur == (int) AutomationMode::Write);
    menu.addItem (4, "Touch", true, cur == (int) AutomationMode::Touch);
    showContextMenu (menu, autoModeButton,
        [safeThis = juce::Component::SafePointer<ChannelStripComponent> (this)]
        (int chosen)
        {
            auto* self = safeThis.getComponent();
            if (self == nullptr || chosen < 1 || chosen > 4) return;
            const AutomationMode picked[] = {
                AutomationMode::Off, AutomationMode::Read,
                AutomationMode::Write, AutomationMode::Touch
            };
            self->setAutoMode (picked[chosen - 1]);
        });
}

void ChannelStripComponent::setAutoMode (AutomationMode mode)
{
    // A pass this mode change ends is spliced on the next timer tick.
    track.automationMode.store ((int) mode, std::memory_order_release);
    applyAutoMode ((int) mode);
}

void ChannelStripComponent::applyAutoMode (int mode)
{
    // READ plays the lanes, so the controls they drive are locked; the other
    // modes leave them to the user. Every tick, so a send knob built later
    // picks the lock up too.
    const bool interactive = mode != (int) AutomationMode::Read;
    faderSlider.setEnabled (interactive);
    if (! interactive && faderValueLabel.isBeingEdited()) faderValueLabel.hideEditor (true);
    faderValueLabel.setEnabled (interactive);
    panKnob    .setEnabled (interactive);
    muteButton .setEnabled (interactive);
    soloButton .setEnabled (interactive);
    for (auto& knob : auxKnobs)
        if (knob != nullptr) knob->setEnabled (interactive);

    if (mode == appliedAutoMode) return;
    appliedAutoMode = mode;
    refreshAutoModeButton();
}

void ChannelStripComponent::refreshAutoModeButton()
{
    const int m = track.automationMode.load (std::memory_order_relaxed);
    const char* label = "OFF";
    // Off state has no fill - reads as a plain text label so the bottom
    // of the strip doesn't get crowded with a boxed "OFF" pill. Armed
    // modes keep their semantic colours (green/red/amber) since the
    // fill IS the indicator that automation is live.
    juce::Colour bg = juce::Colours::transparentBlack;
    juce::Colour fg (0xff707074);
    switch (m)
    {
        case (int) AutomationMode::Read:
            label = "READ";
            bg = juce::Colour (0xff20603a);   // muted green
            fg = juce::Colour (0xffd0e8d0);
            break;
        case (int) AutomationMode::Write:
            label = "WRITE";
            bg = juce::Colour (0xff803020);   // muted red - 3c-ii
            fg = juce::Colour (0xfff0d0c8);
            break;
        case (int) AutomationMode::Touch:
            label = "TOUCH";
            bg = juce::Colour (0xff806020);   // muted amber - 3c-ii
            fg = juce::Colour (0xfff0e0c0);
            break;
        case (int) AutomationMode::Off:
        default: break;
    }
    autoModeButton.setButtonText (label);
    autoModeButton.setColour (juce::TextButton::buttonColourId, bg);
    autoModeButton.setColour (juce::TextButton::textColourOffId, fg);
}

void ChannelStripComponent::mouseDown (const juce::MouseEvent& e)
{
    // Any click on the strip (background pixels - children consume their
    // own mouse first) puts the focus on this track so keyboard shortcuts
    // (A / S / X) target it. Fires on left AND right clicks because the
    // user reasonably expects the right-click colour-menu to ALSO have
    // selected the track.
    if (onTrackFocusRequested) onTrackFocusRequested (trackIndex);

    if (e.eventComponent == this && e.mods.isLeftButtonDown() && ! e.mods.isPopupMenu()
        && eqBandArea.contains (e.getPosition()))
    {
        for (std::size_t i = 0; i < eqRows.size(); ++i)
        {
            if (compactMode && eqRows[i].rowLabel.getBounds().contains (e.getPosition()))
            {
                selectEqBand (i);
                return;
            }
            if (eqShapeCells[i].contains (e.getPosition()))
            {
                toggleEqShape (i == 0);
                return;
            }
        }
    }

    if (e.eventComponent == this && timelineExpanded && eqBandArea.isEmpty()
        && eqGraphArea.contains (e.getPosition()))
    {
        if (e.mods.isPopupMenu())
            showEqSectionMenu();
        else if (e.mods.isLeftButtonDown())
            openEqEditorPopup();
        return;
    }

    // Right-click on a specific child surface routes to the MIDI Learn
    // menu for that target. The route is gated on eventComponent so a
    // hit on the strip background still falls through to the colour menu.
    if (e.mods.isPopupMenu())
    {
        if (e.eventComponent == &faderSlider)
        {
            midilearn::showLearnMenu (faderSlider, session,
                                        MidiBindingTarget::TrackFader, trackIndex);
            return;
        }
        if (e.eventComponent == &muteButton)
        {
            midilearn::showLearnMenu (muteButton, session,
                                        MidiBindingTarget::TrackMute, trackIndex);
            return;
        }
        if (e.eventComponent == &soloButton)
        {
            midilearn::showLearnMenu (soloButton, session,
                                        MidiBindingTarget::TrackSolo, trackIndex);
            return;
        }
        if (e.eventComponent == &armButton)
        {
            midilearn::showLearnMenu (armButton, session,
                                        MidiBindingTarget::TrackArm, trackIndex);
            return;
        }
        // Right-click on any aux knob -> custom popup combining the
        // PRE/POST toggle with the existing MIDI Learn entries. Two
        // distinct Learn entries: one for the send LEVEL (TrackAux
        // Send) and one for the pre/post TOGGLE (TrackAuxSendPrePost),
        // so a user can map a knob to the level AND a footswitch to
        // the pre/post flip on the same aux.
        for (int i = 0; i < (int) auxKnobs.size(); ++i)
        {
            if (auxKnobs[(size_t) i] != nullptr
                && e.eventComponent == auxKnobs[(size_t) i].get())
            {
                const int packed = packTrackAux (trackIndex, i);
                const bool isPre = track.strip.auxSendPreFader[(size_t) i]
                                       .load (std::memory_order_relaxed);

                // SafePointer captures: the menu's item lambdas can fire
                // after the strip is destroyed (e.g. mode flip rebuilds
                // ConsoleView with the popup still open). Capture a
                // SafePointer<ChannelStripComponent> instead of raw
                // `this` so each lambda no-ops cleanly if the strip is
                // gone - without these guards the lambdas would
                // dereference `track`, `session`, `auxKnobs`, etc. on
                // freed memory.
                juce::Component::SafePointer<ChannelStripComponent> safeThis (this);
                juce::Component::SafePointer<juce::Slider> safeKnob (auxKnobs[(size_t) i].get());

                juce::PopupMenu m;
                m.addSectionHeader ("Track " + juce::String (trackIndex + 1)
                                       + " AUX " + juce::String (i + 1) + " send");

                // The toggle: shows the CURRENT state in the label so
                // the user knows what clicking will do.
                const juce::String toggleLabel = isPre ? "Switch to POST-fader"
                                                       : "Switch to PRE-fader";
                m.addItem (toggleLabel, [safeThis, i]
                {
                    auto* self = safeThis.getComponent();
                    if (self == nullptr) return;
                    auto& a = self->track.strip.auxSendPreFader[(size_t) i];
                    const bool nowPre = ! a.load (std::memory_order_relaxed);
                    a.store (nowPre, std::memory_order_relaxed);
                    self->refreshAuxSendLabel (i);
                });

                m.addItem ("Reset to off", [safeKnob]
                {
                    if (auto* k = safeKnob.getComponent())
                        k->setValue (ChannelStripParams::kAuxSendOffDb,
                                      juce::sendNotificationSync);
                });

                m.addSeparator();

                m.addItem ("MIDI Learn level...", [safeThis, safeKnob, packed]
                {
                    auto* self = safeThis.getComponent();
                    auto* k    = safeKnob.getComponent();
                    if (self == nullptr || k == nullptr) return;
                    midilearn::showLearnMenu (*k, self->session,
                                                 MidiBindingTarget::TrackAuxSend,
                                                 packed);
                });
                m.addItem ("MIDI Learn pre/post...", [safeThis, safeKnob, packed]
                {
                    auto* self = safeThis.getComponent();
                    auto* k    = safeKnob.getComponent();
                    if (self == nullptr || k == nullptr) return;
                    midilearn::showLearnMenu (*k, self->session,
                                                 MidiBindingTarget::TrackAuxSendPrePost,
                                                 packed);
                });

                duskstudio::showContextMenu (m, *auxKnobs[(size_t) i]);
                return;
            }
        }
        if (e.eventComponent == &hpfKnob)
        {
            midilearn::showLearnMenu (hpfKnob, session,
                                        MidiBindingTarget::TrackHpfFreq, trackIndex);
            return;
        }
        for (int i = 0; i < (int) eqRows.size(); ++i)
        {
            auto& row = eqRows[(size_t) i];
            // Rows run HF to LF down the strip; bindings number bands from LF.
            const int band = (int) eqRows.size() - 1 - i;
            if (row.gain != nullptr && e.eventComponent == row.gain.get())
            {
                midilearn::showLearnMenu (*row.gain, session,
                                            MidiBindingTarget::TrackEqGain,
                                            packTrackEqBand (trackIndex, band));
                return;
            }
            if (row.freq != nullptr && e.eventComponent == row.freq.get())
            {
                midilearn::showLearnMenu (*row.freq, session,
                                            MidiBindingTarget::TrackEqFreq,
                                            packTrackEqBand (trackIndex, band));
                return;
            }
            if (row.q != nullptr && e.eventComponent == row.q.get())
            {
                midilearn::showLearnMenu (*row.q, session,
                                            MidiBindingTarget::TrackEqQ,
                                            packTrackEqBand (trackIndex, band));
                return;
            }
        }
        // Comp threshold/makeup: each per-mode control routes to the LOGICAL
        // target so the binding survives mode swaps (the audio thread reads
        // compMode and moves the parameter that mode plays for the role).
        if (compMeter != nullptr && e.eventComponent == compMeter.get())
        {
            midilearn::showLearnMenu (*compMeter, session,
                                        MidiBindingTarget::TrackCompThresh, trackIndex);
            return;
        }
        if (compModeButton != nullptr)
            if (auto* primary = compModeButton->compressorPrimary (
                    kChannelCompFaces[(size_t) comp::compModeOf (track.strip)]);
                primary != nullptr && e.eventComponent == &primary->knob)
            {
                midilearn::showLearnMenu (primary->knob, session,
                                        MidiBindingTarget::TrackCompThresh, trackIndex);
                return;
            }
        if (e.eventComponent == &optoGainKnob
            || e.eventComponent == &fetOutputKnob
            || e.eventComponent == &vcaOutputKnob)
        {
            auto& src = (e.eventComponent == &optoGainKnob)
                            ? optoGainKnob
                            : (e.eventComponent == &fetOutputKnob ? fetOutputKnob
                                                                    : vcaOutputKnob);
            midilearn::showLearnMenu (src, session,
                                        MidiBindingTarget::TrackCompMakeup, trackIndex);
            return;
        }
    }

    // Right-click anywhere on the strip body opens the colour menu. Children
    // (sliders, buttons, labels) consume their own mouse events first, so this
    // only fires on background pixels - exactly the affordance we want.
    if (e.mods.isPopupMenu())
        showColourMenu();
    else
        Component::mouseDown (e);
}

void ChannelStripComponent::applyTrackColour (std::uint32_t c)
{
    if (track.colour == c) return;
    const auto oldColour = track.colour;
    auto& um = engine.getUndoManager();
    um.beginNewTransaction ("Track colour");
    um.perform (new ParamEditAction (
        [&s = session, idx = trackIndex, c]         { s.track (idx).colour = c; },
        [&s = session, idx = trackIndex, oldColour] { s.track (idx).colour = oldColour; }));
    repaint();
}

void ChannelStripComponent::showColourMenu()
{
    const std::pair<const char*, std::uint32_t> presets[] = {
        { "Red",        fourKColors::kHfRed     },
        { "Orange",     fourKColors::kHmOrange  },
        { "Amber",      fourKColors::kLmAmber   },
        { "Green",      fourKColors::kLfGreen   },
        { "Cyan",       fourKColors::kPanCyan   },
        { "Blue",       fourKColors::kHpfBlue   },
        { "Purple",     fourKColors::kSendPurple},
        { "Tan",        fourKColors::kMasterTan },
    };

    juce::PopupMenu menu;
    menu.addSectionHeader ("Track colour");
    for (size_t i = 0; i < std::size (presets); ++i)
    {
        juce::PopupMenu::Item item;
        item.itemID = (int) (i + 1);
        item.text = presets[i].first;
        item.colour = juce::Colour (presets[i].second);
        menu.addItem (item);
    }
    menu.addSeparator();
    menu.addItem (1001, "Rename track...");

    // Insert slot menu items, only meaningful when the slot is occupied
    // (plugin, native, or hardware). Replace/Remove live here (rather than
    // on the slot button itself) so the slot button's primary click stays
    // as a toggle for the editor.
    if (insertSlotOccupied())
    {
        menu.addSeparator();
        menu.addItem (1010, "Replace insert...");
        menu.addItem (1011, "Remove insert");
        if (pluginSlot.wasCrashed())
            menu.addItem (1012, "Re-enable plugin (crashed)");
        else if (pluginSlot.wasAutoBypassed())
            menu.addItem (1012, "Re-enable plugin (auto-bypassed)");
    }

    // Clone-to submenu. IDs 2000 + dest-index target the destination
    // track. The action class CAPTURES the dest's prior state at first
    // perform() so the user gets clean undo even when overwriting a
    // populated track.
    menu.addSeparator();
    juce::PopupMenu cloneMenu;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        if (t == trackIndex) continue;
        const auto& destTrack = session.track (t);
        const auto label = std::to_string (t + 1) + ": " + destTrack.name;
        cloneMenu.addItem (2000 + t, label);
    }
    menu.addSubMenu ("Clone to track...", cloneMenu);

    // Fader group submenu. 8 group slots is plenty for a 16-channel
    // console (max parallel groups in practice is 4-5: drums, guitars,
    // synths, vocals, BG). IDs 2100 + group-id; 2100 = ungrouped.
    juce::PopupMenu groupMenu;
    const int currentGroup = track.strip.faderGroupId.load (std::memory_order_relaxed);
    groupMenu.addItem (2100, "None", true, currentGroup == 0);
    for (int g = 1; g <= 8; ++g)
        groupMenu.addItem (2100 + g, "Group " + juce::String (g),
                            true, currentGroup == g);
    menu.addSubMenu ("Fader group...", groupMenu);

    juce::Component::SafePointer<ChannelStripComponent> safe (this);
    // Copy the presets into a std::vector so the async callback owns its own
    // copy (the local C-array on the stack is gone by the time the menu fires).
    std::vector<std::pair<juce::String, std::uint32_t>> presetCopy;
    presetCopy.reserve (std::size (presets));
    for (auto& p : presets) presetCopy.emplace_back (juce::String (p.first), p.second);

    showContextMenu (menu, *this,
        [safe, presetCopy] (int result)
        {
            if (result <= 0) return;
            auto* self = safe.getComponent();
            if (self == nullptr) return;
            if (result == 1001)
            {
                // DuskContextMenu closes its EmbeddedModal before invoking this
                // callback. close() has already queued a deferred focus restore;
                // opening the Label editor synchronously lets that restore steal
                // focus on the next tick and the label immediately dismisses the editor.
                // Queue this after the restore so Rename track stays open.
                dusk::callAsync ([safe]
                {
                    if (auto* strip = safe.getComponent())
                        strip->nameLabel.showEditor();
                });
                return;
            }
            if (result == 1010) { self->openPluginPicker(); return; }
            if (result == 1011)
            {
                const bool hw = self->engine.getChannelStrip (self->trackIndex)
                                    .insertMode.load (std::memory_order_acquire)
                                        == ChannelStrip::kInsertHardware;
                if (hw) self->removeHardwareInsert();
                else    self->unloadPluginSlot();
                return;
            }
            if (result == 1012) { self->pluginSlot.clearAutoBypass(); return; }
            if (result >= 2000 && result < 2000 + Session::kNumTracks)
            {
                const int dest = result - 2000;
                const auto refusal = CloneTrackAction::refusalFor (self->session, self->engine,
                                                                   self->trackIndex, dest);
                if (refusal != CloneTrackAction::Refusal::None)
                {
                    auto* topLevel = self->getTopLevelComponent();
                    showDuskAlert (topLevel != nullptr ? *topLevel : *self, "Can't clone track",
                                   refusal == CloneTrackAction::Refusal::Frozen
                                       ? "Unfreeze the track, then clone it again. A frozen track can't be cloned or cloned onto."
                                       : "Stop playback, then clone the track again.");
                    return;
                }
                auto& um = self->engine.getUndoManager();
                um.beginNewTransaction ("Clone track");
                um.perform (new CloneTrackAction (self->session, self->engine,
                                                    self->trackIndex, dest));
                return;
            }
            if (result >= 2100 && result <= 2108)
            {
                const int gid = result - 2100;   // 0 = ungrouped, 1..8
                self->track.strip.faderGroupId.store (gid, std::memory_order_relaxed);
                self->resized();   // reserve / release the group-chip slot now
                self->repaint();
                return;
            }
            const int idx = result - 1;
            if (idx >= 0 && idx < (int) presetCopy.size())
                self->applyTrackColour (presetCopy[(size_t) idx].second);
        });
}

void ChannelStripComponent::onInputSelectorChanged()
{
    const int id = inputSelector.getSelectedId();
    int src = -2;  // follow track index
    if      (id == 1)            src = -2;
    else if (id == 2)            src = -1;
    else if (id >= 100)          src = id - 100;
    track.inputSource.store (src, std::memory_order_relaxed);
    refreshInputAvailability();
    refreshIoConfigButton();
}

void ChannelStripComponent::onTrackModeChanged()
{
    // ComboBox IDs: 1 = Mono, 2 = Stereo, 3 = MIDI. Stored as int on the
    // Track so the audio thread can read it lock-free.
    const int id = modeSelector.getSelectedId();
    const int mode = jlimit (0, 2, id - 1);  // 0..2 = Track::Mode

    const int currentMode = track.mode.load (std::memory_order_relaxed);
    if (engine.getTransport().isRecording() && mode != currentMode)
    {
        showTrackMode (currentMode);
        showDuskAlert (*this, "Recording in progress",
                        "Stop recording before changing this track's mode.");
        return;
    }

    // A frozen track is locked to its current mode - its baked WAV + bypassed
    // DSP assume it. Block ANY change (restoring the selector to the track's
    // real mode) until the user unfreezes. Audio tracks freeze too now, so this
    // must restore Mono/Stereo, not hardcode MIDI.
    if (track.frozen.load (std::memory_order_relaxed) && mode != currentMode)
    {
        showTrackMode (currentMode);
        showDuskAlert (*this, "Track is frozen",
                        "Unfreeze this track before changing its mode.");
        return;
    }

    // Auto-unload a mode-mismatched plugin: the picker filter prevents
    // loading the wrong type in the first place, but flipping a track's
    // mode after-the-fact bypasses that gate and would leave the strip
    // with a plugin that's silent (effect on a MIDI strip ignores MIDI
    // and processes silence; instrument on an audio strip ignores audio
    // input). Unloading here keeps the rule consistent and avoids the
    // confusing-silence trap. Editor goes with the slot via
    // unloadPluginSlot, which closes the modal first.
    if (pluginSlot.isLoaded())
    {
        const bool willBeMidi   = (mode == (int) Track::Mode::Midi);
        const bool isInstrument = pluginSlot.isLoadedPluginInstrument();
        if (willBeMidi != isInstrument)
            unloadPluginSlot();
    }
    else if (engine.getChannelStrip (trackIndex).isNativeClapLoaded()
              || engine.getChannelStrip (trackIndex).isNativeLv2Loaded()
              || engine.getChannelStrip (trackIndex).isNativeVst3Loaded()
              || engine.getChannelStrip (trackIndex).isNativeAuLoaded()
              || engine.getChannelStrip (trackIndex).isNativeMultisampleLoaded()
              || engine.getChannelStrip (trackIndex).isBuiltinLoaded())
    {
        // Same mode/kind matching as the JUCE slot above: a native EFFECT can't
        // ride a MIDI strip, a native INSTRUMENT can't ride an audio strip.
        const bool willBeMidi   = (mode == (int) Track::Mode::Midi);
        const bool isInstrument = engine.getChannelStrip (trackIndex).insertIsNativeInstrument();
        if (willBeMidi != isInstrument)
            unloadPluginSlot();
    }

    track.mode.store (mode, std::memory_order_relaxed);
    showTrackMode (mode);
}

void ChannelStripComponent::showTrackMode (int mode)
{
    shownTrackMode = mode;
    // The meter column is laid out for the new mode below, so its bars switch
    // with it rather than on the next tick.
    meterStereo = mode == (int) Track::Mode::Stereo;
    modeSelector.setSelectedId (mode + 1, juce::dontSendNotification);
    refreshInputSelectorVisibility();
    refreshPluginSlotButton();
    refreshIoConfigButton();
    refreshPrintButtonForMode();
    // If the I/O popup is open it needs to grow / shrink (rows differ per mode:
    // 2 mono, 3 stereo, 4 MIDI), then re-centre - EmbeddedModal centres only at
    // show() time, so a plain setSize would leave the resized panel anchored
    // off-centre with its extra rows clipped. resized() runs after setSize so
    // the inner layout tracks the new mode even when the height is unchanged.
    if (ioConfigModal.isOpen())
    {
        if (auto* body = ioConfigModal.getBody())
        {
            body->setSize (kIoPopupW, ioConfigBodyHeight (mode));
            body->resized();
            ioConfigModal.recenterBody();
        }
    }
    // Resize so the layout reflects the new mode (extra dropdown for stereo,
    // hidden audio dropdown for MIDI).
    resized();
    repaint();
}

void ChannelStripComponent::MidiActivityLed::paint (juce::Graphics& g)
{
    auto area = getLocalBounds().toFloat().reduced (1.5f);
    if (area.isEmpty()) return;
    // Rim + body. Lit = bright green; dim = dark green so the LED is always
    // visible (the user knows the LED exists even when no MIDI is flowing).
    const juce::Colour rim  (0xff202024);
    const juce::Colour off  (0xff2a4a30);
    const juce::Colour onG  (0xff7afb8a);
    g.setColour (rim);
    g.drawEllipse (area, 1.0f);
    g.setColour (lit ? onG : off);
    g.fillEllipse (area.reduced (1.5f));
}

void ChannelStripComponent::refreshInputSelectorVisibility()
{
    const int mode = jlimit (0, 2, track.mode.load (std::memory_order_relaxed));
    const bool isMono   = (mode == 0);
    const bool isStereo = (mode == 1);
    const bool isMidi   = (mode == 2);

    // Tracking-stage selectors hide entirely when the strip is in
    // Mixing mode - without this gate, post-setMixingMode calls (track
    // mode change, plugin load triggering a re-layout) flip them back
    // on and leave stale rows above the EQ on MIDI / stereo strips.
    const bool trackingVisible = ! mixingMode;
    inputSelector      .setVisible (trackingVisible && (isMono || isStereo));
    inputSelectorR     .setVisible (trackingVisible && isStereo);
    midiInputSelector  .setVisible (trackingVisible && isMidi);
    midiChannelSelector.setVisible (trackingVisible && isMidi);
    midiActivityLed    .setVisible (trackingVisible && isMidi);
    midiOutputSelector .setVisible (trackingVisible && isMidi);
}

void ChannelStripComponent::onHpfKnobChanged()
{
    track.strip.moveEqFreq (ChannelStripParams::EqFreq::Hpf, (float) hpfKnob.getValue());
    refreshEqSwitches();
}

void ChannelStripComponent::onLpfKnobChanged()
{
    track.strip.moveEqFreq (ChannelStripParams::EqFreq::Lpf, (float) lpfKnob.getValue());
    refreshEqSwitches();
}

bool ChannelStripComponent::sampleFilter (ShownFilter& shown, const std::atomic<bool>& enabled,
                                          const std::atomic<float>& held)
{
    const bool on = enabled.load (std::memory_order_relaxed);
    const float hz = held.load (std::memory_order_relaxed);
    if (! shown.key.changed (on ? hz : -1.0f, 0.0f)) return false;
    shown.enabled = on;
    shown.held = hz;
    return true;
}

int ChannelStripComponent::eqShape (bool high) const
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    if (track.strip.eqMode() == EqMode::Digital)
        return channelDigitalControls::shape (track.strip, high ? 6 : 1);
   #endif
    return (high ? track.strip.eqHfBell : track.strip.eqLfBell).load (std::memory_order_relaxed) ? 1 : 0;
}

void ChannelStripComponent::toggleEqShape (bool high)
{
    const bool bell = eqShape (high) == 0;
   #if DUSKSTUDIO_HAS_DUSK_DSP
    imgui::channelEqDaf::edit (track.strip, high ? kParamBritishHfBell : kParamBritishLfBell, bell ? 1.f : 0.f);
   #else
    (high ? track.strip.eqHfBell : track.strip.eqLfBell).store (bell, std::memory_order_relaxed);
    track.strip.eqEnabled.store (true, std::memory_order_release);
   #endif
    refreshEqSwitches();
    refreshEqGraph();
    eqHeaderBtn->refresh();
}

void ChannelStripComponent::selectEqBand (std::size_t band)
{
    compactEqBand = band;
    resized();
    repaint (eqArea);
}

void ChannelStripComponent::refreshEqSwitches()
{
    const auto& strip = track.strip;
    const auto mode = strip.eqMode();
    const bool modeChanged = eqDigitalButton.getToggleState() != (mode == EqMode::Digital)
                          || eqGTypeButton.getToggleState() != (mode == EqMode::GType);
    eqDigitalButton.setToggleState (mode == EqMode::Digital, juce::dontSendNotification);
    eqETypeButton.setToggleState (mode == EqMode::EType, juce::dontSendNotification);
    eqGTypeButton.setToggleState (mode == EqMode::GType, juce::dontSendNotification);
    const std::array shapes { eqShape (false), eqShape (true) };
    if (modeChanged || shapes != shownEqShapes)
        repaint (eqBandArea.getUnion (eqFilterArea));
    shownEqShapes = shapes;

    const auto syncFilter = [&] (auto& shown, auto& button, auto& knob, const auto& enabled, const auto& freq)
    {
        if (sampleFilter (shown, enabled, freq))
        {
            countGatedRepaint();
            knob.updateText();
        }
        button.setToggleState (shown.enabled, juce::dontSendNotification);
    };
    syncFilter (shownHpf, hpfSwitch, hpfKnob, strip.hpfEnabled, strip.hpfFreq);
    syncFilter (shownLpf, lpfSwitch, lpfKnob, strip.lpfEnabled, strip.lpfFreq);
}

void ChannelStripComponent::refreshEqGraph()
{
    if (eqGraphArea.isEmpty()) return;
    const double rate = engine.getTimelineSampleRate();
    const int factor = session.oversamplingFactor.load (std::memory_order_relaxed);
    if (eqResponse.update (track.strip, rate * factor))
        repaint (eqGraphArea);
}

void ChannelStripComponent::paintEqSection (juce::Graphics& g) const
{
    if (eqArea.isEmpty() || ! g.clipRegionIntersects (eqArea)) return;

    using Colour = juce::Colour;
    const auto frame = eqArea.toFloat();
    g.setColour (Colour (imgui::kEqPanelBackground));
    g.fillRoundedRectangle (frame, 3.0f);
    g.setColour (Colour (0xff80c090).withAlpha (0.48f));
    g.drawRoundedRectangle (frame.reduced (0.5f), 3.0f, 0.8f);

    g.setColour (Colour (0xff48564a));
    g.drawHorizontalLine (eqModeArea.getY(), static_cast<float> (eqModeArea.getX()),
                          static_cast<float> (eqModeArea.getRight()));
    paintEqGraph (g);
    if (eqBandArea.isEmpty()) return;

    const auto plate = [&g] (auto cell, imgui::EqPlate style)
    {
        imgui::paintEqPlate (&g, cell.getX(), cell.getY(), cell.getWidth(), cell.getHeight(), style);
    };
    const Colour outline (0xff485349);
    for (std::size_t i = 0; i < eqRows.size(); ++i)
    {
        const auto heading = eqRows[i].rowLabel.getBounds();
        const auto column = compactMode ? heading : heading.withY (heading.getBottom()).withBottom (eqBandArea.getBottom());
        g.setColour (outline);
        g.drawRect (column);

        // The raster legends below also inherit this opacity.
        g.setColour (bandSpecs()[i].accent.withAlpha (0.68f));
        if (! compactMode) continue;

        const auto tag = heading.toFloat().reduced (2.0f, 2.0f);
        g.drawRoundedRectangle (tag.reduced (0.4f), 2.0f, 0.8f);
        if (i == compactEqBand)
            plate (heading.reduced (2, 0).removeFromBottom (2), imgui::EqPlate::selection);
    }

    const auto caption = [&] (auto cell, const char* text)
    {
       #if DUSKSTUDIO_HAS_NATIVE_UI
        imgui::paintEqLegend (&g, text, cell.getX(), cell.getY(), cell.getWidth(), cell.getHeight());
       #else
        using Font = juce::Font;
        using FontOptions = juce::FontOptions;
        using Justification = juce::Justification;
        g.setColour (Colour (0xfff6f6f6));
        g.setFont (Font (FontOptions (11.0f, Font::bold)));
        g.drawFittedText (text, cell, Justification::centred, 1);
       #endif
    };
    for (std::size_t i = 0; i < eqLegends.size(); ++i)
    {
        const auto cell = eqLegends[i];
        plate (cell, imgui::EqPlate::caption);
        const char* text = "Q / SHAPE";
        if (i == 0) text = compactMode ? "FREQ" : "FREQ  Hz";
        else if (i == 2) text = compactMode ? "GAIN" : "GAIN  dB";
        else if (compactMode) text = eqRows[compactEqBand].q ? "Q" : "SHAPE";
        caption (cell.reduced (1, 0), text);
    }
    g.setColour (outline);
    g.drawRect (eqFilterArea);
    for (const std::size_t i : { std::size_t { 0 }, std::size_t { 3 } })
    {
        if (eqShapeCells[i].isEmpty()) continue;
        const auto face = eqShapeCells[i].withSizeKeepingCentre (hpfSwitch.getWidth(), imgui::kConsoleToggleHeight);
        const int shape = eqShape (i == 0);
        const bool bell = shape == 1;
        const char* text = shape == 2 ? (i == 0 ? "LP" : "HP") : bell ? "BELL" : "SHELF";
        imgui::paintConsoleToggle (&g, face, text, bell, false, caption);
    }
    imgui::paintConsoleToggle (&g, hpfSwitch.getBounds(), "HP", hpfSwitch.getToggleState(),
                               hpfSwitch.hasKeyboardFocus (false), caption);
    imgui::paintConsoleToggle (&g, lpfSwitch.getBounds(), "LP", lpfSwitch.getToggleState(),
                               lpfSwitch.hasKeyboardFocus (false), caption);
}

void ChannelStripComponent::paintEqGraph (juce::Graphics& g) const
{
    if (eqGraphArea.isEmpty() || ! g.clipRegionIntersects (eqGraphArea)) return;

    const auto frame = eqGraphArea.toFloat();
    auto plot = frame.reduced (5.0f, 3.0f).withTrimmedBottom (10.0f);
    const bool showGainScale = frame.getWidth() >= 128.0f;
    if (showGainScale)
        plot = plot.withTrimmedLeft (14.0f);

    g.setColour (juce::Colour (0xff536356));
    g.drawRoundedRectangle (frame.reduced (0.5f), 2.0f, 0.8f);
    g.setFont (juce::Font (juce::FontOptions (8.0f)));

    const auto yAt = [plot] (float db)
    {
        return plot.getCentreY() - std::clamp (db, -18.0f, 18.0f) * plot.getHeight() / 36.0f;
    };
    for (int db : { -12, -6, 0, 6, 12 })
    {
        const float y = yAt (static_cast<float> (db));
        g.setColour (juce::Colour (db == 0 ? 0xff68786a : 0xff353e37));
        g.drawLine (plot.getX(), y, plot.getRight(), y, 0.7f);
        if (showGainScale && db % 12 == 0)
        {
            const auto cell = frame.withRight (plot.getX() - 2.0f).withY (y - 4.0f).withHeight (8.0f);
            g.setColour (juce::Colour (0xffaeb9af));
            g.drawText (juce::String (db), cell.toNearestInt(), juce::Justification::centredRight);
        }
    }

    static constexpr std::array marks { 20.0f, 100.0f, 1000.0f, 10000.0f };
    static constexpr std::array captions { "20", "100", "1k", "10k" };
    for (std::size_t i = 0; i < marks.size(); ++i)
    {
        const float fraction = std::log10 (marks[i] / ChannelEqResponse::kMinFrequency) / 3.0f;
        const float x = plot.getX() + plot.getWidth() * fraction;
        g.setColour (juce::Colour (0xff353e37));
        g.drawLine (x, plot.getY(), x, plot.getBottom(), 0.7f);
        const float labelX = std::max (frame.getX() + 2.0f, x - 9.0f);
        const auto cell = frame.withX (labelX).withWidth (18.0f).withY (plot.getBottom()).withHeight (10.0f);
        g.setColour (juce::Colour (0xffaeb9af));
        g.drawText (captions[i], cell.toNearestInt(), juce::Justification::centred);
    }

    const auto trace = [&] (const ChannelEqResponse::Curve& points, auto colour, bool band)
    {
        juce::Path line;
        line.startNewSubPath (plot.getX(), yAt (points.front()));
        for (std::size_t i = 1; i < points.size(); ++i)
        {
            const float fraction = static_cast<float> (i) / static_cast<float> (points.size() - 1);
            line.lineTo (plot.getX() + plot.getWidth() * fraction, yAt (points[i]));
        }
        const float opacity = eqResponse.isBypassed() ? 0.48f : 1.0f;
        if (band)
        {
            auto fill = line;
            fill.lineTo (plot.getRight(), yAt (0.0f));
            fill.lineTo (plot.getX(), yAt (0.0f));
            fill.closeSubPath();
            g.setColour (colour.withAlpha (0.32f * opacity));
            g.fillPath (fill);
        }
        g.setColour (colour.withAlpha (opacity));
        g.strokePath (line, juce::PathStrokeType (band ? 0.85f : 1.6f));
    };
    for (std::size_t i = 0; i < ChannelEqResponse::kBandCount; ++i)
        if (eqResponse.bandActive (i))
            trace (eqResponse.band (i), bandSpecs()[eqRows.size() - 1 - i].accent.brighter (0.3f), true);
    trace (eqResponse.total(), juce::Colour (0xfff0f2e8), false);
}

// What the strip shows of state that changes behind it: the module lights, the
// filter and band frequency text, the input meter and its peak readout. The timer
// skips it while the strip is hidden, so showing the strip runs it at once, before
// its first paint.
void ChannelStripComponent::refreshShownView()
{
    // The COMP button follows writes from other surfaces: the meter strip's
    // threshold drag, the popup editor's ON toggle, a MIDI binding.
    refreshCompModeButtonState();
    if (eqHeaderBtn != nullptr)
        eqHeaderBtn->refresh();
    if (insertBypassLed != nullptr)
        insertBypassLed->refresh();   // tracks bypass atom + slot load/unload
    if (compactMode)
    {
        eqCompactButton.refresh();
        auxCompactButton.refresh();
    }
    refreshEqGraph();

    // MIDI, a control surface or the EQ editor can switch a filter without moving
    // its knob, and its text reads the switch.
    refreshEqSwitches();

    // GR repaint is handled inside CompMeterStrip's own Timer.
    if (! inputMeterArea.isEmpty())
    {
        const float span = (float) inputMeterArea.getHeight() - 2.0f;
        const bool left  = meterGateL.changed (inputBarFor (inputL, span));
        const bool right = meterGateR.changed (inputBarFor (inputR, span));
        const bool mode  = meterModeGate.changed ((float) ((meterStereo ? 1 : 0) + (meterClipLit ? 2 : 0)), 0.0f);
        if (left || right || mode)
        {
            countGatedRepaint();
            repaint (inputMeterArea);
        }
    }

    // One-decimal dB readout, matching the bus + master output-peak readouts so
    // the level number reads identically across every strip type. The label's
    // minimumHorizontalScale keeps "-12.3" inside the narrow column.
    if (peakReadout.update (inputL.peak))
    {
        countGatedRepaint();
        inputPeakLabel.setText (peakReadout.text, juce::dontSendNotification);
    }

    // Tint the readout when peaks get hot.
    const float peakDb = inputL.peak;
    if (paintedPeakColour.changed (peakDb >= -3.0f ? 2.0f : peakDb >= -12.0f ? 1.0f : 0.0f, 0.0f))
        inputPeakLabel.setColour (juce::Label::textColourId,
            peakDb >= -3.0f  ? juce::Colour (0xffff5050) :
            peakDb >= -12.0f ? juce::Colour (0xffe0c050) :
                                juce::Colour (0xffd0d0d0));
}

// A hidden strip's next paint draws the meter as the timer last stepped it, which
// need not be what the gate last asked for, so the gate starts again from nothing.
void ChannelStripComponent::forgetPaintedMeter()
{
    meterGateL.forget();
    meterGateR.forget();
    meterModeGate.forget();
}

std::string ChannelStripComponent::filterTextForScenario (bool highPass)
{
    auto& knob = highPass ? hpfKnob : lpfKnob;
    return knob.getTextFromValue (knob.getValue()).toStdString();
}

void ChannelStripComponent::visibilityChanged()
{
    refreshForShowState();
}

void ChannelStripComponent::refreshForShowState()
{
    if (shownInLayout (*this))
        syncShownView();
}

void ChannelStripComponent::setCompMode (int modeIndex)
{
    track.strip.compMode.store (modeIndex, std::memory_order_relaxed);
    track.strip.compModePicked.store (true, std::memory_order_relaxed);
    lastAppliedCompMode = comp::compModeOf (track.strip);
    refreshCompModeButtonState();
    refreshCompKnobVisibility();
    resized();  // mode swap reshapes the comp body
    repaint (compArea);
}

void ChannelStripComponent::refreshCompModeButtonState()
{
    if (compModeButton == nullptr) return;
    static const juce::String names[] { "COMP - OPTO", "COMP - FET", "COMP - VCA" };
    const auto mode = (size_t) comp::compModeOf (track.strip);
    const auto face = kChannelCompFaces[mode];
    compModeButton->setLabelText (names[mode]);
    compModeButton->setCompressorFace (face);
    compCompactButton.setLabelText (names[mode]);
    compCompactButton.setCompressorFace (face);

    std::optional<bool> aboveThreshold;
    std::optional<float> needleDb;
   #if DUSKSTUDIO_HAS_DUSK_DSP
    if (! compactMode)
    {
        const bool stereo = track.mode.load (std::memory_order_relaxed) != (int) Track::Mode::Mono
                         || track.frozen.load (std::memory_order_relaxed);
        auto& strip = engine.getChannelStrip (trackIndex);
        auto& active = strip.getEditorCompressor (stereo);
        if (auto* instance = builtin::multiComp2Instance (active.plugin()))
        {
            needleDb = readCompressorNeedle (face, instance);
            const auto readInput = multiCompGetInputLevel;
            if (face == CompressorFace::vca && readInput != nullptr && strip.compressorRunWidth() != 0
                && track.strip.compEnabled.load (std::memory_order_relaxed))
            {
                const float inputDb = readInput (instance);
                if (std::isfinite (inputDb))
                    aboveThreshold = inputDb >= track.strip.comp.get (CompParamId::VcaThreshold);
            }
        }
    }
   #endif
    const float reduction = track.meterGrDb.load (std::memory_order_relaxed);
    auto& header = compactMode ? compCompactButton : *compModeButton;
    header.refresh();
    if (header.setCompressorReduction (reduction, aboveThreshold, needleDb) && ! compactMode)
        header.repaintCompressorReading (*this, compArea);
}

void ChannelStripComponent::refreshCompKnobVisibility()
{
    // In compact mode the entire COMP section is hidden (replaced by the
    // compCompactButton). Bail before touching per-mode knob visibility.
    if (compactMode) return;

    const int m = comp::compModeOf (track.strip);
    const bool isOpto = (m == comp::kOptoMode), isFet = (m == comp::kFetMode), isVca = (m == comp::kVcaMode);

    if (compModeButton != nullptr)
        for (const auto face : kChannelCompFaces)
            if (auto* primary = compModeButton->compressorPrimary (face))
            {
                const bool visible = face == kChannelCompFaces[(size_t) m];
                primary->knob.setVisible (visible);
                primary->label.setVisible (visible);
            }

    optoGainKnob   .setVisible (isOpto);  optoGainLabel   .setVisible (isOpto);
    optoLimitButton.setVisible (isOpto);

    fetOutputKnob  .setVisible (isFet);   fetOutputLabel  .setVisible (isFet);
    fetAttackKnob  .setVisible (isFet);   fetAttackLabel  .setVisible (isFet);
    fetReleaseKnob .setVisible (isFet);   fetReleaseLabel .setVisible (isFet);
    fetRatioKnob   .setVisible (isFet);   fetRatioLabel   .setVisible (isFet);

    vcaRatioKnob   .setVisible (isVca);   vcaRatioLabel   .setVisible (isVca);
    vcaOutputKnob  .setVisible (isVca);   vcaOutputLabel  .setVisible (isVca);
}

void ChannelStripComponent::showEqSectionMenu()
{
    const auto mode = track.strip.eqMode();
    juce::PopupMenu menu;
    menu.addItem (3, "Digital - Multi-Q 2",        true, mode == EqMode::Digital);
    menu.addItem (1, "Brown - E-series, classic",   true, mode == EqMode::EType);
    menu.addItem (2, "Black - G-series, modern",    true, mode == EqMode::GType);
    menu.addSeparator();
    menu.addItem (20, "LF bell", true, eqShape (false) == 1);
    menu.addItem (21, "HF bell", true, eqShape (true) == 1);
    if (compactMode && ! eqBandArea.isEmpty())
    {
        menu.addSeparator();
        for (std::size_t i = eqRows.size(); i > 0; --i)
            menu.addItem (30 + static_cast<int> (i - 1),
                          std::string ("Edit ") + bandSpecs()[i - 1].rowName, true, compactEqBand == i - 1);
    }
    menu.addSeparator();
    menu.addItem (10, "Reset EQ");
    menu.addSeparator();
    menu.addItem (11, "Open editor...");

    auto& anchor = eqCompactButton.isVisible() ? eqCompactButton : *eqHeaderBtn;
    showContextMenu (menu, anchor,
        [safeThis = juce::Component::SafePointer<ChannelStripComponent> (this)]
        (int chosen)
        {
            auto* self = safeThis.getComponent();
            if (self == nullptr) return;
            switch (chosen)
            {
                case 1: case 2: case 3:
                    self->track.strip.setEqMode (chosen == 3 ? EqMode::Digital
                                                            : (chosen == 2 ? EqMode::GType : EqMode::EType));
                    self->refreshEqSwitches();
                    self->refreshEqGraph();
                    break;
                case 20: case 21: self->toggleEqShape (chosen == 21); break;
                case 30: case 31: case 32: case 33:
                    self->selectEqBand (static_cast<std::size_t> (chosen - 30));
                    break;
                case 10: self->resetEqSection();    break;
                case 11: self->openEqEditorPopup(); break;
                default: break;
            }
        });
}

void ChannelStripComponent::showCompSectionMenu()
{
    // Unified COMP section menu - mode items (OPTO / FET / VCA) + whole-
    // section reset + open editor. Bypass lives on the header's left-click.
    const int m = jlimit (0, 2, track.strip.compMode.load (std::memory_order_relaxed));
    juce::PopupMenu menu;
    menu.addItem (2, "OPTO - program-dependent, smooth",     true, m == 0);
    menu.addItem (3, "FET - fast attack, gritty under load", true, m == 1);
    menu.addItem (4, "VCA - clean, predictable",             true, m == 2);
    menu.addSeparator();
    menu.addItem (10, "Reset comp");
    menu.addSeparator();
    menu.addItem (11, "Open editor...");

    juce::Component& anchor = compactMode ? (juce::Component&) compCompactButton
                                          : (juce::Component&) *compModeButton;
    showContextMenu (menu, anchor,
        [safeThis = juce::Component::SafePointer<ChannelStripComponent> (this)]
        (int chosen)
        {
            auto* self = safeThis.getComponent();
            if (self == nullptr) return;
            switch (chosen)
            {
                case 2: case 3: case 4: self->setCompMode (chosen - 2); break;
                case 10: self->resetCompSection();    break;
                case 11: self->openCompEditorPopup(); break;
                default: break;
            }
        });
}

void ChannelStripComponent::showAuxSectionMenu()
{
    // Compact AUX pill context menu - mirrors the full-mode aux-knob menu
    // (per-send PRE/POST toggle) minus the knob-specific MIDI-learn items,
    // plus a whole-section reset and open editor.
    juce::Component::SafePointer<ChannelStripComponent> safeThis (this);
    juce::PopupMenu menu;
    menu.addSectionHeader ("Track " + juce::String (trackIndex + 1) + " AUX sends");
    for (int i = 0; i < (int) ChannelStripParams::kNumAuxSends; ++i)
    {
        const bool isPre = track.strip.auxSendPreFader[(size_t) i].load (std::memory_order_relaxed);
        menu.addItem ("AUX " + juce::String (i + 1) + (isPre ? ": PRE-fader" : ": POST-fader"),
                      true, isPre,
            [safeThis, i]
            {
                auto* self = safeThis.getComponent();
                if (self == nullptr) return;
                auto& a = self->track.strip.auxSendPreFader[(size_t) i];
                a.store (! a.load (std::memory_order_relaxed), std::memory_order_relaxed);
                self->refreshAuxSendLabel (i);
            });
    }
    menu.addSeparator();
    menu.addItem ("Reset sends",
        [safeThis] { if (auto* s = safeThis.getComponent()) s->resetAuxSection(); });
    menu.addSeparator();
    menu.addItem ("Open AUX editor...",
        [safeThis] { if (auto* s = safeThis.getComponent()) s->openAuxEditorPopup(); });

    duskstudio::showContextMenu (menu, auxCompactButton);
}

void ChannelStripComponent::resetEqSection()
{
    // Replays each EQ knob's own double-click return value through its live
    // onValueChange path (no new defaults invented). A knob that moves notifies
    // as a drag does, screen readers included. One already there gets its
    // onValueChange by hand, so the stored value resets too: a stored value can
    // sit between the knob's steps, and a converted older session's filter on
    // its default while it plays the format-7 dial it was converted with. The
    // band knobs auto-arm eqEnabled on change, so restore the prior engaged
    // state afterwards - a reset flattens the EQ but shouldn't toggle it on.
    const bool wasEnabled = track.strip.eqEnabled.load (std::memory_order_relaxed);
    auto reset = [] (juce::Slider& s)
    {
        if (! s.isDoubleClickReturnEnabled()) return;
        auto live = std::move (s.onValueChange);
        bool notified = false;
        s.onValueChange = [&live, &notified] { notified = true; if (live) live(); };
        s.setValue (s.getDoubleClickReturnValue(), juce::sendNotificationSync);
        s.onValueChange = std::move (live);
        if (! notified && s.onValueChange) s.onValueChange();
    };
    reset (hpfKnob);
    reset (lpfKnob);
    for (auto& row : eqRows)
    {
        if (row.gain != nullptr) reset (*row.gain);
        if (row.freq != nullptr) reset (*row.freq);
        if (row.q    != nullptr) reset (*row.q);
    }
    track.strip.eqLfBell.store (false, std::memory_order_relaxed);
    track.strip.eqHfBell.store (false, std::memory_order_relaxed);
    track.strip.digitalEq.reset();
    track.strip.eqEnabled.store (wasEnabled, std::memory_order_release);
    repaint (eqBandArea);
    if (eqHeaderBtn != nullptr) eqHeaderBtn->refresh();
}

// Every mode's controls, the threshold handle's included, go back to the
// plug-in's defaults; the mode and the engage switch stay as they were.
void ChannelStripComponent::resetCompSection()
{
    track.strip.comp.resetToDefaults (CompStage::Strip);
    syncCompControls();
    if (compMeter != nullptr) compMeter->repaint();
    refreshCompModeButtonState();
}

void ChannelStripComponent::syncCompControls()
{
    const auto& c = track.strip.comp;
    auto sync = [&c] (auto& knob, CompParamId id)
    {
        const double target = c.get (id);
        if (knob.isMouseButtonDown() || std::abs (knob.getValue() - target) < 1.0e-4) return;
        knob.setValue (target, juce::dontSendNotification);
    };
    sync (optoGainKnob,   CompParamId::OptoGain);
    sync (fetRatioKnob,   CompParamId::FetRatio);
    sync (fetAttackKnob,  CompParamId::FetAttack);
    sync (fetReleaseKnob, CompParamId::FetRelease);
    sync (fetOutputKnob,  CompParamId::FetOutput);
    sync (vcaRatioKnob,   CompParamId::VcaCompression);
    sync (vcaOutputKnob,  CompParamId::VcaOutput);
    if (compModeButton != nullptr)
        for (size_t mode = 0; mode < kChannelCompFaces.size(); ++mode)
            if (auto* primary = compModeButton->compressorPrimary (kChannelCompFaces[mode]))
                sync (primary->knob, comp::roleParam ((int) mode, comp::Role::Threshold).id);
    const bool limit = c.get (CompParamId::OptoLimit) > 0.5f;
    if (optoLimitButton.getToggleState() != limit)
    {
        optoLimitButton.setToggleState (limit, juce::dontSendNotification);
        optoLimitButton.setButtonText (limit ? "LIMIT" : "COMPRESS");
    }
}

void ChannelStripComponent::resetAuxSection()
{
    for (auto& knob : auxKnobs)
        if (knob != nullptr && knob->isDoubleClickReturnEnabled())
            knob->setValue (knob->getDoubleClickReturnValue(), juce::sendNotificationSync);
}

void ChannelStripComponent::setCompEnabled (bool enabled)
{
    track.strip.compEnabled.store (enabled, std::memory_order_relaxed);
    refreshCompModeButtonState();   // only the lit state changed; knobs unchanged
}

void ChannelStripComponent::armCompOnUserEdit()
{
    if (! track.strip.compEnabled.load (std::memory_order_relaxed))
    {
        track.strip.armComp();
        refreshCompModeButtonState();
    }
}

namespace
{
// 8 distinct hues for the fader-group chips so grouped strips read as a set.
juce::Colour groupColour (int gid)
{
    const float hue = (float) ((gid - 1) % 8) / 8.0f;   // gid is 1..8
    return juce::Colour::fromHSV (hue, 0.65f, 0.95f, 1.0f);
}
} // namespace

std::string ChannelStripComponent::groupChipText() const
{
    const int group = track.strip.faderGroupId.load (std::memory_order_relaxed);
    return group == 0 ? std::string {} : "G" + std::to_string (group);
}

bool ChannelStripComponent::groupChipViewForScenario (std::string& text, int& master, bool& filled)
{
    text = groupChipText();
    master = groupMasterIndex();
    filled = false;
    if (text.empty()) return groupChipBounds.isEmpty();
    if (! isShowing() || groupChipBounds.isEmpty()) return false;
    const auto image = createComponentSnapshot (getLocalBounds());
    const auto pixel = image.getPixelAt (groupChipBounds.getX() + 2, groupChipBounds.getCentreY());
    const auto colour = groupColour (track.strip.faderGroupId.load (std::memory_order_relaxed));
    filled = pixel == colour;
    const auto expected = decltype (colour) (0xff1a1a1c).overlaidWith (colour.withAlpha (0.18f));
    const auto withinBlendRounding = [] (int actual, int target) { return std::abs (actual - target) <= 2; };
    return filled || (withinBlendRounding (pixel.getRed(), expected.getRed())
                      && withinBlendRounding (pixel.getGreen(), expected.getGreen())
                      && withinBlendRounding (pixel.getBlue(), expected.getBlue()));
}

std::array<int, 4> ChannelStripComponent::inputMeterBoundsForScenario() const
{
    const auto* top = getTopLevelComponent();
    const auto r = top != nullptr ? top->getLocalArea (this, inputMeterArea) : inputMeterArea;
    return { r.getX(), r.getY(), r.getWidth(), r.getHeight() };
}

bool ChannelStripComponent::meterClipForScenario()
{
    if (! isShowing() || inputMeterArea.isEmpty()) return false;
    const auto image = createComponentSnapshot (getLocalBounds());
    return image.getPixelAt (inputMeterArea.getCentreX(), inputMeterArea.getY() + 2).getARGB() == 0xffff2020;
}

void ChannelStripComponent::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced (1.5f);
    g.setColour (juce::Colour (0xff1a1a1c));
    g.fillRoundedRectangle (r, 4.0f);
    g.setColour (juce::Colour (track.colour).withAlpha (0.85f));
    g.fillRoundedRectangle (r.removeFromTop (4.0f), 2.0f);
    g.setColour (juce::Colour (0xff2a2a2e));
    g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (1.5f), 4.0f, 1.0f);

    // Fader-group chip in the name row's right edge (resized() reserves the
    // space). Filled for the group master (lowest member index), outlined for
    // the rest, so grouped strips read as a set and the master is obvious.
    if (! groupChipBounds.isEmpty())
    {
        const int gid = track.strip.faderGroupId.load (std::memory_order_relaxed);
        if (gid != 0)
        {
            const bool isMaster = (groupMasterIndex() == trackIndex);
            const auto chip = groupChipBounds.toFloat();
            const auto col  = groupColour (gid);
            if (isMaster)
            {
                g.setColour (col);
                g.fillRoundedRectangle (chip, 3.0f);
            }
            else
            {
                g.setColour (col.withAlpha (0.18f));
                g.fillRoundedRectangle (chip, 3.0f);
                g.setColour (col);
                g.drawRoundedRectangle (chip.reduced (0.5f), 3.0f, 1.0f);
            }
            g.setFont (juce::Font (juce::FontOptions (9.0f, juce::Font::bold)));
            g.setColour (isMaster ? juce::Colours::black.withAlpha (0.85f) : col);
            g.drawText (groupChipText(), groupChipBounds,
                        juce::Justification::centred, false);
        }
    }

    paintEqSection (g);

    if (compModeButton != nullptr && ! compArea.isEmpty() && g.clipRegionIntersects (compArea))
        compModeButton->paintCompressorFace (g, compArea);

    // SEND box - same framed-block shape as EQ/COMP
    // with the AUX purple accent so the row reads as a coherent section
    // instead of floating loose knobs above PAN.
    if (! auxRowArea.isEmpty())
    {
        g.setColour (juce::Colour (0xff1f1d24));
        g.fillRoundedRectangle (auxRowArea.toFloat(), 3.0f);
        g.setColour (juce::Colour (0xff9080c0).withAlpha (0.40f));
        g.drawRoundedRectangle (auxRowArea.toFloat().reduced (0.5f), 3.0f, 0.8f);
    }

    // Channel input LED (next to the fader). Shows the pre-fader signal
    //    level so the engineer always sees what's hitting the strip.
    //
    // The LED's dB-to-y mapping uses the fader's NormalisableRange - same
    // skew, same range - so the meter's "0 dB" line sits at exactly the
    // same Y as the fader's "0" tick. Linear (-60..+6) was the prior
    // approach and put 0 dB at 91 % of bar height while the fader's "0"
    // tick (with SkewFactorFromMidPoint(-12) on a -100..+12 range) lived
    // at ~96 % - they read as two different scales for the same signal.
    auto dbToFrac = [this] (float db) { return inputMeterFrac (db); };

    if (! inputMeterArea.isEmpty())
    {
        // Single bar (mono / midi) or split L|R bars (stereo) in the same
        // total meter footprint. Stereo halves the bar width so both fit
        // without expanding the meter column.
        auto drawBar = [&] (juce::Rectangle<float> bar, const LevelBallistics& level)
        {
            const auto draw = inputBarFor (level, bar.getHeight() - 2.0f);
            g.setColour (juce::Colour (0xff060608));
            g.fillRoundedRectangle (bar, 1.5f);
            g.setColour (juce::Colour (0xff2a2a30));
            g.drawRoundedRectangle (bar, 1.5f, 0.5f);

            // LED-style colour zones - hard transitions at -5 dB (green ->
            // yellow) and +5 dB (yellow -> red). Bright saturated values
            // matching the reference image's hardware-LED look instead of
            // the prior soft gradient.
            const juce::Colour kLedGreen  (0xff20d040);
            const juce::Colour kLedYellow (0xfff0e020);
            const juce::Colour kLedRed    (0xffff2020);
            auto colourForZone = [&] (int zone) -> juce::Colour
            {
                return zone == 2 ? kLedRed : zone == 1 ? kLedYellow : kLedGreen;
            };

            if (draw.fill.shown)
            {
                const float fillH = draw.fill.px;
                const float x = bar.getX() + 1.0f;
                const float w = bar.getWidth() - 2.0f;
                const float y = bar.getBottom() - 1.0f - fillH;
                const auto fillRect = juce::Rectangle<float> (x, y, w, fillH);

                // Soft outer glow under the fill - tip-colour driven so the
                // glow shifts with the meter peak.
                const auto tipCol = colourForZone (draw.fillZone);
                g.setColour (tipCol.withAlpha (0.20f));
                g.fillRect (fillRect.expanded (1.5f));
                g.setColour (tipCol.withAlpha (0.10f));
                g.fillRect (fillRect.expanded (3.0f));

                // Three hard zones stacked from the top of the fill down.
                // Each zone's pixel range = clip(filled vs zone boundary).
                const float yRedTop    = bar.getBottom() - 1.0f - dbToFrac ( 5.0f) * (bar.getHeight() - 2.0f);
                const float yYellowTop = bar.getBottom() - 1.0f - dbToFrac (-5.0f) * (bar.getHeight() - 2.0f);
                const float yFillTop   = y;
                const float yFillBot   = bar.getBottom() - 1.0f;

                auto fillBand = [&] (float top, float bottom, juce::Colour col)
                {
                    if (bottom <= top) return;
                    g.setColour (col);
                    g.fillRect (juce::Rectangle<float> (x, top, w, bottom - top));
                };
                // Red band: fill top -> min(yRedTop, fillBot)
                fillBand (std::max (yFillTop, bar.getY()),
                            std::min (yRedTop, yFillBot),
                            kLedRed);
                // Yellow band: max(fillTop, yRedTop) -> min(yYellowTop, fillBot)
                fillBand (std::max (yFillTop, yRedTop),
                            std::min (yYellowTop, yFillBot),
                            kLedYellow);
                // Green band: max(fillTop, yYellowTop) -> fillBot
                fillBand (std::max (yFillTop, yYellowTop),
                            yFillBot,
                            kLedGreen);
            }

            if (draw.peak.shown)
            {
                const float y = bar.getBottom() - 1.0f - draw.peak.px;
                g.setColour (draw.peakHot ? juce::Colour (0xffff8080)
                                          : juce::Colour (0xfff0f0f0));
                g.fillRect (juce::Rectangle<float> (bar.getX() + 1.0f, y - 0.5f,
                                                      bar.getWidth() - 2.0f, 1.4f));
            }

            const int segments = jlimit (8, 30, (int) (bar.getHeight() / 3.5f));
            const float segStep = bar.getHeight() / (float) segments;
            g.setColour (juce::Colour (0xff020203));
            for (int i = 1; i < segments; ++i)
            {
                const float yy = bar.getY() + i * segStep;
                g.fillRect (juce::Rectangle<float> (bar.getX() + 1.0f, yy - 0.4f,
                                                      bar.getWidth() - 2.0f, 0.8f));
            }
        };

        if (meterStereo)
        {
            const auto full = inputMeterArea.toFloat();
            const float halfW = (full.getWidth() - 1.0f) * 0.5f;   // 1 px gap between bars
            const auto barL = juce::Rectangle<float> (full.getX(),               full.getY(),
                                                        halfW, full.getHeight());
            const auto barR = juce::Rectangle<float> (full.getX() + halfW + 1.0f, full.getY(),
                                                        halfW, full.getHeight());
            drawBar (barL, inputL);
            drawBar (barR, inputR);

            // Tiny "L" / "R" caption above each bar so the user immediately
            // sees the meter is now stereo.
            g.setColour (juce::Colour (0xffa0a0a8));
            g.setFont (juce::Font (juce::FontOptions (7.5f, juce::Font::bold)));
            // Push the caption down past the pan slice (kPanLabelH +
            // kPanBlockH from resized()) so it lands at the visual top of
            // the meter bar instead of the strip-wide top of the column,
            // where it floats inside the COMP section.
            constexpr float kPanReserve = 11.0f + 40.0f;
            const float captionY = barL.getY() + kPanReserve - 9.0f;
            g.drawText ("L", juce::Rectangle<float> (barL.getX(), captionY,
                                                       barL.getWidth(), 8.0f),
                          juce::Justification::centred, false);
            g.drawText ("R", juce::Rectangle<float> (barR.getX(), captionY,
                                                       barR.getWidth(), 8.0f),
                          juce::Justification::centred, false);
        }
        else
        {
            drawBar (inputMeterArea.toFloat(), inputL);
        }
        if (meterClipLit)
        {
            g.setColour (juce::Colour (0xffff2020));
            g.fillRect (inputMeterArea.withHeight (4).reduced (1, 0));
        }
    }

    // Fader scale labels are drawn here (not in the LookAndFeel) so they can
    // occupy the reserved gutter between the LEFT-side bus buttons and fader.
    // LookAndFeel only draws the tick stubs for this layout.
    {
        const auto& range = faderSlider.getNormalisableRange();
        const auto sliderB = faderSlider.getBounds().toFloat();
        const float trackCx = sliderB.getCentreX();
        for (const auto& t : kFaderTicks)
        {
            if (t.db < range.start - 0.01f || t.db > range.end + 0.01f) continue;
            const float y = faderYForDb (faderSlider, t.db);
            const bool isZero   = (std::abs (t.db) < 0.01f);
            const bool isBottom = (t.db <= -89.0f);

            g.setColour (isZero ? juce::Colour (0xffffffff)
                                : juce::Colour (0xffb8b8c0));
            // Uniform font for every label so weight differences don't
            // throw off the visual right-alignment - the brighter colour
            // alone marks 0 dB. The ∞ glyph renders visually smaller than the
            // digits at a given point size, so upsize it to match their height.
            const juce::Font font (juce::FontOptions (isBottom ? 16.0f : 10.5f,
                                                      juce::Font::plain));
            g.setFont (font);
            const juce::String label = isBottom ? juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x9e"))   /* ∞ = -inf dB / fully off */
                                                : juce::String (t.label);
            // Visible glyph spans (baseline - ascent) to (baseline + descent).
            // For visible centre == tick y -> baseline = y + (ascent - descent)/2.
            // Empirical -2 px bias compensates for JUCE FreeType's tendency
            // to include a small amount of line-leading inside ascent on
            // X11; without it the glyph centre drifts ~2 px below the tick.
            const float ascent  = font.getAscent();
            const float descent = font.getDescent();
            const float baselineY = y + (ascent - descent) * 0.5f - 2.0f;
            // Fit the text inside the actual button-to-cap gutter. Right
            // alignment keeps every label pinned beside the fader, while
            // horizontal fitting makes a wider host font shrink instead of
            // painting underneath the bus buttons.
            const float labelLeft = busButtons.front() != nullptr
                ? (float) busButtons.front()->getRight() + 2.0f
                : sliderB.getX() - 20.0f;
            const float labelRight = trackCx - 14.0f;
            const float availableWidth = labelRight - labelLeft;
            if (availableWidth < 8.0f)
                continue;

            juce::GlyphArrangement glyphs;
            glyphs.addLineOfText (font, label, 0.0f, 0.0f);
            const float naturalWidth = glyphs.getBoundingBox (0, -1, true).getWidth();
            const auto fittedFont = naturalWidth > availableWidth
                ? font.withHorizontalScale (jlimit (0.65f, 1.0f,
                                                     availableWidth / naturalWidth))
                : font;
            g.setFont (fittedFont);
            g.saveState();
            const auto rounded = [] (float v) { return (int) std::lround (v); };
            const auto labelClip = faderSlider.getBounds()
                .withX (rounded (labelLeft))
                .withY (rounded (baselineY - fittedFont.getAscent()))
                .withWidth (std::max (1, rounded (availableWidth)))
                .withHeight (std::max (1, rounded (fittedFont.getHeight())));
            g.reduceClipRegion (labelClip);
            g.drawSingleLineText (label,
                                    rounded (labelRight),
                                    rounded (baselineY),
                                    juce::Justification::right);
            g.restoreState();
        }
    }
}

void ChannelStripComponent::resized()
{
    auto area = getLocalBounds().reduced (4);
    area.removeFromTop (6);

    {
        auto nameRow = area.removeFromTop (20);
        if (track.strip.faderGroupId.load (std::memory_order_relaxed) != 0)
            groupChipBounds = nameRow.removeFromRight (22).reduced (2, 4);
        else
            groupChipBounds = {};
        nameLabel.setBounds (nameRow);
    }
    area.removeFromTop (2);

    // Mixing stage swaps the tracking-only block (mode + input + IN/ARM/PRINT)
    // for a row of 4 AUX send knobs. Recording/Mastering keep the original
    // block. setMixingMode() drives this; here we just lay out whatever's
    // currently visible.
    // Tracking-only block (mode selector + input + IN/ARM/PRINT). Hidden in
    // Mixing stage - the AUX send knobs land below the COMP section instead
    // (signal-flow placement: EQ -> COMP -> SENDS -> PAN -> fader).
    if (! mixingMode)
    {
        // I/O region: one summary button (opens the I/O config popup with
        // mode + input/output dropdowns) followed by the IN/ARM/PRINT row.
        // Same fixed height for every track type so EQ / COMP / fader line
        // up across audio + MIDI strips.
        constexpr int kIoButtonH = 18;
        constexpr int kIoRowH    = 18;
        constexpr int kIoGap     = 3;
        constexpr int kIoRegionH = kIoButtonH + kIoGap + kIoRowH;
        auto ioRegion = area.removeFromTop (kIoRegionH);

        ioConfigButton.setBounds (ioRegion.removeFromTop (kIoButtonH));
        ioRegion.removeFromTop (kIoGap);

        auto buttonRow = ioRegion.removeFromTop (kIoRowH);
        const int colW = buttonRow.getWidth() / 3;
        monitorButton.setBounds (buttonRow.removeFromLeft (colW).reduced (1));
        armButton    .setBounds (buttonRow.removeFromLeft (colW).reduced (1));
        printButton  .setBounds (buttonRow.reduced (1));
    }

    // Plugin-slot button right below the IN/ARM/PRINT row. Always visible -
    // available in both compact and full modes since it's independent of the
    // EQ/COMP collapse. Full mode takes the inset of the buttons above it (1),
    // so the two rows end on the same edges; compact keeps the pills' inset
    // (4) so the stacked section buttons share one width.
    {
        const auto insertRow = area.removeFromTop (18);
        pluginSlotButton.setBounds (insertRow.reduced (compactMode ? 4 : 1, 0));
        // Hit area = the row's full height x 16 px; the painted dot centres
        // itself (CompBypassLed caps the visual at 10 px).
        if (insertBypassLed != nullptr)
            insertBypassLed->setBounds (pluginSlotButton.getX(), insertRow.getY(),
                                        16, insertRow.getHeight());
    }
    area.removeFromTop (2);

    layoutEqSection (area);
    if (compactMode)
    {
        static constexpr int kCompactBtnInset = 4;
        const int compHeight = SplitModuleButton::compactCompressorHeight (area.getWidth() - 2 * kCompactBtnInset);
        compCompactButton.setBounds (area.removeFromTop (compHeight).reduced (kCompactBtnInset, 0));
        area.removeFromTop (8);
        compArea = {};
    }
    else
    {

    compArea = area.removeFromTop (SplitModuleButton::kCompressorFaceHeight);
    if (compModeButton != nullptr)
    {
        compModeButton->setBounds (SplitModuleButton::compressorHeaderBounds (compArea));
        const auto layout = [this] (int column, int columns, auto& knob, auto& label)
        {
            SplitModuleButton::layoutCompressorKnob (
                SplitModuleButton::compressorControlCell (compArea, column, columns), knob, label);
        };
        const int mode = comp::compModeOf (track.strip);
        auto* primary = compModeButton->compressorPrimary (kChannelCompFaces[(size_t) mode]);
        const auto setCaption = [narrow = compArea.getWidth() < 132] (auto& label,
                                                                     const char* full, const char* shortForm)
        {
            label.setText (narrow ? shortForm : full, juce::dontSendNotification);
        };

        if (mode == comp::kOptoMode)
        {
            const auto meter = SplitModuleButton::compressorMeterBounds (compArea);
            const auto switchRow = SplitModuleButton::compressorControlCell (compArea, 0, 1)
                                       .withY (meter.getBottom() + 1).withHeight (18);
            optoLimitButton.setBounds (switchRow.withSizeKeepingCentre (std::min (132, switchRow.getWidth()), 18));
            const auto dialCell = [this] (int column)
            {
                return SplitModuleButton::compressorControlCell (compArea, column, 2)
                    .withTop (optoLimitButton.getBottom() + 1).withBottom (compArea.getBottom() - 2);
            };
            int captionHeight = 10;
            if (primary != nullptr)
            {
                const auto reductionCell = dialCell (1);
                const auto font = primary->label.getFont().withHorizontalScale (1.0f);
                const auto singleLineWidth = juce::GlyphArrangement::getStringWidth (font, "PEAK REDUCTION");
                const auto availableWidth = static_cast<float> (std::max (1, reductionCell.getWidth() - 4));
                const bool wrap = availableWidth < 0.75f * singleLineWidth;
                const auto legendWidth = wrap ? juce::GlyphArrangement::getStringWidth (font, "REDUCTION")
                                              : singleLineWidth;
                captionHeight = wrap ? 18 : 10;
                primary->label.setFont (font.withHorizontalScale (std::min (1.0f, availableWidth / legendWidth)));
                primary->label.setText (wrap ? "PEAK\nREDUCTION" : "PEAK REDUCTION", juce::dontSendNotification);
                SplitModuleButton::layoutCompressorKnob (reductionCell, primary->knob, primary->label, captionHeight);
            }
            SplitModuleButton::layoutCompressorKnob (dialCell (0), optoGainKnob, optoGainLabel, captionHeight);
        }
        else if (mode == comp::kFetMode)
        {
            if (primary != nullptr)
            {
                setCaption (primary->label, "INPUT", "IN");
                layout (0, 4, primary->knob, primary->label);
            }
            setCaption (fetAttackLabel, "ATTACK", "ATK");
            setCaption (fetReleaseLabel, "RELEASE", "REL");
            setCaption (fetOutputLabel, "OUTPUT", "OUT");
            layout (1, 4, fetAttackKnob, fetAttackLabel);
            layout (2, 4, fetReleaseKnob, fetReleaseLabel);
            layout (3, 4, fetOutputKnob, fetOutputLabel);
            SplitModuleButton::layoutCompressorRatio (compArea, fetRatioKnob, fetRatioLabel);
        }
        else
        {
            if (primary != nullptr)
                layout (0, 3, primary->knob, primary->label);
            setCaption (vcaRatioLabel, "COMPRESSION", "COMP");
            setCaption (vcaOutputLabel, "OUTPUT", "OUT");
            layout (1, 3, vcaRatioKnob, vcaRatioLabel);
            layout (2, 3, vcaOutputKnob, vcaOutputLabel);
        }
    }
    area.removeFromTop (6);
    }   // end of else (! compactMode)

    // AUX sends. Single row of 4 knobs with a slight
    //    vertical zig-zag - even-index knobs sit higher, odd-index sit lower.
    //    Staggering keeps each knob full-size while they share a narrow strip
    //    width that wouldn't allow 4 knobs at the same Y without crowding the
    //    value labels. Sits between COMP and PAN to match signal-flow order:
    //    EQ -> COMP -> SENDS -> PAN -> fader.
    if (compactMode)
    {
        // Match the section pills' horizontal inset.
        auxCompactButton.setBounds (area.removeFromTop (20).reduced (4, 0));
        area.removeFromTop (4);
        auxRowArea = juce::Rectangle<int>();
    }
    else
    {
        constexpr int kAuxKnobSize  = 24;
        constexpr int kAuxStaggerY  = 10;     // odd knobs offset down by this much
        constexpr int kAuxValueH    = 10;
        constexpr int kAuxBlockH    = kAuxStaggerY + kAuxKnobSize + 2 + kAuxValueH;
        constexpr int kAuxTopInset  = 3;
        constexpr int kAuxLabelH    = 11;
        constexpr int kAuxLabelGap  = 1;
        constexpr int kAuxRowTotalH = kAuxTopInset + kAuxLabelH
                                      + kAuxLabelGap + kAuxBlockH;

        // Capture the framed-box bounds for paint() (drawn in the same
        // style as eqArea / compArea, with the SEND purple accent).
        auxRowArea = area.removeFromTop (kAuxRowTotalH);

        // Lay out the label + knob block inside the box, with a small
        // horizontal padding so the SEND knobs don't kiss the frame.
        auto inner = auxRowArea.reduced (3, 0);
        inner.removeFromTop (kAuxTopInset);
        auto headerRow = inner.removeFromTop (kAuxLabelH);
        inner.removeFromTop (kAuxLabelGap);

        auto block = inner.removeFromTop (kAuxBlockH);
        const int colW = block.getWidth() / ChannelStripParams::kNumAuxSends;

        for (int i = 0; i < ChannelStripParams::kNumAuxSends; ++i)
        {
            auto col = juce::Rectangle<int> (block.getX() + i * colW, block.getY(),
                                                colW, block.getHeight());

            // Index numeral sits centred above its knob column, painted
            // in the matching kAuxColours tint. Same X-grid as the knob
            // below, so it scans as a header for that knob.
            auxIndexLabels[(size_t) i].setBounds (col.getX(), headerRow.getY(),
                                                    col.getWidth(), kAuxLabelH);

            const int knobX = col.getX() + (col.getWidth() - kAuxKnobSize) / 2;
            const int knobY = col.getY() + ((i % 2 == 0) ? 0 : kAuxStaggerY);
            if (auxKnobs[(size_t) i] != nullptr)
                auxKnobs[(size_t) i]->setBounds (knobX, knobY,
                                                  kAuxKnobSize, kAuxKnobSize);

            const int labelY = col.getBottom() - kAuxValueH;
            auxKnobLabels[(size_t) i].setBounds (col.getX(), labelY,
                                                   col.getWidth(), kAuxValueH);
        }

        area.removeFromTop (3);
    }

    // Pan section is laid out together with the fader (see below) so
    // the knob can be horizontally centered over the stable fader column,
    // independently of the meter stack and right-side bus column.

    auto buttons = area.removeFromBottom (20);
    const int btnW = buttons.getWidth() / 3;
    muteButton .setBounds (buttons.removeFromLeft (btnW).reduced (1));
    soloButton .setBounds (buttons.removeFromLeft (btnW).reduced (1));
    phaseButton.setBounds (buttons.reduced (1));
    area.removeFromBottom (2);

    // Automation mode button - sits as a thin full-width row directly above
    // M/S/Ø. Single label that mirrors the current mode; click cycles.
    auto autoRow = area.removeFromBottom (16);
    autoModeButton.setBounds (autoRow.reduced (1, 0));
    area.removeFromBottom (4);

    constexpr int kPeakLabelH      = 18;
    // Meter column width is mode-aware: in stereo we draw two bars side by
    // side, so we need extra room. Mono / Midi use a narrower column.
    const bool stereoMode = (track.mode.load (std::memory_order_relaxed)
                              == (int) Track::Mode::Stereo);
    const int kMeterWidth = stereoMode ? 18 : 12;

    auto faderArea = area;
    // Reserve a row at the very bottom for the numeric output-peak readout,
    // centred under the meter + GR-LED cluster (mirrors the bus / master
    // strips). Carved before the columns so the fader, level meter and GR LED
    // all shorten together and keep the meter's 1:1 scale alignment intact.
    auto peakRow = faderArea.removeFromBottom (kPeakLabelH);
    faderArea.removeFromBottom (2);

    // Vertical bus-assign column. Keep it on the LEFT at every supported
    // strip width, with the level meter and GR control fixed on the RIGHT.
    // Both compact (timeline) and full-height modes pass through this same
    // geometry so controls never swap sides at a scale or height breakpoint.
    constexpr int kBusColumnW   = 18;
    constexpr int kBusColumnGap = 3;
    constexpr int kBusButtonH   = 20;   // fixed height; evenly spaced across the 0->∞ scale
    juce::Rectangle<int> busColumn;

    juce::Rectangle<int> meterColumn;
    juce::Rectangle<int> faderCompMeterCol;
    {
        // Stable layout (left -> right): bus assignments, centred fader,
        // level meter, GR LED. compMeter keeps its handle on the RIGHT
        // (see setHandleOnRight), matching the bus and master strips.
        // Symmetric side reservations keep the pan, fader cap, tick labels,
        // and numeric readout on the strip centreline without changing sides
        // at a scale-factor breakpoint.
        constexpr int kGrLedW          = 20;   // GR bar + handle
        constexpr int kMeterToGrGap    = 1;
        constexpr int kFaderToMeterGap = 1;
        // Three pixels inside either edge keeps the button and GR frames clear
        // of the strip border while leaving the 116 px EightUp stereo layout
        // enough room to retain a centred fader and readable scale labels.
        constexpr int kOuterPad        = 3;
        constexpr int kFaderColMinReserve = 22;

        const auto fullArea = faderArea;
        const int leftStackW = kOuterPad + kBusColumnW + kBusColumnGap;
        const int rightStackW = kFaderToMeterGap + kMeterWidth
                              + kMeterToGrGap + kGrLedW + kOuterPad;
        const int symmetricSideW = std::max (leftStackW, rightStackW);
        const bool canCentreWithoutOverlap = fullArea.getWidth()
                                            >= symmetricSideW * 2
                                             + kFaderColMinReserve;
        if (canCentreWithoutOverlap)
        {
            const int centredFaderW = std::max (
                kFaderColMinReserve,
                std::min (40, fullArea.getWidth() - symmetricSideW * 2));
            const int centredFaderX = fullArea.getCentreX() - centredFaderW / 2;

            faderArea = { centredFaderX, fullArea.getY(),
                          centredFaderW, fullArea.getHeight() };
            meterColumn = {
                faderArea.getRight() + kFaderToMeterGap,
                fullArea.getY(), kMeterWidth, fullArea.getHeight() };
            faderCompMeterCol = {
                meterColumn.getRight() + kMeterToGrGap,
                fullArea.getY(), kGrLedW, fullArea.getHeight() };
            busColumn = {
                fullArea.getX() + kOuterPad,
                fullArea.getY(), kBusColumnW, fullArea.getHeight() };
        }
        else
        {
            // Scripted/native resizes can bypass the normal application-width
            // floor. Degrade without changing the established order: buses,
            // remaining fader space, level meter, GR.
            faderArea.removeFromLeft (kOuterPad);
            busColumn = faderArea.removeFromLeft (kBusColumnW);
            faderArea.removeFromLeft (kBusColumnGap);
            faderArea.removeFromRight (kOuterPad);
            faderCompMeterCol = faderArea.removeFromRight (kGrLedW);
            faderArea.removeFromRight (kMeterToGrGap);
            meterColumn = faderArea.removeFromRight (kMeterWidth);
            faderArea.removeFromRight (kFaderToMeterGap);
        }
    }

    // Numeric output-peak readout centred under the meter + GR-LED cluster,
    // matching the bus / master strips (the LED itself is the level scale;
    // the number is the peak hold). The cluster spans the level meter through
    // the GR LED to its right; the meter bottom is trimmed below to clear it.
    inputPeakLabel.setVisible (true);
    {
        const int clusterX = meterColumn.getX();
        const int clusterR = faderCompMeterCol.isEmpty() ? meterColumn.getRight()
                                                         : faderCompMeterCol.getRight();
        inputPeakLabel.setBounds (clusterX, peakRow.getY(),
                                    std::max (1, clusterR - clusterX),
                                    peakRow.getHeight());
    }

    // Match the meter bottoms to the fader's "off" tick. The visible fader
    // track ends kFaderTrackPad above the slider bounds; compact mode also
    // reserves a value-label slot below its shorter slider.
    constexpr int kCompactFaderBottomTrim = 26;
    const int bottomTrim = (int) duskstudio::kFaderTrackPad
                           + (compactMode ? kCompactFaderBottomTrim : 0);
    meterColumn = meterColumn.withTrimmedBottom (bottomTrim);

    // Pan section pinned to the TOP of the fader column. Knob is centered on
    // the same fixed centreline as the slider thumb's track.
    constexpr int kPanKnobSize = 26;
    constexpr int kPanValueH   = 12;
    constexpr int kPanBlockH   = kPanKnobSize + kPanValueH + 2;
    constexpr int kPanLabelH   = 11;
    constexpr int kPanBlockW   = 56;
    // Slider geometry relative to faderArea (pre-pan-removal) top:
    //   sliderTop = panSlice (= kPanLabelH + kPanBlockH) + kPanFaderGap
    //   +6 tick   = sliderTop + kFaderTrackPad (LookAndFeel pads sliderBounds
    //               by kFaderTrackPad top + bottom so the cap fully fits)
    // Meter LED + GR LED tops pin to the +6 tick. kPanFaderGap is the
    // visible gap between pan-knob's "C" textbox bottom and the cap-at-max
    // top - small positive value leaves a clean separator without the cap
    // reaching into the pan area.
    constexpr int kPanFaderGap     = 4;
    const int sliderTopRelative = kPanLabelH + kPanBlockH
                                 + kPanFaderGap;
    const int topTrim = sliderTopRelative + (int) duskstudio::kFaderTrackPad;
    inputMeterArea = meterColumn.withTrimmedTop (topTrim);

    auto panSlice = faderArea.removeFromTop (kPanLabelH + kPanBlockH);
    const int faderCentreX = panSlice.getCentreX();      // centre of fader column
    const int knobX        = faderCentreX - kPanBlockW / 2;
    const int labelBlockW  = std::max (kPanBlockW, 40);
    panLabel.setBounds (faderCentreX - labelBlockW / 2,
                          panSlice.getY(),
                          labelBlockW, kPanLabelH);
    panKnob.setBounds (knobX, panSlice.getY() + kPanLabelH,
                          kPanBlockW, kPanBlockH);

    // Slider top sits kPanFaderGap below the pan slice so the cap at max
    // value has a small clean gap below the pan-knob "C" textbox instead
    // of overlapping it.
    auto sliderBounds = faderArea.withTrimmedTop (kPanFaderGap);
    {
        if (compactMode)
            sliderBounds = sliderBounds.withTrimmedBottom (kCompactFaderBottomTrim);

        // Keep the fader value and input-peak readout (for example "0.0" and
        // "-inf") on one shared bottom row in both full-height and timeline
        // modes. Compact mode still reserves extra space below its shortened
        // slider so the cap-at-min cannot collide with this row.
        faderValueLabel.setBounds (sliderBounds.getX(),
                                      peakRow.getY(),
                                      sliderBounds.getWidth(),
                                      peakRow.getHeight());
    }
    faderSlider.setBounds (sliderBounds);

    // Bus buttons (1-4): occupy a slightly tightened, vertically centred stack
    // within the fader's 0-to-off range. This keeps them easy to scan without
    // spreading four small controls over the entire fader height.
    {
        const int zeroY = (int) std::lround (duskstudio::faderYForDb (faderSlider, 0.0f));
        const int offY  = (int) std::lround (duskstudio::faderYForDb (faderSlider, -90.0f));
        const int span  = std::max (ChannelStripParams::kNumBuses * kBusButtonH, offY - zeroY);
        constexpr double kBusSpacingFactor = 0.85;
        constexpr int kMaxBusButtonStep = 48;
        const int naturalStep = (span - kBusButtonH) / (ChannelStripParams::kNumBuses - 1);
        const int step = jlimit (kBusButtonH, kMaxBusButtonStep,
                                 (int) std::lround (naturalStep * kBusSpacingFactor));
        const int stackH = kBusButtonH + step * (ChannelStripParams::kNumBuses - 1);
        const int stackTop = zeroY + std::max (0, (span - stackH) / 2);
        for (int i = 0; i < ChannelStripParams::kNumBuses; ++i)
        {
            const int top = stackTop + step * i;
            busButtons[(size_t) i]->setBounds (busColumn.getX(), top, kBusColumnW, kBusButtonH);
        }
    }

    if (compMeter != nullptr
        && ! faderCompMeterCol.isEmpty())
    {
        // Anchor the GR LED's bar top (grBarArea.top, which sits 10 px below
        // compMeter.top to leave room for the "GR" caption) on the LEVEL
        // METER's 0 dB tick - so the threshold-drag triangle's MAX position
        // lines up with the visible "0" mark on the fader scale instead of
        // floating between "0" and "+6".
        // Use the SAME dB-to-Y mapping the level-meter draw uses
        // (faderSlider.getNormalisableRange()) so the GR threshold
        // handle sits on the visible 0 dB tick. Linear -60..+6 was
        // wrong once the level meter moved to the fader's skewed
        // range - handle stayed at the old ~91% position while the
        // visible 0 tick had moved to ~96%.
        const auto& faderRange = faderSlider.getNormalisableRange();
        const float zeroFrac = (float) faderRange.convertTo0to1 (0.0);
        const int zeroY = inputMeterArea.getBottom() - 1
                        - (int) std::lround (zeroFrac * (float) (inputMeterArea.getHeight() - 2));
        constexpr int kGrCaptionReserve = 10;   // matches CompMeterStrip::resized's hasCaptions branch
        const int compTop = zeroY - kGrCaptionReserve;
        auto compRect = faderCompMeterCol
                            .withY (compTop)
                            .withHeight (inputMeterArea.getBottom() - compTop);
        compMeter->setBounds (compRect);
    }
}
} // namespace duskstudio
