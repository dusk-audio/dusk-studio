#include "ConsoleTooltips.h"

#include "ValueText.h"
#include "../../session/CompParams.h"

#include <charconv>
#include <iterator>
#include <optional>
#include <string>

namespace duskstudio::console
{
namespace
{
using namespace std::string_view_literals;
constexpr auto kRelaxed = std::memory_order_relaxed;

constexpr const char* kEqHeader = "Click the status light to bypass/engage EQ; click EQ to open the editor; "
                                  "right-click for the EQ menu.";
constexpr const char* kCompHeader = "Click the status light to bypass/engage compression; click COMP to open the "
                                    "editor; right-click for the COMP menu.";
constexpr const char* kCompMode = "Compressor mode: click to pick Opto, FET, VCA or Digital. Each mode keeps its own settings.";
constexpr const char* kSidechain = "Sidechain: click to pick the track that drives this compressor, or None; red "
                                   "while a track feeds it. SC Listen plays what the detector hears.";
constexpr const char* kThresholdTail = " Double-click returns to the default.";

enum class Owner
{
    channel,
    bus,
    master
};

struct Target
{
    Owner strip = Owner::channel;
    int index = 0;
    std::string_view control;
};

bool takePrefix (std::string_view& text, std::string_view prefix) noexcept
{
    if (text.substr (0, prefix.size()) != prefix) return false;
    text.remove_prefix (prefix.size());
    return true;
}

bool takeSuffix (std::string_view& text, std::string_view suffix) noexcept
{
    if (text.size() < suffix.size() || text.substr (text.size() - suffix.size()) != suffix) return false;
    text.remove_suffix (suffix.size());
    return true;
}

// A strip index and the dot after it, which a prefix of "track." or "bus." leaves.
std::optional<int> takeIndex (std::string_view& text, int count) noexcept
{
    int index = -1;
    const auto* end = text.data() + text.size();
    const auto parsed = std::from_chars (text.data(), end, index);
    if (parsed.ec != std::errc {} || parsed.ptr == end || *parsed.ptr != '.' || index < 0 || index >= count)
        return std::nullopt;
    text.remove_prefix (static_cast<std::size_t> (parsed.ptr - text.data()) + 1);
    return index;
}

std::optional<Target> parse (std::string_view id) noexcept
{
    Target target;
    if (takePrefix (id, "track."sv))
    {
        const auto index = takeIndex (id, SessionLayout::kNumTracks);
        if (! index) return std::nullopt;
        target = { Owner::channel, *index, {} };
    }
    else if (takePrefix (id, "bus."sv))
    {
        const auto index = takeIndex (id, SessionLayout::kNumBuses);
        if (! index) return std::nullopt;
        target = { Owner::bus, *index, {} };
    }
    else if (takePrefix (id, "master."sv))
        target = { Owner::master, 0, {} };
    else
        return std::nullopt;
    takeSuffix (id, ".value"sv);
    target.control = id;
    return target;
}

// The 1-based number a control id ends with, "aux.send3" -> 3, within 1..count.
int trailingNumber (std::string_view text, std::string_view prefix, int count) noexcept
{
    if (! takePrefix (text, prefix) || text.size() != 1) return 0;
    const int n = text.front() - '0';
    return n >= 1 && n <= count ? n : 0;
}

// The plug-in's text for each step of a stepped control, or for the two ends of one
// that turns.
std::string steps (const valuetext::CompText& source, CompStage stage, CompParamId id, std::string_view separator)
{
    const auto& spec = compParamSpec (id);
    std::string out;
    const auto add = [&] (float value)
    {
        if (! out.empty()) out.append (separator);
        out += valuetext::comp (source, stage, id, value);
    };
    if (spec.integer)
        for (float value = spec.hostMin; value <= spec.hostMax; value += 1.0f) add (value);
    else
    {
        add (spec.hostMin);
        add (spec.hostMax);
    }
    return out;
}

std::string printText (const Track& track)
{
    const bool frozen = track.frozen.load (kRelaxed);
    const bool midi = track.mode.load (kRelaxed) == static_cast<int> (Track::Mode::Midi);
    if (! track.printButtonFreezes())
        return "PRINT - when on, the recorded WAV captures the signal after the insert, gate, EQ and comp, and the "
               "take plays back past them. Off = clean input recorded; effects only at playback."
             + stripSettingsText (track);
    const std::string what = midi ? "instrument + EQ + comp" : "insert + EQ + comp";
    if (frozen)
        return "FROZEN - the " + what + " are rendered to audio and bypassed to free CPU. Click to unfreeze and edit "
               "again.";
    return "FREEZE - render this track (" + what + ") to audio and bypass that DSP to free CPU. Click again to "
           "unfreeze." + stripSettingsText (track);
}

std::string insertText (const StripResidue& residue)
{
    if (residue.insertLoading)
        return "The soundfont is loading. Wait for loading to finish before rendering.";
    if (residue.insertMenu.restoreFailed)
        return "This plug-in is offline after a restore or reactivation failure. Its saved reference and state will "
               "be preserved. Right-click to replace or remove it.";
    if (residue.insertMenu.native)
        return "Click to toggle the plug-in editor; right-click for Replace / Remove.";
    return "Empty: click to pick a built-in unit or a plugin (VST3 / CLAP / LV2 / AU), or an External Hardware "
           "Insert. Loaded insert: click to toggle the editor; right-click for Replace / Remove. Hardware insert: "
           "click to open the routing editor.";
}

std::string eqGraphText (const TooltipView& view)
{
    if (view.timelineShown) return view.eqControlsExpanded ? "Collapse EQ controls" : "Expand EQ controls";
    return view.eqGraphShown ? "Hide EQ response graph" : "Show EQ response graph";
}

std::string bandText (std::string_view control)
{
    static constexpr std::string_view kIds[] { "hf", "hm", "lm", "lf" };
    static constexpr const char* kNames[] { "HF", "HM", "LM", "LF" };
    for (std::size_t band = 0; band < std::size (kIds); ++band)
    {
        auto rest = control;
        if (! takePrefix (rest, kIds[band]) || ! takePrefix (rest, "."sv)) continue;
        const std::string name = kNames[band];
        if (rest == "gain"sv) return name + " Gain (dB)";
        if (rest == "frequency"sv) return name + " Frequency (Hz)";
        if (rest == "q"sv) return name + " Q (bandwidth)";
    }
    return {};
}

std::string channelCompText (std::string_view name, const valuetext::CompText& compText)
{
    static constexpr auto stage = CompStage::Strip;
    if (name == "peakReduction"sv) return std::string ("Peak reduction of the optical compressor.") + kThresholdTail;
    if (name == "optoGain"sv) return "Gain after the optical cell. Double-click returns to unity.";
    if (name == "limit"sv) return "Switch between Compress and Limit";
    if (name == "fetInput"sv) return std::string ("Input drive into the FET compressor.") + kThresholdTail;
    if (name == "fetRatio"sv) return "FET ratio: " + steps (compText, stage, CompParamId::FetRatio, " / ");
    if (name == "fetAttack"sv)
        return "Attack, " + steps (compText, stage, CompParamId::FetAttack, " to ") + "; higher is faster.";
    if (name == "fetRelease"sv)
        return "Release, " + steps (compText, stage, CompParamId::FetRelease, " to ") + "; higher is faster.";
    if (name == "fetOutput"sv || name == "vcaOutput"sv || name == "digitalOutput"sv) return "Output gain (dB)";
    if (name == "digitalThreshold"sv) return std::string ("Digital compressor threshold.") + kThresholdTail;
    if (name == "digitalRatio"sv) return "Compression ratio, " + steps (compText, stage, CompParamId::DigitalRatio, " to ") + ".";
    if (name == "vcaThreshold"sv) return std::string ("VCA compressor threshold.") + kThresholdTail;
    if (name == "vcaCompression"sv)
        return "Compression, read as the ratio it sets: "
             + steps (compText, stage, CompParamId::VcaCompression, " to ") + ".";
    return {};
}

// `who` is "Bus" or "Master"; the master's stepped controls read "Master bus comp".
std::string outputCompText (std::string_view name, const std::string& who, const valuetext::CompText& compText)
{
    const std::string comp = (who == "Master" ? std::string ("Master bus") : who) + " comp ";
    static constexpr auto stage = CompStage::Bus;
    const auto stepped = [&] (const char* what, CompParamId id)
    {
        return comp + what + " (stepped: " + steps (compText, stage, id, " / ") + ").";
    };
    if (name == "threshold"sv)
        return who + " compressor threshold." + kThresholdTail;
    if (name == "ratio"sv) return stepped ("ratio", CompParamId::BusRatio);
    if (name == "attack"sv) return stepped ("attack", CompParamId::BusAttack);
    if (name == "release"sv) return stepped ("release", CompParamId::BusRelease);
    if (name == "makeup"sv)
        return comp + "make-up gain (" + steps (compText, stage, CompParamId::BusMakeup, " to ")
             + "). Double-click for "
             + valuetext::comp (compText, stage, CompParamId::BusMakeup, compParamSpec (CompParamId::BusMakeup).hostDefault)
             + "; Shift-drag for fine.";
    return {};
}

std::string channelText (int track, std::string_view control, const Session& session, const StripServices& services,
                         const TooltipView& view)
{
    if (control == "name"sv) return "Double-click to rename, right-click for colour";
    if (control == "io"sv) return "Click to configure track type, audio inputs, MIDI port and channel.";
    if (control == "monitor"sv)
        return "Input monitor - when on, live input is heard at the master. When off, the track still records and "
               "meters but is silent.";
    if (control == "arm"sv) return "Record arm - press REC on the transport to capture this input";
    if (control == "print"sv) return printText (session.track (track));
    if (control == "insert"sv) return insertText (services.residue ? services.residue (track) : StripResidue {});
    if (control == "insert.led"sv) return "Insert bypass - green when engaged, click to toggle";
    if (control == "gate.in"sv) return "Engage or bypass the noise gate. Green means in.";
    if (control == "gate.editor"sv) return "Open the noise gate settings.";
    if (control == "gate.threshold"sv) return "Drag to set the threshold in dBFS. The bar shows the input peak, green while the gate is in. Double-click returns to -40 dBFS.";
    if (control == "gate.attack"sv) return "ATK: time in milliseconds to open 90% of the way. Double-click returns to 1 ms.";
    if (control == "gate.release"sv) return "REL: time in milliseconds to close by 20 dB. Double-click returns to 150 ms.";
    if (control == "mute"sv) return "Mute (M) - silences this channel at the master";
    if (control == "solo"sv) return "Solo (S) - when any channel is soloed, only soloed channels are heard";
    if (control == "phase"sv) return "Polarity invert - flips the input signal's polarity";
    if (control == "pan"sv) return "Stereo pan; L100 to R100, C is centre.";
    if (control == "fader"sv) return "Channel fader (dB) - double-click to reset to 0 dB";
    if (control == "automation"sv)
        return "Automation mode (click to pick: Off / Read / Write / Touch). READ replays the recorded ride; WRITE "
               "captures fader, pan, mute, solo and send moves; TOUCH replays until you grab a control, then "
               "captures while held.";
    if (const int bus = trailingNumber (control, "bus"sv, SessionLayout::kNumBuses))
        return "Route post-fader signal to BUS " + std::to_string (bus);

    auto rest = control;
    if (takePrefix (rest, "eq."sv))
    {
        if (rest == "enabled"sv || rest == "editor"sv) return kEqHeader;
        if (rest == "graph"sv || rest == "expand"sv || rest == "collapse"sv) return eqGraphText (view);
        if (rest == "digital"sv) return "Clean (Multi-Q 2)";
        if (rest == "eType"sv) return "E-Type (brown)";
        if (rest == "gType"sv) return "G-Type (black)";
        if (rest == "hpf"sv) return "HPF cutoff (turn fully down to bypass)";
        if (rest == "lpf"sv) return "LPF cutoff (turn fully up to bypass)";
        if (rest == "hpf.enabled"sv) return "Enable high-pass filter";
        if (rest == "lpf.enabled"sv) return "Enable low-pass filter";
        return bandText (rest);
    }
    if (takePrefix (rest, "comp."sv))
    {
        if (rest == "enabled"sv || rest == "editor"sv) return kCompHeader;
        if (rest == "mode"sv) return kCompMode;
        if (rest == "key"sv) return kSidechain;
        return channelCompText (rest, services.compText);
    }
    if (takePrefix (rest, "aux."sv))
    {
        if (rest == "enabled"sv || rest == "editor"sv)
            return "Click the light to bypass/engage AUX sends; click AUX to open the sends editor; right-click for "
                   "the AUX menu.";
        if (takeSuffix (rest, ".name"sv))
            return trailingNumber (rest, "send"sv, ChannelStripParams::kNumAuxSends) != 0
                 ? "Double-click to rename this AUX send (e.g. \"Reverb\", \"Delay\"). Renames the aux lane globally "
                   "so all channel strips show the same name."
                 : std::string();
        if (const int send = trailingNumber (rest, "send"sv, ChannelStripParams::kNumAuxSends))
            return "AUX " + std::to_string (send) + " send level. Right-click for PRE/POST toggle + MIDI Learn.";
    }
    return {};
}

std::string busText (std::string_view control, const StripServices& services)
{
    if (control == "name"sv) return "Double-click to rename this bus.";
    if (control == "eq.enabled"sv || control == "eq.editor"sv) return kEqHeader;
    if (control == "comp.enabled"sv || control == "comp.editor"sv) return kCompHeader;
    if (control == "comp.key"sv) return kSidechain;
    if (control == "eq.lf"sv)
        return "Bus EQ low shelf @ 300 Hz (-9..+9 dB). Double-click to reset; Shift-drag for fine.";
    if (control == "eq.mid"sv)
        return "Bus EQ mid bell @ 800 Hz, Q 0.7 (-9..+9 dB). Double-click to reset; Shift-drag for fine.";
    if (control == "eq.hf"sv)
        return "Bus EQ high shelf @ 2 kHz (-9..+9 dB). Double-click to reset; Shift-drag for fine.";
    if (control == "eq.hpf"sv)
        return "Bus highpass, 12 dB/oct, 20 Hz..3 kHz; fully down is OFF. Double-click for OFF; Shift-drag for fine.";
    if (control == "pan"sv) return "Bus pan (L100..C..R100). Double-click for centre; Shift-drag for fine.";
    if (control == "fader"sv) return "Bus fader (-90..+12 dB). Double-click for 0 dB; Shift-drag for fine.";
    if (control == "automation"sv)
        return "Automation mode (click to pick: Off / Read / Write / Touch). READ replays the recorded ride; WRITE "
               "captures fader / pan / mute moves; TOUCH replays until you grab a control, then captures while held.";
    auto rest = control;
    if (takePrefix (rest, "comp."sv)) return outputCompText (rest, "Bus", services.compText);
    return {};
}

std::string masterText (std::string_view control, const StripServices& services, const TooltipView& view)
{
    if (control == "eq.enabled"sv || control == "eq.editor"sv) return kEqHeader;
    if (control == "comp.enabled"sv || control == "comp.editor"sv) return kCompHeader;
    if (control == "eq.lfBoost"sv) return "program-EQ LF boost (0..10). Double-click for 0; Shift-drag for fine.";
    if (control == "eq.lfAtten"sv) return "program-EQ LF attenuate (0..10). Double-click for 0; Shift-drag for fine.";
    if (control == "eq.hfBoost"sv) return "program-EQ HF boost (0..10). Double-click for 0; Shift-drag for fine.";
    if (control == "eq.hfAtten"sv) return "program-EQ HF attenuate (0..10). Double-click for 0; Shift-drag for fine.";
    if (control == "eq.lfFreq"sv)
        return "program-EQ LF frequency (20/30/60/100 Hz). Dragging snaps to the hardware-canonical detents.";
    if (control == "eq.hfBoostFreq"sv) return "program-EQ HF boost frequency (3/4/5/8/10/12/16 kHz). Detent-snapped.";
    if (control == "eq.hfAttenFreq"sv) return "program-EQ HF attenuate frequency (5/10/20 kHz). Detent-snapped.";
    if (control == "tape.enabled"sv || control == "tape.editor"sv)
        return "Click the light to bypass/engage tape; click TAPE to open the editor; right-click for the TAPE menu.";
    if (control == "tape.expand"sv)
        return view.tapeCanExpand ? (view.tapeControlsShown ? "Hide tape controls" : "Show tape controls")
                                  : "Increase the strip height to show tape controls";
    if (control == "tape.input"sv) return "Tape input gain";
    if (control == "tape.output"sv) return "Tape output gain";
    if (control == "tape.bias"sv) return "Tape bias";
    if (control == "tape.link"sv) return "Link input and output gain in opposite directions.";
    if (control == "tape.swiss"sv) return "Swiss tape machine";
    if (control == "tape.american"sv) return "American tape machine";
    if (control == "tape.speed"sv) return "15* means the Swiss deck is running at 15 IPS while 3.75 IPS is stored.";
    if (control == "tape.autoBias"sv) return "Set bias automatically from the tape type and speed.";
    if (control == "fader"sv)
        return "Master fader (-90..+12 dB). Double-click for 0 dB; Shift-drag for fine. Right-click for MIDI Learn.";
    if (control == "automation"sv) return "Master automation: Off / Read / Write / Touch";
    if (control == "mute"sv) return "Mute master output";
    if (control == "mono"sv) return "Mono-sum the master output (L+R)*0.5 - for mono-compat checks. Stereo when off.";
    auto rest = control;
    if (takePrefix (rest, "comp."sv)) return outputCompText (rest, "Master", services.compText);
    return {};
}
} // namespace

std::string stripSettingsText (const Track& track)
{
    if (! track.settingsAside || track.frozen.load (kRelaxed)
        || track.mode.load (kRelaxed) == static_cast<int> (Track::Mode::Midi))
        return {};
    return track.recordingSettingsOnStrip
        ? " The channel shows the settings you record with."
        : " The channel shows the settings you mix with. ARM and PRINT, both lit, bring back the ones you record with.";
}

std::string tooltipText (std::string_view id, const Session& session, const StripServices& services,
                         const TooltipView& view)
{
    const auto target = parse (id);
    if (! target) return {};
    switch (target->strip)
    {
        case Owner::channel: return channelText (target->index, target->control, session, services, view);
        case Owner::bus:     return busText (target->control, services);
        case Owner::master:  return masterText (target->control, services, view);
    }
    return {};
}
} // namespace duskstudio::console
