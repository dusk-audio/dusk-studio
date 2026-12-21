#include "ConsoleSemantics.h"
#include "CompFacePalette.h"

#include "../AuxSendText.h"
#include "../../engine/CompModeMap.h"
#include "../../foundation/Text.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace duskstudio::console
{
namespace vt = valuetext;

struct ConsoleSemantics::Binding
{
    enum class Write
    {
        none,
        automated,       // a level: begin, value, end, as a drag does
        automatedSwitch, // mute and solo: one value, as a click does
        parameter,
        parameterSwitch,
        radio,           // sets the parameter to radioValue
        focusStrip,
        hook
    };

    enum class Codec
    {
        none,
        fader,
        pan,
        send,
        filter,
        frequency,
        bandGain,
        q,
        comp,
        gate,
        busGain,
        busHpf,
        automationMode,
        masterEqGain,
        masterEqStep,    // a Tube EQ frequency by its step's index
        tapeDial
    };

    Write write = Write::none;
    Codec codec = Codec::none;
    Strip strip = Strip::channel;
    int index = 0;
    AutomationParam control = AutomationParam::FaderDb;
    Parameter parameter;
    float radioValue = 0.0f;
    CompStage stage = CompStage::Strip;
    CompParamId compId = CompParamId::Mix;
    double offValue = 0.0;   // a filter's OFF end
    float shown = 0.0f;      // what the control shows, where a drag starts
};

struct ConsoleSemantics::Entry
{
    SemanticNode node;
    Binding binding;
};

namespace
{
constexpr auto kRelaxed = std::memory_order_relaxed;
using Binding = ConsoleSemantics::Binding;
using Entry = ConsoleSemantics::Entry;
using Write = Binding::Write;
using Codec = Binding::Codec;
using Kind = Parameter::Kind;

constexpr const char* kAutomationModeNames[] { "Off", "Read", "Write", "Touch" };
// Bands count as ChannelStripComponent's rows do: 0 HF to 3 LF.
constexpr const char* kBandNames[] { "HF", "HM", "LM", "LF" };
constexpr ChannelStripParams::EqFreq kBandFreqs[] { ChannelStripParams::EqFreq::Hf, ChannelStripParams::EqFreq::Hm,
                                                    ChannelStripParams::EqFreq::Lm, ChannelStripParams::EqFreq::Lf };
constexpr float kBandFreqMin[] { ChannelStripParams::kHfFreqMin, ChannelStripParams::kHmFreqMin,
                                 ChannelStripParams::kLmFreqMin, ChannelStripParams::kLfFreqMin };
constexpr float kBandFreqMax[] { ChannelStripParams::kHfFreqMax, ChannelStripParams::kHmFreqMax,
                                 ChannelStripParams::kLmFreqMax, ChannelStripParams::kLfFreqMax };

// Read replays the lane, and Touch does until the control is held: then the
// value the audio thread runs is the one shown.
bool automationDrives (int mode, bool touched) noexcept
{
    return mode == (int) AutomationMode::Read || (mode == (int) AutomationMode::Touch && ! touched);
}

float shownLevel (int mode, const std::atomic<bool>& touched, const std::atomic<float>& set,
                  const std::atomic<float>& live, const std::atomic<bool>* surfaceTouched = nullptr) noexcept
{
    const bool held = touched.load (kRelaxed) || (surfaceTouched != nullptr && surfaceTouched->load (kRelaxed));
    return automationDrives (mode, held) ? live.load (kRelaxed) : set.load (kRelaxed);
}

std::string dbText (double db)
{
    return dusk::text::format ("%.1f dB", db);
}

Binding parameterBinding (Parameter parameter, Codec codec = Codec::none)
{
    Binding binding;
    binding.write = Write::parameter;
    binding.parameter = parameter;
    binding.codec = codec;
    return binding;
}

Binding switchBinding (Parameter parameter)
{
    Binding binding;
    binding.write = Write::parameterSwitch;
    binding.parameter = parameter;
    return binding;
}

Binding automatedBinding (Strip strip, int index, AutomationParam control, Codec codec = Codec::none)
{
    Binding binding;
    binding.write = control == AutomationParam::Mute || control == AutomationParam::Solo ? Write::automatedSwitch
                                                                                          : Write::automated;
    binding.strip = strip;
    binding.index = index;
    binding.control = control;
    binding.codec = codec;
    return binding;
}

class Builder
{
public:
    Builder (std::vector<Entry>& out, const std::unordered_map<std::string, Rect>& bounds,
             const vt::CompText& compTextSource)
        : entries (out), frame (bounds), compText (compTextSource) {}

    SemanticNode& add (std::string id, std::string parent, Role role, std::string title, std::string help,
                       Binding binding = {}, unsigned actions = 0)
    {
        Entry entry;
        entry.node.id = std::move (id);
        entry.node.parent = std::move (parent);
        entry.node.role = role;
        entry.node.title = std::move (title);
        entry.node.help = std::move (help);
        entry.node.actions = actions;
        if (const auto it = frame.find (entry.node.id); it != frame.end())
            entry.node.bounds = it->second;
        entry.binding = binding;
        entries.push_back (std::move (entry));
        return entries.back().node;
    }

    SemanticNode& group (std::string id, std::string parent, std::string title, std::string help, int focusTrack = -1)
    {
        Binding binding;
        if (focusTrack >= 0)
        {
            binding.write = Write::focusStrip;
            binding.index = focusTrack;
        }
        return add (std::move (id), std::move (parent), Role::group, std::move (title), std::move (help), binding,
                    focusTrack >= 0 ? (unsigned) Action::focus : 0u);
    }

    SemanticNode& slider (std::string id, std::string parent, std::string title, std::string help, Binding binding,
                          double value, double lo, double hi, double step, std::string text, bool menu = true)
    {
        binding.shown = (float) value;
        unsigned actions = Action::setValue | Action::setValueText;
        actions = actions | Action::increment;
        actions = actions | Action::decrement;
        actions = actions | Action::focus;
        if (menu) actions = actions | Action::showMenu;
        auto& node = add (std::move (id), std::move (parent), Role::slider, std::move (title), std::move (help),
                          binding, actions);
        node.value = value;
        node.minimum = lo;
        node.maximum = hi;
        node.step = step;
        node.valueText = std::move (text);
        return node;
    }

    SemanticNode& switchNode (std::string id, std::string parent, std::string title, std::string help, Binding binding,
                              bool on, std::string text = {})
    {
        auto& node = add (std::move (id), std::move (parent), Role::toggle, std::move (title), std::move (help),
                          binding, (Action::press | Action::toggle) | Action::focus);
        node.checked = on;
        node.value = on ? 1.0 : 0.0;
        node.maximum = 1.0;
        node.step = 1.0;
        node.valueText = text.empty() ? std::string (on ? "On" : "Off") : std::move (text);
        return node;
    }

    SemanticNode& button (std::string id, std::string parent, std::string title, std::string help, bool menu = false)
    {
        Binding binding;
        binding.write = Write::hook;
        unsigned actions = Action::press | Action::focus;
        if (menu) actions = actions | Action::showMenu;
        return add (std::move (id), std::move (parent), Role::button, std::move (title), std::move (help), binding,
                    actions);
    }

    void meter (std::string id, std::string parent, std::string title, std::string help, double value, std::string text,
                bool menu = false)
    {
        auto& node = add (std::move (id), std::move (parent), Role::meter, std::move (title), std::move (help), {},
                          menu ? (unsigned) Action::showMenu : 0u);
        node.value = value;
        node.valueText = std::move (text);
    }

    // A split module header: the group, its status light and its editor.
    void module (const std::string& id, const std::string& parent, const std::string& groupTitle,
                 const std::string& label, Parameter enabledParameter, bool enabled)
    {
        add (id, parent, Role::group, groupTitle,
             "Click the status light to engage " + label + "; click " + label + " to open its editor.", {},
             (unsigned) Action::showMenu);
        switchNode (id + ".enabled", id, label + " enabled", "Toggle " + label + " bypass",
                    switchBinding (enabledParameter), enabled);
        button (id + ".editor", id, "Open " + label + " editor", "Open the " + label + " editor");
    }

    void automationMode (const std::string& id, const std::string& parent, const std::string& title,
                         Parameter parameter, int mode)
    {
        auto& node = add (id, parent, Role::button, title,
                          "Automation mode: Off, Read, Write or Touch. Read replays the recorded ride and locks "
                          "the controls it moves; Write captures them; Touch replays until a control is held.",
                          parameterBinding (parameter, Codec::automationMode),
                          (Action::setValueText | Action::press) | (Action::showMenu | Action::focus));
        node.value = mode;
        node.maximum = 3.0;
        node.step = 1.0;
        node.valueText = kAutomationModeNames[std::clamp (mode, 0, 3)];
    }

    void compKnob (const std::string& id, const std::string& parent, const std::string& title,
                   const std::string& help, Parameter parameter, CompStage stage, CompParamId compId,
                   const CompParams& comp, bool menu)
    {
        const auto& spec = compParamSpec (compId);
        const float value = comp.get (compId);
        auto binding = parameterBinding (parameter, Codec::comp);
        binding.stage = stage;
        binding.compId = compId;
        slider (id, parent, title, help, binding, value, spec.hostMin, spec.hostMax, spec.integer ? 1.0 : 0.0,
                vt::comp (compText, stage, compId, value), menu);
    }

private:
    std::vector<Entry>& entries;
    const std::unordered_map<std::string, Rect>& frame;
    const vt::CompText& compText;
};

void channelEq (Builder& b, const Session& session, const std::string& p, const std::string& tn, int track)
{
    const auto& strip = session.track (track).strip;
    b.module (p + ".eq", p, tn + " EQ enable / type", "EQ", { Kind::eqEnabled, track }, strip.eqEnabled.load (kRelaxed));
    b.button (p + ".eq.graph", p + ".eq", tn + " EQ graph",
              "Show or hide the EQ response graph; with the timeline shown, expand or collapse the EQ controls");
    const auto mode = strip.eqMode();
    const auto type = [&] (const char* name, const char* title, ChannelStripParams::EqMode value)
    {
        auto binding = parameterBinding ({ Kind::eqType, track });
        binding.write = Write::radio;
        binding.radioValue = (float) (int) value;
        auto& node = b.add (p + ".eq." + name, p + ".eq", Role::radio, tn + " " + title,
                            std::string (title) + " voicing", binding, Action::press | Action::focus);
        node.checked = mode == value;
    };
    type ("digital", "Digital EQ", ChannelStripParams::EqMode::Digital);
    type ("eType", "E-Type EQ", ChannelStripParams::EqMode::EType);
    type ("gType", "G-Type EQ", ChannelStripParams::EqMode::GType);

    const auto filter = [&] (bool high)
    {
        const char* side = high ? "low-pass" : "high-pass";
        const std::string id = p + (high ? ".eq.lpf" : ".eq.hpf");
        const bool enabled = (high ? strip.lpfEnabled : strip.hpfEnabled).load (kRelaxed);
        const float freq = (high ? strip.lpfFreq : strip.hpfFreq).load (kRelaxed);
        const double lo = high ? ChannelStripParams::kLpfMinHz : ChannelStripParams::kHpfMinHz;
        const double hi = high ? ChannelStripParams::kLpfMaxHz : ChannelStripParams::kHpfMaxHz;
        auto binding = parameterBinding ({ high ? Kind::lpfFreq : Kind::hpfFreq, track }, Codec::filter);
        binding.offValue = high ? ChannelStripParams::kLpfOffHz : ChannelStripParams::kHpfOffHz;
        // The knob rests on its end stop for a filter a converted session holds past it.
        const double knob = std::clamp ((double) freq, lo, hi);
        b.switchNode (id + ".enabled", p + ".eq", tn + " " + side + " filter enable",
                      high ? "Enable low-pass filter" : "Enable high-pass filter",
                      switchBinding ({ high ? Kind::lpfEnabled : Kind::hpfEnabled, track }), enabled);
        b.slider (id, p + ".eq", tn + " " + side + " filter frequency",
                  high ? "Channel low-pass filter cutoff, in hertz; OFF when fully up."
                       : "Channel high-pass filter cutoff, in hertz; OFF when fully down.",
                  binding, knob, lo, hi, 1.0, vt::filter (enabled, knob, freq, lo, hi));
    };
    filter (false);
    filter (true);

    for (int band = 0; band < 4; ++band)
    {
        const std::string name = kBandNames[band];
        const std::string id = p + ".eq." + dusk::text::toLowerCase (name);
        const std::string title = tn + " " + name;
        const float gain = readParameter (session, { Kind::eqBandGain, track, band });
        const float freq = strip.eqFreq (kBandFreqs[band]).load (kRelaxed);
        b.slider (id + ".gain", p + ".eq", title + " gain", name + " Gain (dB)",
                  parameterBinding ({ Kind::eqBandGain, track, band }, Codec::bandGain), gain,
                  ChannelStripParams::kBandGainMin, ChannelStripParams::kBandGainMax, 0.1, vt::bandGain (gain));
        b.slider (id + ".frequency", p + ".eq", title + " frequency", name + " Frequency (Hz)",
                  parameterBinding ({ Kind::eqBandFreq, track, band }, Codec::frequency), freq, kBandFreqMin[band],
                  kBandFreqMax[band], 1.0, vt::frequency (freq));
        if (band == 1 || band == 2)
        {
            const float q = readParameter (session, { Kind::eqBandQ, track, band });
            b.slider (id + ".q", p + ".eq", title + " Q", name + " Q (bandwidth)",
                      parameterBinding ({ Kind::eqBandQ, track, band }, Codec::q), q, ChannelStripParams::kBandQMin,
                      ChannelStripParams::kBandQMax, 0.01, dusk::text::format ("%.1f", (double) q));
        }
        else
        {
            const bool bell = readParameter (session, { Kind::eqBandBell, track, band }) > 0.5f;
            b.switchNode (id + ".shape", p + ".eq", title + " shape",
                          name + " band shape: shelf, or bell when on",
                          switchBinding ({ Kind::eqBandBell, track, band }), bell, bell ? "Bell" : "Shelf");
        }
    }
}

void compKey (Builder& b, const std::string& strip, const std::string& name, int source, bool listen)
{
    const auto module = strip + ".comp";
    auto& key = b.add (module + ".key", module, Role::text, name + " compressor sidechain",
                       listen ? "SC Listen on" : "SC Listen off", {}, static_cast<unsigned> (Action::showMenu));
    key.valueText = source == ChannelStripParams::kNoKeySource ? "None" : "Track " + std::to_string (source + 1);
}

void channelComp (Builder& b, const Session& session, const std::string& p, const std::string& tn, int track)
{
    const auto& strip = session.track (track).strip;
    const int mode = comp::compModeOf (strip);
    const auto* modeName = compFaceTitle (static_cast<CompressorFace> (mode));
    const auto label = std::string ("COMP - ") + modeName;
    b.module (p + ".comp", p, label + " module", label,
              { Kind::compEnabled, track }, strip.compEnabled.load (kRelaxed));
    b.button (p + ".comp.mode", p + ".comp", tn + " compressor mode", "Opto, FET, VCA or Digital", true).valueText
        = modeName;
    compKey (b, p, tn, strip.compKeySource.load (kRelaxed), strip.compKeyListen.load (kRelaxed));
    const auto knob = [&] (const char* name, const char* title, const char* help, CompParamId id, bool learn)
    {
        b.compKnob (p + ".comp." + name, p + ".comp", tn + " " + title, help, { Kind::compParam, track, (int) id },
                    CompStage::Strip, id, strip.comp, learn);
    };
    if (mode == comp::kOptoMode)
    {
        knob ("peakReduction", "peak reduction",
              "Peak reduction of the optical compressor. Double-click returns to the default.",
              CompParamId::OptoPeakReduction, true);
        knob ("optoGain", "opto gain", "Gain after the optical cell. Double-click returns to unity.",
              CompParamId::OptoGain, true);
        const bool limit = strip.comp.get (CompParamId::OptoLimit) > 0.5f;
        b.switchNode (p + ".comp.limit", p + ".comp", tn + " compress / limit", "Switch between Compress and Limit",
                      switchBinding ({ Kind::compParam, track, (int) CompParamId::OptoLimit }), limit,
                      limit ? "LIMIT" : "COMPRESS");
    }
    else if (mode == comp::kFetMode)
    {
        knob ("fetInput", "FET input", "Input drive into the FET compressor. Double-click returns to the default.",
              CompParamId::FetInput, true);
        knob ("fetAttack", "FET attack", "Attack; higher is faster.", CompParamId::FetAttack, false);
        knob ("fetRelease", "FET release", "Release; higher is faster.", CompParamId::FetRelease, false);
        knob ("fetOutput", "FET output", "Output gain (dB)", CompParamId::FetOutput, true);
        knob ("fetRatio", "FET ratio",
              "FET compressor ratio: 4 to 1, 8 to 1, 12 to 1, 20 to 1, or All-buttons-in mode.",
              CompParamId::FetRatio, false);
    }
    else if (mode == comp::kDigitalMode)
    {
        knob ("digitalThreshold", "Digital threshold", "Digital compressor threshold (dB)", CompParamId::DigitalThreshold, true);
        knob ("digitalRatio", "Digital ratio", "Compression ratio", CompParamId::DigitalRatio, false);
        knob ("digitalOutput", "Digital output", "Output gain (dB)", CompParamId::DigitalOutput, true);
    }
    else
    {
        knob ("vcaThreshold", "VCA threshold", "VCA compressor threshold. Double-click returns to the default.",
              CompParamId::VcaThreshold, true);
        knob ("vcaCompression", "VCA compression", "Compression, read as the ratio it sets.",
              CompParamId::VcaCompression, false);
        knob ("vcaOutput", "VCA output", "Output gain (dB)", CompParamId::VcaOutput, true);
    }
}

void channelStrip (Builder& b, const Session& session, const ConsoleModel& model, int track)
{
    const auto& source = session.track (track);
    const auto& strip = source.strip;
    const std::string tn = "Track " + std::to_string (track + 1);
    const std::string p = "track." + std::to_string (track);
    const int mode = source.automationMode.load (kRelaxed);
    const bool readLocked = mode == (int) AutomationMode::Read;

    b.group (p, {}, tn, "Channel strip for track " + std::to_string (track + 1), track);
    b.button (p + ".name", p, tn + " name", "Double-click to rename, right-click for colour", true).valueText
        = source.name;
    b.button (p + ".io", p, tn + " input and output", "Track mode, inputs and MIDI routing");
    b.switchNode (p + ".monitor", p, tn + " input monitor", "Input monitor: hear the input through the strip",
                  switchBinding ({ Kind::inputMonitor, track }), source.inputMonitor.load (kRelaxed));
    auto& arm = b.button (p + ".arm", p, tn + " record arm",
                          "Record arm - press REC on the transport to capture this input");
    arm.role = Role::toggle;
    arm.checked = source.recordArmed.load (kRelaxed);
    arm.valueText = *arm.checked ? "On" : "Off";

    // PRINT becomes FREEZE on a MIDI track or one with recordings.
    const bool frozen = source.frozen.load (kRelaxed);
    const bool freeze = frozen || source.mode.load (kRelaxed) == (int) Track::Mode::Midi || ! source.regions.empty();
    if (freeze)
        b.button (p + ".print", p, tn + (frozen ? " unfreeze track" : " freeze track"),
                  frozen ? "Unfreeze this track to edit it again."
                         : "Render this track to audio and bypass its DSP to free CPU.");
    else
        b.switchNode (p + ".print", p, tn + " print effects on record",
                      "PRINT records the signal after the insert, gate, EQ and compressor.",
                      switchBinding ({ Kind::printEffects, track }), source.printEffects.load (kRelaxed));
    b.button (p + ".insert", p, tn + " insert slot", "Open the insert's editor, or pick an insert", true);

    const auto gate = p + ".gate";
    b.group (gate, p, tn + " gate", "Noise gate before the track EQ.");
    b.switchNode (gate + ".in", gate, tn + " gate in", "Engage or bypass the noise gate.",
                  switchBinding ({ Kind::gateEnabled, track }), strip.gateEnabled.load (std::memory_order_acquire));
    const double threshold = strip.gateThresholdDb.load (kRelaxed);
    const double attack = strip.gateAttackMs.load (kRelaxed);
    const double release = strip.gateReleaseMs.load (kRelaxed);
    b.slider (gate + ".threshold", gate, tn + " gate threshold", "Level in dBFS that opens the gate.",
              parameterBinding ({ Kind::gateThresholdDb, track }, Codec::gate),
              threshold, StripGate::kMinThresholdDb, StripGate::kMaxThresholdDb, 0.5, dbText (threshold), false);
    b.slider (gate + ".attack", gate, tn + " gate attack", "Time in milliseconds to open 90 percent.",
              parameterBinding ({ Kind::gateAttackMs, track }, Codec::gate),
              attack, StripGate::kMinAttackMs, StripGate::kMaxAttackMs, 0.1,
              dusk::text::format ("%.1f ms", attack), false);
    b.slider (gate + ".release", gate, tn + " gate release", "Time in milliseconds to close by 20 dB.",
              parameterBinding ({ Kind::gateReleaseMs, track }, Codec::gate),
              release, StripGate::kMinReleaseMs, StripGate::kMaxReleaseMs, 1.0,
              dusk::text::format ("%.0f ms", release), false);

    channelEq (b, session, p, tn, track);
    channelComp (b, session, p, tn, track);

    b.module (p + ".aux", p, "AUX module", "AUX", { Kind::auxSendsEnabled, track },
              ! strip.auxSendsBypassed.load (kRelaxed));
    for (int send = 0; send < ChannelStripParams::kNumAuxSends; ++send)
    {
        const auto control = (AutomationParam) ((int) AutomationParam::AuxSend1 + send);
        const float db = shownLevel (mode, strip.auxSendTouched[(size_t) send], strip.auxSendDb[(size_t) send],
                                     strip.liveAuxSendDb[(size_t) send]);
        const double knob = std::max ((double) db, kAuxSendKnobOffDb);
        auto& node = b.slider (p + ".aux.send" + std::to_string (send + 1), p + ".aux",
                               tn + " aux " + std::to_string (send + 1) + " send",
                               "Send level to aux " + std::to_string (send + 1) + "; OFF at the bottom",
                               automatedBinding (Strip::channel, track, control, Codec::send), knob,
                               kAuxSendKnobOffDb, ChannelStripParams::kAuxSendMaxDb, 0.1, vt::send (db));
        node.enabled = ! readLocked;
    }

    const float pan = shownLevel (mode, strip.panTouched, strip.pan, strip.livePan);
    b.slider (p + ".pan", p, tn + " pan", "Stereo pan; L100 to R100, C is centre.",
              automatedBinding (Strip::channel, track, AutomationParam::Pan, Codec::pan), pan, -1.0, 1.0, 0.01,
              vt::pan (pan)).enabled = ! readLocked;
    const float fader = displayedFaderDb (source);
    b.slider (p + ".fader", p, tn + " fader", "Channel level in decibels; double-click to reset to 0 dB.",
              automatedBinding (Strip::channel, track, AutomationParam::FaderDb, Codec::fader), fader,
              ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb, 0.1, vt::fader (fader)).enabled
        = ! readLocked;
    const bool mute = readLocked ? strip.liveMute.load (kRelaxed) : strip.mute.load (kRelaxed);
    const bool solo = readLocked ? strip.liveSolo.load (kRelaxed) : strip.solo.load (kRelaxed);
    b.switchNode (p + ".mute", p, tn + " mute", "Mute (M) - silences this channel at the master",
                  automatedBinding (Strip::channel, track, AutomationParam::Mute), mute).enabled = ! readLocked;
    b.switchNode (p + ".solo", p, tn + " solo",
                  "Solo (S) - when any channel is soloed, only soloed channels are heard",
                  automatedBinding (Strip::channel, track, AutomationParam::Solo), solo).enabled = ! readLocked;
    b.switchNode (p + ".phase", p, tn + " phase invert", "Polarity invert - flips the input signal's polarity",
                  switchBinding ({ Kind::phaseInvert, track }), strip.phaseInvert.load (kRelaxed));
    for (int bus = 0; bus < ChannelStripParams::kNumBuses; ++bus)
        b.switchNode (p + ".bus" + std::to_string (bus + 1), p,
                      tn + " bus " + std::to_string (bus + 1) + " assign",
                      "Route post-fader signal to BUS " + std::to_string (bus + 1),
                      switchBinding ({ Kind::busAssign, track, bus }), strip.busAssign[(size_t) bus].load (kRelaxed));
    b.automationMode (p + ".automation", p, tn + " automation mode", { Kind::automationMode, track }, mode);

    const auto& shown = model.channel (track);
    b.meter (p + ".meter", p, tn + " level", "The strip's level meter and its peak hold", shown.meterL.peak,
             shown.peakReadout.text);
    b.meter (p + ".gr", p, tn + " gain reduction", "The compressor's gain reduction", shown.reduction.grDb,
             dbText (shown.reduction.grDb));
}

void outputComp (Builder& b, const std::string& p, const std::string& who, Parameter enabled, bool on,
                 Kind param, int index, CompStage stage, const CompParams& comp)
{
    b.module (p + ".comp", p, "COMP module", "COMP", enabled, on);
    const auto knob = [&] (const char* name, const char* title, const char* help, CompParamId id)
    {
        b.compKnob (p + ".comp." + name, p + ".comp", who + " compressor " + title, help, { param, index, (int) id },
                    stage, id, comp, false);
    };
    knob ("threshold", "threshold", "Compressor threshold. Double-click returns to the default.",
          CompParamId::BusThreshold);
    knob ("attack", "attack", "Compressor attack (stepped).", CompParamId::BusAttack);
    knob ("release", "release", "Compressor release (stepped).", CompParamId::BusRelease);
    knob ("makeup", "makeup", "Compressor make-up gain.", CompParamId::BusMakeup);
    knob ("ratio", "ratio", "Compressor ratio (stepped).", CompParamId::BusRatio);
}

void busStrip (Builder& b, const Session& session, const ConsoleModel& model, int bus)
{
    const auto& source = session.bus (bus);
    const auto& strip = source.strip;
    const std::string bn = "Bus " + std::to_string (bus + 1);
    const std::string p = "bus." + std::to_string (bus);
    const int mode = strip.automationMode.load (kRelaxed);
    const bool readLocked = mode == (int) AutomationMode::Read;

    b.group (p, {}, bn, "Bus strip " + std::to_string (bus + 1));
    b.button (p + ".name", p, bn + " name", "Double-click to rename, right-click for colour", true).valueText
        = source.name;
    b.module (p + ".eq", p, "EQ module", "EQ", { Kind::busEqEnabled, bus }, strip.eqEnabled.load (kRelaxed));
    const auto gain = [&] (const char* name, const char* title, const char* help, int band)
    {
        const float db = readParameter (session, { Kind::busEqGain, bus, band });
        b.slider (p + ".eq." + name, p + ".eq", bn + " " + title, help,
                  parameterBinding ({ Kind::busEqGain, bus, band }, Codec::busGain), db, -9.0, 9.0, 0.01,
                  dusk::text::format ("%.1f", (double) db));
    };
    gain ("lf", "EQ low shelf gain", "Bus EQ low shelf @ 300 Hz (-9..+9 dB).", 0);
    gain ("mid", "EQ mid bell gain", "Bus EQ mid bell @ 800 Hz, Q 0.7 (-9..+9 dB).", 1);
    gain ("hf", "EQ high shelf gain", "Bus EQ high shelf @ 2 kHz (-9..+9 dB).", 2);
    const float hpf = readParameter (session, { Kind::busHpf, bus });
    auto hpfBinding = parameterBinding ({ Kind::busHpf, bus }, Codec::busHpf);
    hpfBinding.offValue = BusParams::kHpfOffHz;
    b.slider (p + ".eq.hpf", p + ".eq", bn + " high-pass filter frequency",
              "Bus high-pass filter corner, in hertz; OFF when fully down.", hpfBinding, hpf, BusParams::kHpfMinHz,
              BusParams::kHpfMaxHz, 1.0,
              hpf <= BusParams::kHpfOffHz + 0.5f ? std::string ("OFF") : vt::frequency (hpf));

    outputComp (b, p, bn, { Kind::busCompEnabled, bus }, strip.compEnabled.load (kRelaxed), Kind::busCompParam, bus,
                CompStage::Bus, strip.comp);
    compKey (b, p, bn, strip.compKeySource.load (kRelaxed), strip.compKeyListen.load (kRelaxed));

    const float pan = shownLevel (mode, strip.panTouched, strip.pan, strip.livePan);
    b.slider (p + ".pan", p, bn + " pan", "Bus pan; L100 to R100, C is centre.",
              automatedBinding (Strip::bus, bus, AutomationParam::Pan, Codec::pan), pan, -1.0, 1.0, 0.01,
              vt::pan (pan)).enabled = ! readLocked;
    const float fader = displayedFaderDb (strip);
    b.slider (p + ".fader", p, bn + " fader", "Bus level in decibels; double-click to reset to 0 dB.",
              automatedBinding (Strip::bus, bus, AutomationParam::FaderDb, Codec::fader), fader,
              ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb, 0.1, vt::fader (fader)).enabled
        = ! readLocked;
    // M and S open MIDI learn on a right-click.
    auto& mute = b.switchNode (p + ".mute", p, bn + " mute", "Mute this bus",
                               automatedBinding (Strip::bus, bus, AutomationParam::Mute),
                               readLocked ? strip.liveMute.load (kRelaxed) : strip.mute.load (kRelaxed));
    mute.enabled = ! readLocked;
    mute.actions = mute.actions | Action::showMenu;
    auto& solo = b.switchNode (p + ".solo", p, bn + " solo", "Solo this bus", switchBinding ({ Kind::busSolo, bus }),
                               strip.solo.load (kRelaxed));
    solo.actions = solo.actions | Action::showMenu;
    b.automationMode (p + ".automation", p, bn + " automation mode", { Kind::busAutomationMode, bus }, mode);
    const auto& shown = model.bus (bus);
    b.meter (p + ".meter", p, bn + " level", "The bus's output meter and its peak hold",
             std::max (shown.meterL.peak, shown.meterR.peak), shown.peakReadout.text);
    b.meter (p + ".gr", p, bn + " gain reduction", "The compressor's gain reduction", shown.reduction.grDb,
             dbText (shown.reduction.grDb));
}

void masterEq (Builder& b, const Session& session, const std::string& p)
{
    static constexpr const char* kTitles[] { "Master EQ low boost", "Master EQ low attenuation",
                                             "Master EQ low frequency", "Master EQ high boost",
                                             "Master EQ high boost frequency", "Master EQ high attenuation",
                                             "Master EQ high attenuation frequency" };
    static constexpr const char* kHelp[] {
        "Tube EQ low shelf boost, 0 to 10. Right-click for MIDI Learn.",
        "Tube EQ low shelf attenuation, 0 to 10.",
        "Tube EQ low frequency: 20, 30, 60 or 100 Hz.",
        "Tube EQ high boost, 0 to 10. Right-click for MIDI Learn.",
        "Tube EQ high boost frequency, 3k to 16k.",
        "Tube EQ high attenuation, 0 to 10.",
        "Tube EQ high attenuation frequency: 5k, 10k or 20k."
    };
    for (int control = 0; control < (int) MasterEqControl::count; ++control)
    {
        const auto which = (MasterEqControl) control;
        const Parameter parameter { Kind::masterEqControl, 0, control };
        const float stored = readParameter (session, parameter);
        const auto id = p + ".eq." + masterEqName (which);
        const bool learn = which == MasterEqControl::lfBoost || which == MasterEqControl::hfBoost;
        const std::string group = p + ".eq";
        int steps = 0;
        if (masterEqSteps (which, steps) != nullptr)
            b.slider (id, group, kTitles[control], kHelp[control], parameterBinding (parameter, Codec::masterEqStep),
                      masterEqNearestStep (which, stored), 0.0, steps - 1, 1.0, vt::masterEqFrequency (stored), learn);
        else
            b.slider (id, group, kTitles[control], kHelp[control], parameterBinding (parameter, Codec::masterEqGain),
                      stored, 0.0, 10.0, 0.1, dusk::text::format ("%.1f", (double) stored), learn);
    }
}

void masterTape (Builder& b, const Session& session, const std::string& p, const TapeBinding& tape)
{
    const std::string g = p + ".tape";
    b.module (g, p, "TAPE module", "TAPE", { Kind::masterTapeEnabled },
              session.master().tapeEnabled.load (kRelaxed));
    b.button (g + ".expand", g, "Show tape controls", "Show or hide the tape controls on the strip");
    if (! tape.complete()) return;

    const auto read = [&] (int index) { return readParameter (session, { Kind::masterTapeParam, 0, index }, &tape); };
    const bool automaticBias = read (tape.autoBias) >= 0.5f;
    const bool american = tape.american (read (tape.machine));
    const auto machine = [&] (const char* name, const char* title, bool wantAmerican)
    {
        auto binding = parameterBinding ({ Kind::masterTapeParam, 0, tape.machine });
        binding.write = Write::radio;
        binding.radioValue = tape.params[(std::size_t) tape.machine].enumValues[wantAmerican ? 1u : 0u];
        auto& node = b.add (g + "." + name, g, Role::radio, title, "Pick the deck Tape Machine 2 models", binding,
                            Action::press | Action::focus);
        node.checked = american == wantAmerican;
    };
    machine ("swiss", "Swiss tape machine", false);
    machine ("american", "American tape machine", true);

    const auto dial = [&] (const char* name, const char* title, const char* help, int index)
    {
        const auto& param = tape.params[(std::size_t) index];
        const float value = read (index);
        auto binding = parameterBinding ({ Kind::masterTapeParam, 0, index }, Codec::tapeDial);
        return &b.slider (g + "." + name, g, title, help, binding, value, param.minValue, param.maxValue, 0.1,
                          vt::tapeDial (tape, index, automaticBias, value), false);
    };
    dial ("input", "Tape input gain", "Drive into the tape.", tape.input);
    dial ("bias", "Tape bias", "Bias as an offset from the tape's default; held while AUTO BIAS is on.", tape.bias)
        ->enabled = ! automaticBias;
    dial ("output", "Tape output gain", "Level off the tape; with the gains linked it moves the input the other way.",
          tape.output);

    b.button (g + ".speed", g, "Tape speed in inches per second",
              "15* means the Swiss deck is running at 15 IPS while 3.75 IPS is stored.", true).valueText
        = vt::tapeSpeed (tape, read (tape.speed), american);
    b.switchNode (g + ".link", g, "Tape gain link", "Link input and output gain in opposite directions.",
                  switchBinding ({ Kind::masterTapeParam, 0, tape.link }), read (tape.link) >= 0.5f);
    b.switchNode (g + ".autoBias", g, "Tape automatic bias", "Set bias automatically from the tape type and speed.",
                  switchBinding ({ Kind::masterTapeParam, 0, tape.autoBias }), automaticBias);
}

void masterStrip (Builder& b, const Session& session, const ConsoleModel& model, const TapeBinding& tape)
{
    const auto& params = session.master();
    const std::string p = "master";
    const int mode = params.automationMode.load (kRelaxed);
    const bool readLocked = mode == (int) AutomationMode::Read;
    b.group (p, {}, "Master", "Master strip");
    b.module (p + ".eq", p, "EQ module", "EQ", { Kind::masterEqEnabled }, params.eqEnabled.load (kRelaxed));
    masterEq (b, session, p);
    outputComp (b, p, "Master", { Kind::masterCompEnabled }, params.compEnabled.load (kRelaxed), Kind::masterCompParam,
                0, CompStage::Bus, params.comp);
    masterTape (b, session, p, tape);
    const float fader = displayedFaderDb (params);
    b.slider (p + ".fader", p, "Master fader", "Master level in decibels; double-click to reset to 0 dB.",
              automatedBinding (Strip::master, 0, AutomationParam::FaderDb, Codec::fader), fader,
              ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb, 0.1, vt::fader (fader)).enabled
        = ! readLocked;
    b.switchNode (p + ".mute", p, "Master mute", "Mute the master output", switchBinding ({ Kind::masterMute }),
                  params.mute.load (kRelaxed));
    const bool mono = params.monoSum.load (kRelaxed);
    b.switchNode (p + ".mono", p, "Master mono", "Fold the master to mono", switchBinding ({ Kind::masterMono }), mono,
                  mono ? "MONO" : "STEREO");
    b.automationMode (p + ".automation", p, "Master automation mode", { Kind::masterAutomationMode }, mode);
    const auto& shown = model.master();
    b.meter (p + ".meter", p, "Master level", "The master's output meter and its peak hold",
             std::max (shown.meterL.peak, shown.meterR.peak), shown.peakReadout.text);
    b.meter (p + ".gr", p, "Master gain reduction", "The compressor's gain reduction", shown.reduction.grDb,
             dbText (shown.reduction.grDb));
}

void auxLane (Builder& b, const Session& session, int lane)
{
    const auto& params = session.auxLane (lane).params;
    const std::string an = "Aux " + std::to_string (lane + 1);
    const std::string p = "aux." + std::to_string (lane);
    b.group (p, {}, an, "Aux send/return lane " + std::to_string (lane + 1));
    const float level = params.returnLevelDb.load (kRelaxed);
    b.slider (p + ".return", p, an + " return fader", "Return level in decibels",
              parameterBinding ({ Kind::auxReturnLevel, lane }, Codec::fader), level, ChannelStripParams::kFaderMinDb,
              ChannelStripParams::kFaderMaxDb, 0.1, vt::fader (level));
    b.switchNode (p + ".mute", p, an + " mute", "Mute this aux return", switchBinding ({ Kind::auxMute, lane }),
                  params.mute.load (kRelaxed));
    for (int slot = 0; slot < AuxLaneParams::kMaxLanePlugins; ++slot)
        b.button (p + ".slot" + std::to_string (slot + 1), p, an + " plugin slot " + std::to_string (slot + 1),
                  "Open the plug-in in this slot, or pick one", true);
}

// Text typed or spoken for a control, as the value its codec reads.
std::optional<double> parse (const Binding& binding, const vt::CompText& compText, const TapeBinding& tape,
                             const std::string& text)
{
    switch (binding.codec)
    {
        case Codec::fader: return vt::faderFromText (text);
        case Codec::pan: return vt::panFromText (text);
        case Codec::send: return vt::sendFromText (text);
        case Codec::filter:
        case Codec::busHpf: return vt::frequencyFromText (text, binding.offValue);
        case Codec::frequency: return vt::frequencyFromText (text, 0.0);
        case Codec::masterEqStep:
        {
            const double hz = vt::frequencyFromText (text, 0.0);
            if (! std::isfinite (hz) || hz <= 0.0) return std::nullopt;
            return (double) masterEqNearestStep ((MasterEqControl) binding.parameter.sub, (float) hz);
        }
        case Codec::tapeDial:
            if (const auto v = vt::tapeDialFromText (tape, binding.parameter.sub, text)) return (double) *v;
            return std::nullopt;
        case Codec::bandGain:
        case Codec::q:
        case Codec::gate:
        case Codec::busGain:
        case Codec::masterEqGain:
        {
            const auto trimmed = dusk::text::trim (text);
            const char* start = trimmed.c_str() + (! trimmed.empty() && trimmed.front() == '+' ? 1 : 0);
            char* end = nullptr;
            const double v = std::strtod (start, &end);
            if (end == start || ! std::isfinite (v)) return std::nullopt;
            return v;
        }
        case Codec::comp:
            if (const auto v = vt::compFromText (compText, binding.stage, binding.compId, text)) return (double) *v;
            return std::nullopt;
        case Codec::automationMode:
        {
            const auto lower = dusk::text::toLowerCase (dusk::text::trim (text));
            for (int i = 0; i < 4; ++i)
                if (lower == dusk::text::toLowerCase (kAutomationModeNames[i])) return (double) i;
            return std::nullopt;
        }
        case Codec::none: break;
    }
    return std::nullopt;
}
} // namespace

ConsoleSemantics::ConsoleSemantics (const Session& s, const ConsoleModel& m, ConsoleController& c)
    : session (s), model (m), controller (c) {}

std::vector<ConsoleSemantics::Entry> ConsoleSemantics::build() const
{
    std::vector<Entry> entries;
    entries.reserve (1400);
    Builder b (entries, frameBounds, hooks.compText);
    for (int track = 0; track < SessionLayout::kNumTracks; ++track)
        channelStrip (b, session, model, track);
    for (int bus = 0; bus < SessionLayout::kNumBuses; ++bus)
        busStrip (b, session, model, bus);
    masterStrip (b, session, model, controller.tape());
    for (int lane = 0; lane < Session::kNumAuxLanes; ++lane)
        auxLane (b, session, lane);
    return entries;
}

std::vector<SemanticNode> ConsoleSemantics::nodes() const
{
    std::vector<SemanticNode> out;
    for (auto& entry : build())
        out.push_back (std::move (entry.node));
    return out;
}

std::optional<SemanticNode> ConsoleSemantics::find (const std::string& id) const
{
    for (auto& entry : build())
        if (entry.node.id == id) return std::move (entry.node);
    return std::nullopt;
}

std::optional<SemanticNode> ConsoleSemantics::findByTitle (const std::string& title) const
{
    for (auto& entry : build())
        if (entry.node.title == title) return std::move (entry.node);
    return std::nullopt;
}

ActionResult ConsoleSemantics::write (const Entry& entry, double value)
{
    const auto& binding = entry.binding;
    const auto& node = entry.node;
    if (! std::isfinite (value)) return ActionResult::badValue;
    if (node.maximum > node.minimum) value = std::clamp (value, node.minimum, node.maximum);
    auto amount = (float) value;
    // The send's bottom stop is OFF, stored as the strip stores it.
    if (binding.codec == Codec::send && auxSendIsOff (value)) amount = ChannelStripParams::kAuxSendOffDb;
    if (binding.codec == Codec::masterEqStep)
    {
        int count = 0;
        const float* steps = masterEqSteps ((MasterEqControl) binding.parameter.sub, count);
        if (steps == nullptr) return ActionResult::badValue;
        amount = steps[std::clamp ((int) std::lround (value), 0, count - 1)];
    }
    switch (binding.write)
    {
        case Write::automated:
            controller.submit (Command::setControlOf (binding.strip, binding.index, binding.control, Gesture::begin,
                                                      binding.shown));
            controller.submit (Command::setControlOf (binding.strip, binding.index, binding.control, Gesture::value,
                                                      amount));
            controller.submit (Command::setControlOf (binding.strip, binding.index, binding.control, Gesture::end));
            return ActionResult::done;
        case Write::automatedSwitch:
            controller.submit (Command::setControlOf (binding.strip, binding.index, binding.control, Gesture::value,
                                                      value >= 0.5 ? 1.0f : 0.0f));
            return ActionResult::done;
        case Write::parameter:
        case Write::parameterSwitch:
            controller.submit (Command::setParameterOf (binding.parameter, amount));
            return ActionResult::done;
        case Write::radio:
        case Write::focusStrip:
        case Write::hook:
        case Write::none:
            break;
    }
    return ActionResult::unsupported;
}

ActionResult ConsoleSemantics::perform (const std::string& id, std::uint64_t generation, Action action, double value,
                                        const std::string& text)
{
    if (generation != windowGeneration) return ActionResult::staleGeneration;
    const auto entries = build();
    const auto it = std::find_if (entries.begin(), entries.end(), [&id] (const Entry& e) { return e.node.id == id; });
    if (it == entries.end()) return ActionResult::unknownNode;
    if (blocked) return ActionResult::blocked;
    const auto& entry = *it;
    if (! offers (entry.node.actions, action)) return ActionResult::unsupported;
    if (! entry.node.enabled) return ActionResult::disabled;
    const auto& binding = entry.binding;

    switch (action)
    {
        case Action::setValue:
            return write (entry, value);
        case Action::setValueText:
        {
            const auto parsed = parse (binding, hooks.compText, controller.tape(), text);
            if (! parsed) return ActionResult::badValue;
            return write (entry, *parsed);
        }
        case Action::increment:
        case Action::decrement:
        {
            const double step = entry.node.step > 0.0 ? entry.node.step
                                                      : (entry.node.maximum - entry.node.minimum) / 100.0;
            return write (entry, entry.node.value + (action == Action::increment ? step : -step));
        }
        case Action::toggle:
            return write (entry, entry.node.checked.value_or (false) ? 0.0 : 1.0);
        case Action::press:
            if (binding.write == Write::radio)
            {
                controller.submit (Command::setParameterOf (binding.parameter, binding.radioValue));
                return ActionResult::done;
            }
            if (entry.node.role == Role::toggle && binding.write != Write::hook)
                return write (entry, entry.node.checked.value_or (false) ? 0.0 : 1.0);
            return hooks.press && hooks.press (id) ? ActionResult::done : ActionResult::unsupported;
        case Action::showMenu:
            return hooks.showMenu && hooks.showMenu (id) ? ActionResult::done : ActionResult::unsupported;
        case Action::focus:
        {
            const auto dot = id.find ('.', 6);
            if (id.rfind ("track.", 0) == 0)
            {
                const int track = std::atoi (id.substr (6, dot == std::string::npos ? std::string::npos : dot - 6).c_str());
                controller.submit ({ Command::Kind::focusStrip, track, false });
            }
            return ActionResult::done;
        }
    }
    return ActionResult::unsupported;
}
} // namespace duskstudio::console
