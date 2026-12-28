#pragma once

#include <juce_core/juce_core.h>

#include "SessionLayout.h"
#include "../foundation/MenuModel.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio
{
// MIDI Learn bindings - bind external CC/Note/PB/MMC to a Dusk Studio
// target (transport / fader / mute / solo / arm / etc). Persist in
// session JSON so the user's controller setup travels with the project.
//
// v1: CC + Note + PB + MMC. NRPN out of scope. Notes fire on press only
// (NoteOn vel > 0); latching foot-switches with explicit release mode
// are deferred.

enum class MidiBindingTrigger : int
{
    CC         = 0,
    Note       = 1,
    PitchBend  = 2,   // dataNumber unused (per-channel). 14-bit 0..16383 -
                      // for MCU-style fader controllers.
    MmcCommand = 3,   // dataNumber = MMC code (1=stop, 2=play, 3=def-play,
                      // 4=ffwd, 5=rew, 6=recStart, 7=recStop, 9=pause).
                      // Sysex -> no channel. One-shot press.
};

// Same wire stream from two different hardware button styles:
//   Momentary (B-type) : each press sends 127 then 0 - rising edge fires
//     once. Default.
//   Latching (D-type)  : each press alternates 127/0 - rising edge
//     fires every other click. Must fire on EVERY received message to
//     toggle once per click.
// User picks via right-click menu (can't tell them apart from the wire).
enum class MidiButtonMode : int
{
    Press  = 0,    // Rising edge only (val >= 64). Momentary.
    Toggle = 1,    // Fire on every message. Latching.
};

enum class MidiBindingTarget : int
{
    None = 0,

    TransportPlay     = 1,
    TransportStop     = 2,
    TransportRecord   = 3,
    TransportToggle   = 4,

    TrackFader        = 100,
    TrackPan          = 101,
    TrackMute         = 102,
    TrackSolo         = 103,
    TrackArm          = 104,
    TrackAuxSend      = 105, // targetIndex = track * kNumAuxSends + auxIdx
    TrackHpfFreq      = 106,
    TrackEqGain       = 107, // targetIndex = track * 4 + band (0=LF 1=LM 2=HM 3=HF)
    // Comp targets bind the LOGICAL control - the apply path reads compMode
    // and sweeps the parameter that mode plays for the role across its host
    // range, so a single binding survives mode flips (comp::Role).
    TrackCompThresh   = 108,
    TrackCompMakeup   = 109,
    TrackPluginParam  = 110, // paramIndex (separate field) = plugin slot.
    TrackEqFreq       = 111, // targetIndex = track * 4 + band (log-mapped freq)
    TrackEqQ          = 112, // targetIndex = track * 4 + band; only LM(1)/HM(2) act

    // Bank-relative - targetIndex is a POSITION 0..kBankSize-1 (or
    // packed pos*N+sub). Resolved at audio time via
    //   absoluteTrack = activeBank * kBankSize + pos.
    // Lets one 8-fader controller drive whichever 8 of the 24 tracks
    // are in the active bank.
    TrackFaderBank        = 130,
    TrackPanBank          = 131,
    TrackMuteBank         = 132,
    TrackSoloBank         = 133,
    TrackArmBank          = 134,
    TrackAuxSendBank      = 135, // pos * kNumAuxSends + auxIdx
    TrackHpfFreqBank      = 136,
    TrackEqGainBank       = 137, // pos * kPackedEqBands + band
    TrackCompThreshBank   = 138,
    TrackCompMakeupBank   = 139,
    TrackPluginParamBank  = 140,
    TrackEqFreqBank       = 141, // pos * kPackedEqBands + band
    TrackEqQBank          = 142, // pos * kPackedEqBands + band

    BusFader          = 150,
    BusPan            = 151,
    BusMute           = 152,
    BusSolo           = 153,
    BusHpfFreq        = 154, // log-mapped; the bottom of the travel is OFF

    AuxLaneFader      = 160,
    AuxLaneMute       = 161,
    AuxPluginParam    = 162, // targetIndex = lane; paramIndex = plugin parameter.
                              // Single insert slot per lane today - the layout
                              // block that grows kMaxLanePlugins revisits this.

    MasterFader       = 200,

    // Discrete toggles (buttons).
    TrackEqEnabled       = 210, // targetIndex = track
    TrackCompEnabled     = 211, // targetIndex = track
    TrackInsertBypass    = 212, // targetIndex = track - bypasses the
                                 // per-channel hardware insert slot.
    TrackAuxSendPrePost  = 213, // targetIndex = packTrackAux(track, aux).
                                 // Toggles between pre-fader and post-fader
                                 // routing for that (track, aux) pair.

    // Continuous bus EQ. targetIndex = bus * kBusEqBands + band.
    // BusStrip exposes LF / MID / HF gains (3-band). Frequencies are
    // fixed by BusStrip's tone-shaping spec - gain is the only knob
    // user-mapped from a CC.
    BusEqGain            = 220,

    // Master EQ - Pultec-style. Two main user knobs (low boost, high
    // boost). targetIndex unused.
    MasterEqLfBoost      = 230,
    MasterEqHfBoost      = 231,

    // Master compressor (Bus mode). targetIndex unused; one master.
    MasterCompThresh     = 240,
    MasterCompMakeup     = 241,
    MasterCompRatio      = 242,
};

// Helpers for the bus EQ packed index. Bus count × band count fits well
// inside targetIndex's 32-bit range; mirror the TrackEq pack/unpack
// pattern so future bus-aware targets stay consistent.
constexpr int kBusEqBands = 3;        // LF / MID / HF
constexpr int packBusEqBand (int bus, int band) noexcept
{
    return bus * kBusEqBands + band;
}
constexpr int unpackBusEqBus  (int packed) noexcept { return packed / kBusEqBands; }
constexpr int unpackBusEqBand (int packed) noexcept { return packed % kBusEqBands; }

constexpr bool isContinuousTarget (MidiBindingTarget t) noexcept
{
    return t == MidiBindingTarget::TrackFader
        || t == MidiBindingTarget::TrackPan
        || t == MidiBindingTarget::TrackAuxSend
        || t == MidiBindingTarget::TrackHpfFreq
        || t == MidiBindingTarget::TrackEqGain
        || t == MidiBindingTarget::TrackEqFreq
        || t == MidiBindingTarget::TrackEqQ
        || t == MidiBindingTarget::TrackCompThresh
        || t == MidiBindingTarget::TrackCompMakeup
        || t == MidiBindingTarget::TrackPluginParam
        || t == MidiBindingTarget::TrackFaderBank
        || t == MidiBindingTarget::TrackPanBank
        || t == MidiBindingTarget::TrackAuxSendBank
        || t == MidiBindingTarget::TrackHpfFreqBank
        || t == MidiBindingTarget::TrackEqGainBank
        || t == MidiBindingTarget::TrackEqFreqBank
        || t == MidiBindingTarget::TrackEqQBank
        || t == MidiBindingTarget::TrackCompThreshBank
        || t == MidiBindingTarget::TrackCompMakeupBank
        || t == MidiBindingTarget::TrackPluginParamBank
        || t == MidiBindingTarget::BusFader
        || t == MidiBindingTarget::BusPan
        || t == MidiBindingTarget::BusHpfFreq
        || t == MidiBindingTarget::AuxLaneFader
        || t == MidiBindingTarget::AuxPluginParam
        || t == MidiBindingTarget::MasterFader
        // Continuous bus + master targets.
        || t == MidiBindingTarget::BusEqGain
        || t == MidiBindingTarget::MasterEqLfBoost
        || t == MidiBindingTarget::MasterEqHfBoost
        || t == MidiBindingTarget::MasterCompThresh
        || t == MidiBindingTarget::MasterCompMakeup
        || t == MidiBindingTarget::MasterCompRatio;
}

constexpr bool isBankRelativeTarget (MidiBindingTarget t) noexcept
{
    return t == MidiBindingTarget::TrackFaderBank
        || t == MidiBindingTarget::TrackPanBank
        || t == MidiBindingTarget::TrackMuteBank
        || t == MidiBindingTarget::TrackSoloBank
        || t == MidiBindingTarget::TrackArmBank
        || t == MidiBindingTarget::TrackAuxSendBank
        || t == MidiBindingTarget::TrackHpfFreqBank
        || t == MidiBindingTarget::TrackEqGainBank
        || t == MidiBindingTarget::TrackEqFreqBank
        || t == MidiBindingTarget::TrackEqQBank
        || t == MidiBindingTarget::TrackCompThreshBank
        || t == MidiBindingTarget::TrackCompMakeupBank
        || t == MidiBindingTarget::TrackPluginParamBank;
}

constexpr bool needsTrackIndex (MidiBindingTarget t) noexcept
{
    return t == MidiBindingTarget::TrackFader
        || t == MidiBindingTarget::TrackPan
        || t == MidiBindingTarget::TrackMute
        || t == MidiBindingTarget::TrackSolo
        || t == MidiBindingTarget::TrackArm
        // Per-track discrete toggles.
        || t == MidiBindingTarget::TrackEqEnabled
        || t == MidiBindingTarget::TrackCompEnabled
        || t == MidiBindingTarget::TrackInsertBypass;
}

constexpr bool needsBusIndex (MidiBindingTarget t) noexcept
{
    return t == MidiBindingTarget::BusFader
        || t == MidiBindingTarget::BusPan
        || t == MidiBindingTarget::BusMute
        || t == MidiBindingTarget::BusSolo
        || t == MidiBindingTarget::BusHpfFreq;
}

constexpr bool needsAuxLaneIndex (MidiBindingTarget t) noexcept
{
    return t == MidiBindingTarget::AuxLaneFader
        || t == MidiBindingTarget::AuxLaneMute
        || t == MidiBindingTarget::AuxPluginParam;
}

// Only the absolute-track variant. TrackAuxSendBank uses a smaller
// (kBankSize-based) range that callers bounds-check separately.
constexpr bool needsPackedTrackAuxIndex (MidiBindingTarget t) noexcept
{
    return t == MidiBindingTarget::TrackAuxSend
        || t == MidiBindingTarget::TrackAuxSendPrePost;
}

// 24 × 4 = 96, fits in targetIndex. Header-only - Session.h pulls in
// too much.
constexpr int kPackedAuxLanes = 4;
constexpr int packTrackAux (int track, int aux) noexcept
{
    return track * kPackedAuxLanes + aux;
}
constexpr int unpackTrackAuxTrack (int packed) noexcept { return packed / kPackedAuxLanes; }
constexpr int unpackTrackAuxLane  (int packed) noexcept { return packed % kPackedAuxLanes; }

// 24 × 4 = 96, fits in targetIndex.
constexpr int kPackedEqBands = 4;
constexpr int packTrackEqBand (int track, int band) noexcept
{
    return track * kPackedEqBands + band;
}
constexpr int unpackTrackEqTrack (int packed) noexcept { return packed / kPackedEqBands; }
constexpr int unpackTrackEqBand  (int packed) noexcept { return packed % kPackedEqBands; }

constexpr bool needsPackedTrackEqIndex (MidiBindingTarget t) noexcept
{
    return t == MidiBindingTarget::TrackEqGain
        || t == MidiBindingTarget::TrackEqFreq
        || t == MidiBindingTarget::TrackEqQ;
}

// BusEqGain stores bus * kBusEqBands + band in targetIndex.
constexpr bool needsPackedBusEqIndex (MidiBindingTarget t) noexcept
{
    return t == MidiBindingTarget::BusEqGain;
}

// Highest legal targetIndex for a target. The session loader and the preset
// importer both gate on this: the dispatch bounds-checks every read, but a
// bank-relative binding has activeBank * kBankSize added to its index before
// any of those checks, so an index left untrusted overflows the add rather
// than failing it. Targets that ignore the field report the track range.
constexpr int maxTargetIndexFor (MidiBindingTarget t) noexcept
{
    if (needsBusIndex (t))            return SessionLayout::kNumBuses - 1;
    if (needsPackedBusEqIndex (t))    return SessionLayout::kNumBuses * kBusEqBands - 1;
    if (needsAuxLaneIndex (t))        return kPackedAuxLanes - 1;
    if (needsPackedTrackAuxIndex (t)) return SessionLayout::kNumTracks * kPackedAuxLanes - 1;
    if (needsPackedTrackEqIndex (t))  return SessionLayout::kNumTracks * kPackedEqBands - 1;
    if (t == MidiBindingTarget::TrackAuxSendBank)
        return SessionLayout::kBankSize * kPackedAuxLanes - 1;
    if (t == MidiBindingTarget::TrackEqGainBank
        || t == MidiBindingTarget::TrackEqFreqBank
        || t == MidiBindingTarget::TrackEqQBank)
        return SessionLayout::kBankSize * kPackedEqBands - 1;
    if (isBankRelativeTarget (t))     return SessionLayout::kBankSize - 1;
    return SessionLayout::kNumTracks - 1;
}

// Wide enough for a plug-in with hundreds of
// parameters; narrow enough that a hand-edited file can't hand the host a
// nonsense parameter id.
constexpr int kMaxBindingParamIndex = 65535;

struct Vst3BindingParameter
{
    std::string classReference;
    std::string legacyVersion;
    std::optional<std::uint32_t> id;
};

struct MidiControllerSource
{
    std::string input;
    int bankChannel = 0;  // CC 0 on this channel selects a source bank. Zero disables selection.
    int bank = 0;
    std::vector<std::pair<int, float>> curve;

    bool selected (const std::array<int, 16>& banks) const noexcept
    {
        return bankChannel == 0 || (bankChannel >= 1 && bankChannel <= 16
            && banks[static_cast<std::size_t> (bankChannel - 1)] == bank);
    }

    float map (int value) const noexcept
    {
        if (curve.empty()) return static_cast<float> (value) / 127.0f;
        for (std::size_t i = 1; i < curve.size(); ++i)
        {
            const auto [x, y] = curve[i];
            if (value > x) continue;
            const auto [x0, y0] = curve[i - 1];
            const float t = static_cast<float> (value - x0) / static_cast<float> (x - x0);
            return y0 + t * (y - y0);
        }
        return curve.back().second;
    }
};

struct MidiBinding
{
    int channel = 0;                 // 0 = any; 1..16 = filter
    int dataNumber = 0;              // CC# or note# (0..127)
    MidiBindingTrigger trigger = MidiBindingTrigger::CC;
    MidiBindingTarget  target  = MidiBindingTarget::None;
    int targetIndex = 0;
    // The learned parameter index, shared by all banks until a migration.
    int paramIndex = 0;
    // Discrete (button) targets only.
    MidiButtonMode buttonMode = MidiButtonMode::Press;
    // Present on migrated VST3 bindings. An unresolved ordinal is retained
    // for recovery and never applied to a loaded plug-in.
    std::optional<Vst3BindingParameter> vst3Parameter {};
    std::array<std::optional<Vst3BindingParameter>, SessionLayout::kNumBanks> vst3BankParameters {};
    std::optional<MidiControllerSource> controller {};
    // A changed plug-in order affects just its own bank. An absent override
    // inherits paramIndex, while -1 leaves that bank inactive.
    std::array<std::optional<int>, SessionLayout::kNumBanks> bankParamIndices {};

    int paramIndexForBank (int bank) const noexcept
    {
        if (bank < 0 || bank >= SessionLayout::kNumBanks) return -1;
        return bankParamIndices[(std::size_t) bank].value_or (paramIndex);
    }

    bool isValid() const noexcept
    {
        return target != MidiBindingTarget::None
            && dataNumber >= 0 && dataNumber <= 127
            && channel   >= 0 && channel    <= 16;
    }

    // Per-trigger matching:
    //   CC / Note  : channel (0 = wildcard) + dataNumber
    //   PitchBend  : channel only (no dataNumber)
    //   MmcCommand : dataNumber only (sysex, no channel)
    bool sourceMatches (int ch, int dn, MidiBindingTrigger tg) const noexcept
    {
        if (trigger != tg) return false;
        if (trigger == MidiBindingTrigger::PitchBend)
            return channel == 0 || channel == ch;
        if (dataNumber != dn) return false;
        if (trigger == MidiBindingTrigger::MmcCommand) return true;
        if (channel != 0 && channel != ch) return false;
        return true;
    }
};

// False drops an obsolete direct binding. A banked binding can still drive
// the same position in the other banks, so disable just the affected bank.
inline bool remapPluginParamBinding (MidiBinding& b, MidiBindingTarget target,
                                     int targetIndex, const std::vector<int>& newIndexOf)
{
    if (newIndexOf.empty()) return true;
    const auto mapped = [&newIndexOf] (int index)
    {
        return index >= 0 && (std::size_t) index < newIndexOf.size() ? newIndexOf[(std::size_t) index] : -1;
    };
    if (b.target == target && b.targetIndex == targetIndex)
    {
        if (b.vst3Parameter) return true;
        b.paramIndex = mapped (b.paramIndex);
        return b.paramIndex >= 0;
    }
    if (target == MidiBindingTarget::TrackPluginParam && b.target == MidiBindingTarget::TrackPluginParamBank
        && targetIndex >= 0 && targetIndex < SessionLayout::kNumTracks
        && b.targetIndex == targetIndex % SessionLayout::kBankSize)
    {
        const int bank = targetIndex / SessionLayout::kBankSize;
        if (b.vst3BankParameters[(std::size_t) bank]) return true;
        const int index = mapped (b.paramIndexForBank (bank));
        if (index != b.paramIndex) b.bankParamIndices[(std::size_t) bank] = index;
        else b.bankParamIndices[(std::size_t) bank].reset();
    }
    return true;
}

inline void remapPluginParamBindings (std::vector<MidiBinding>& binds, MidiBindingTarget target,
                                      int targetIndex, const std::vector<int>& newIndexOf)
{
    if (newIndexOf.empty()) return;
    std::vector<MidiBinding> kept;
    for (auto b : binds)
        if (remapPluginParamBinding (b, target, targetIndex, newIndexOf))
            kept.push_back (std::move (b));
    binds = std::move (kept);
}

// Audio thread sets when a binding hits transport; message-thread timer
// drains (engine.play/stop/record aren't RT-safe).
enum class PendingTransportAction : int
{
    None       = 0,
    Play       = 1,
    Stop       = 2,
    Record     = 3,
    Toggle     = 4,
    LoopToggle = 5,   // flip loop on/off (MCU Loop button)
    SyncStop   = 6,   // the chased MIDI clock or MTC master stopped
};

// Packed into atomic<int>: target enum high bits, track index low 8.
// -1 = no learn pending.
constexpr int packLearnTarget (MidiBindingTarget t, int idx) noexcept
{
    return ((int) t << 8) | (idx & 0xff);
}
constexpr MidiBindingTarget unpackLearnTargetKind (int packed) noexcept
{
    return packed < 0 ? MidiBindingTarget::None
                      : (MidiBindingTarget) ((packed >> 8) & 0xffff);
}
constexpr int unpackLearnTargetIndex (int packed) noexcept
{
    return packed < 0 ? 0 : (packed & 0xff);
}

// The high bits identify a controller row so relearning a banked knob
// keeps its input, bank and curve without copying them on the audio thread.
// Reject stale row numbers if the bindings change before the next UI tick.
constexpr std::int64_t packLearnCapture (MidiBindingTrigger tg, int ch, int dn,
                                        std::size_t controllerRow = 0, std::uint64_t generation = 0) noexcept
{
    if (controllerRow > 0xffff) return 0;
    return (static_cast<std::int64_t> (generation & 0x3fff) << 49)
         | (static_cast<std::int64_t> (controllerRow) << 33)
         | ((std::int64_t) 1 << 32)
         | ((std::int64_t) (int) tg << 16)
         | ((std::int64_t) (ch & 0xff) << 8)
         | ((std::int64_t) (dn & 0xff));
}
constexpr std::size_t unpackLearnControllerRow (std::int64_t packed) noexcept
{
    return static_cast<std::size_t> ((packed >> 33) & 0xffff);
}
constexpr bool learnCaptureMatchesGeneration (std::int64_t packed, std::uint64_t generation) noexcept
{
    return static_cast<std::uint64_t> (packed >> 49) == (generation & 0x3fff);
}
constexpr bool learnCaptureIsValid (std::int64_t packed) noexcept
{
    return ((packed >> 32) & 1) != 0;
}
constexpr MidiBindingTrigger unpackLearnCaptureTrigger (std::int64_t packed) noexcept
{
    return (MidiBindingTrigger) ((packed >> 16) & 0xff);
}
constexpr int unpackLearnCaptureChannel (std::int64_t packed) noexcept
{
    return (int) ((packed >> 8) & 0xff);
}
constexpr int unpackLearnCaptureDataNumber (std::int64_t packed) noexcept
{
    return (int) (packed & 0xff);
}

const char* nameForTarget (MidiBindingTarget t) noexcept;

// Resolves indices ("Track 3 fader", "Bus 2 mute", "Track 4 EQ LM gain").
// For TrackPluginParam, looks up the loaded plugin and resolves
// paramIndex to a parameter name; nullptr engine falls back to "Track N
// plugin param M".
class AudioEngine;
juce::String describeBindingTarget (const MidiBinding& b,
                                     const AudioEngine* engine);

// "Ch - CC 23", "Ch 1 Note 60", etc.
juce::String describeBindingSource (const MidiBinding& b);
// The same text, "Ch 3 CC 7", "Ch - Note 60" or "MMC Play", without JUCE.
std::string bindingSourceText (const MidiBinding& b);

// Preset .json: top-level object with `format_version` + `bindings`
// array (same rows as the session's midi_bindings). std::nullopt = malformed /
// wrong schema; empty vector = well-formed "clear all".
std::string serializeBindingsPreset (const std::vector<MidiBinding>& binds);
std::optional<std::vector<MidiBinding>> deserializeBindingsPreset (const std::string& json);

class Session;

namespace midilearn
{
// Result ids of the learn menu's items.
inline constexpr int kLearnMenuLearn = 1;
inline constexpr int kLearnMenuLearnBanked = 2;
inline constexpr int kLearnMenuPressMode = 10;        // then Toggle mode, then Forget
inline constexpr int kLearnMenuBankedPressMode = 20;  // the same three for the banked binding

// The right-click learn menu for (kind, index): "MIDI Learn" sets the
// learn-pending atom, a per-track control also offers the bank-following
// learn, a bound control names its source, and a binding can be forgotten or,
// on a switch, set to fire on every message. Each item's action does its work.
dusk::MenuModel buildLearnMenu (Session& session, MidiBindingTarget kind, int index = 0);
} // namespace midilearn
} // namespace duskstudio

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace duskstudio
{
namespace midilearn
{
// buildLearnMenu's menu on `target`, so TransportBar and the JUCE strips
// read identically.
void showLearnMenu (juce::Component& target,
                    Session& session,
                    MidiBindingTarget kind,
                    int index = 0);

// The learn menu is built as a juce::PopupMenu but SHOWN through this hook,
// so the UI layer can render it in-window (DuskContextMenu) rather than a
// native popup - native popups flash / mis-dismiss / mis-stack on X11 and
// Wayland. The UI sets this once at startup; if it's left unset,
// showLearnMenu logs, asserts and drops the menu (a native popup must
// never ship).
using LearnMenuShowFn = std::function<void (const juce::PopupMenu&, juce::Component&)>;
void setLearnMenuShowHook (LearnMenuShowFn fn);
} // namespace midilearn
} // namespace duskstudio
