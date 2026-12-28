#include "MidiBindings.h"
#include "Session.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace duskstudio
{
const char* nameForTarget (MidiBindingTarget t) noexcept
{
    switch (t)
    {
        case MidiBindingTarget::None:            return "(none)";
        case MidiBindingTarget::TransportPlay:   return "Play";
        case MidiBindingTarget::TransportStop:   return "Stop";
        case MidiBindingTarget::TransportRecord: return "Record";
        case MidiBindingTarget::TransportToggle: return "Play/Stop toggle";
        case MidiBindingTarget::TrackFader:      return "Track fader";
        case MidiBindingTarget::TrackPan:        return "Track pan";
        case MidiBindingTarget::TrackMute:       return "Track mute";
        case MidiBindingTarget::TrackSolo:       return "Track solo";
        case MidiBindingTarget::TrackArm:        return "Track arm";
        case MidiBindingTarget::TrackAuxSend:    return "AUX send";
        case MidiBindingTarget::TrackHpfFreq:    return "HPF cutoff";
        case MidiBindingTarget::TrackEqGain:     return "EQ band gain";
        case MidiBindingTarget::TrackEqFreq:     return "EQ band frequency";
        case MidiBindingTarget::TrackEqQ:        return "EQ band Q";
        case MidiBindingTarget::TrackCompThresh: return "Comp threshold";
        case MidiBindingTarget::TrackCompMakeup: return "Comp makeup";
        case MidiBindingTarget::TrackPluginParam: return "Plugin parameter";
        case MidiBindingTarget::TrackFaderBank:       return "Track fader (banked)";
        case MidiBindingTarget::TrackPanBank:         return "Track pan (banked)";
        case MidiBindingTarget::TrackMuteBank:        return "Track mute (banked)";
        case MidiBindingTarget::TrackSoloBank:        return "Track solo (banked)";
        case MidiBindingTarget::TrackArmBank:         return "Track arm (banked)";
        case MidiBindingTarget::TrackAuxSendBank:     return "AUX send (banked)";
        case MidiBindingTarget::TrackHpfFreqBank:     return "HPF cutoff (banked)";
        case MidiBindingTarget::TrackEqGainBank:      return "EQ band gain (banked)";
        case MidiBindingTarget::TrackEqFreqBank:      return "EQ band frequency (banked)";
        case MidiBindingTarget::TrackEqQBank:         return "EQ band Q (banked)";
        case MidiBindingTarget::TrackCompThreshBank:  return "Comp threshold (banked)";
        case MidiBindingTarget::TrackCompMakeupBank:  return "Comp makeup (banked)";
        case MidiBindingTarget::TrackPluginParamBank: return "Plugin parameter (banked)";
        case MidiBindingTarget::BusFader:        return "Bus fader";
        case MidiBindingTarget::BusPan:          return "Bus pan";
        case MidiBindingTarget::BusMute:         return "Bus mute";
        case MidiBindingTarget::BusSolo:         return "Bus solo";
        case MidiBindingTarget::BusHpfFreq:      return "Bus HPF cutoff";
        case MidiBindingTarget::AuxLaneFader:    return "AUX return";
        case MidiBindingTarget::AuxLaneMute:     return "AUX mute";
        case MidiBindingTarget::AuxPluginParam:  return "AUX plugin parameter";
        case MidiBindingTarget::MasterFader:     return "Master fader";

        // Short category names for the bindings-panel section headers
        // + the right-click menu.
        case MidiBindingTarget::TrackEqEnabled:     return "Track EQ on/off";
        case MidiBindingTarget::TrackCompEnabled:   return "Track comp on/off";
        case MidiBindingTarget::TrackInsertBypass:  return "Track insert bypass";
        case MidiBindingTarget::TrackAuxSendPrePost: return "AUX send pre/post";
        case MidiBindingTarget::BusEqGain:          return "Bus EQ gain";
        case MidiBindingTarget::MasterEqLfBoost:    return "Master EQ low boost";
        case MidiBindingTarget::MasterEqHfBoost:    return "Master EQ high boost";
        case MidiBindingTarget::MasterCompThresh:   return "Master comp threshold";
        case MidiBindingTarget::MasterCompMakeup:   return "Master comp makeup";
        case MidiBindingTarget::MasterCompRatio:    return "Master comp ratio";
    }
    return "?";
}

std::string bindingSourceText (const MidiBinding& b)
{
    // MMC is sysex, with no channel.
    if (b.trigger == MidiBindingTrigger::MmcCommand)
    {
        static constexpr const char* names[] = {
            "?", "Stop", "Play", "DefPlay", "FFwd", "Rew",
            "RecStart", "RecStop", "?", "Pause"
        };
        const int cmd = b.dataNumber;
        return std::string ("MMC ") + ((cmd >= 1 && cmd <= 9) ? names[cmd] : "?");
    }
    const std::string channel = b.channel == 0 ? "Ch -" : "Ch " + std::to_string (b.channel);
    if (b.trigger == MidiBindingTrigger::PitchBend)
        return channel + " PitchBend";
    std::string source = channel + (b.trigger == MidiBindingTrigger::CC ? " CC " : " Note ")
                       + std::to_string (b.dataNumber);
    if (b.controller && b.controller->bankChannel != 0)
        source += " Bank " + std::to_string (b.controller->bank);
    if (b.controller && ! b.controller->input.empty())
        source += " (" + b.controller->input + ")";
    return source;
}

namespace midilearn
{
namespace
{
// The bank-relative twin of an absolute per-track binding: the same physical
// controller slot (trackIndex % kBankSize) drives whichever of the 8 tracks
// the bank shows. False for targets with no banked variant (bus, aux lane,
// master, transport).
bool tryGetBankedVariant (MidiBindingTarget kind, int absIndex, MidiBindingTarget& outTarget, int& outIndex) noexcept
{
    static constexpr std::pair<MidiBindingTarget, MidiBindingTarget> kBanked[] {
        { MidiBindingTarget::TrackFader,       MidiBindingTarget::TrackFaderBank },
        { MidiBindingTarget::TrackPan,         MidiBindingTarget::TrackPanBank },
        { MidiBindingTarget::TrackMute,        MidiBindingTarget::TrackMuteBank },
        { MidiBindingTarget::TrackSolo,        MidiBindingTarget::TrackSoloBank },
        { MidiBindingTarget::TrackArm,         MidiBindingTarget::TrackArmBank },
        { MidiBindingTarget::TrackHpfFreq,     MidiBindingTarget::TrackHpfFreqBank },
        { MidiBindingTarget::TrackCompThresh,  MidiBindingTarget::TrackCompThreshBank },
        { MidiBindingTarget::TrackCompMakeup,  MidiBindingTarget::TrackCompMakeupBank },
        { MidiBindingTarget::TrackPluginParam, MidiBindingTarget::TrackPluginParamBank },
    };
    auto pos = [] (int trk) { return trk % Session::kBankSize; };
    for (const auto& [absolute, banked] : kBanked)
    {
        if (kind == absolute)
        {
            outTarget = banked;
            outIndex = pos (absIndex);
            return true;
        }
    }
    if (kind == MidiBindingTarget::TrackAuxSend)
    {
        outTarget = MidiBindingTarget::TrackAuxSendBank;
        outIndex = packTrackAux (pos (unpackTrackAuxTrack (absIndex)), unpackTrackAuxLane (absIndex));
        return true;
    }
    if (kind == MidiBindingTarget::TrackEqGain || kind == MidiBindingTarget::TrackEqFreq
        || kind == MidiBindingTarget::TrackEqQ)
    {
        outTarget = kind == MidiBindingTarget::TrackEqGain ? MidiBindingTarget::TrackEqGainBank
                  : kind == MidiBindingTarget::TrackEqFreq ? MidiBindingTarget::TrackEqFreqBank
                                                           : MidiBindingTarget::TrackEqQBank;
        outIndex = packTrackEqBand (pos (unpackTrackEqTrack (absIndex)), unpackTrackEqBand (absIndex));
        return true;
    }
    return false;
}

// Discrete targets offer a button mode, so a latching controller whose press
// alternates 127 and 0 can fire on every message rather than on the rising
// edge. TransportToggle is left out: in Toggle mode it would fire twice a
// press and net nothing.
bool isToggleTarget (MidiBindingTarget t) noexcept
{
    static constexpr MidiBindingTarget kToggles[] {
        MidiBindingTarget::TrackMute,           MidiBindingTarget::TrackSolo,
        MidiBindingTarget::TrackArm,            MidiBindingTarget::TrackMuteBank,
        MidiBindingTarget::TrackSoloBank,       MidiBindingTarget::TrackArmBank,
        MidiBindingTarget::BusMute,             MidiBindingTarget::BusSolo,
        MidiBindingTarget::AuxLaneMute,         MidiBindingTarget::TrackEqEnabled,
        MidiBindingTarget::TrackCompEnabled,    MidiBindingTarget::TrackInsertBypass,
        MidiBindingTarget::TrackAuxSendPrePost, MidiBindingTarget::TransportPlay,
        MidiBindingTarget::TransportStop,       MidiBindingTarget::TransportRecord,
    };
    return std::find (std::begin (kToggles), std::end (kToggles), t) != std::end (kToggles);
}

void setButtonMode (Session& session, MidiBindingTarget kind, int index, MidiButtonMode mode)
{
    session.midiBindings.mutate ([kind, index, mode] (std::vector<MidiBinding>& binds)
    {
        for (auto& x : binds)
            if (x.target == kind && x.targetIndex == index)
                x.buttonMode = mode;
    });
}
} // namespace

dusk::MenuModel buildLearnMenu (Session& session, MidiBindingTarget kind, int index)
{
    MidiBindingTarget bankedKind = MidiBindingTarget::None;
    int bankedIndex = -1;
    const bool hasBanked = tryGetBankedVariant (kind, index, bankedKind, bankedIndex);

    // An absolute and a banked binding can coexist, one controller each.
    const MidiBinding* existingAbsolute = nullptr;
    const MidiBinding* existingBanked = nullptr;
    for (const auto& b : session.midiBindings.current())
    {
        if (existingAbsolute == nullptr && b.target == kind && b.targetIndex == index)
            existingAbsolute = &b;
        if (hasBanked && existingBanked == nullptr && b.target == bankedKind && b.targetIndex == bankedIndex)
            existingBanked = &b;
    }

    const auto learn = [&session] (MidiBindingTarget k, int i)
    {
        return [&session, k, i]
        {
            session.midiLearnPending.store (packLearnTarget (k, i), std::memory_order_relaxed);
            session.midiLearnCapture.store (0, std::memory_order_relaxed);
        };
    };

    dusk::MenuModel menu;
    menu.addHeader (nameForTarget (kind));
    menu.addItem (kLearnMenuLearn, "MIDI Learn (this track)...", true, false, learn (kind, index));
    if (hasBanked)
    {
        const bool aux = bankedKind == MidiBindingTarget::TrackAuxSendBank;
        const bool eq = bankedKind == MidiBindingTarget::TrackEqGainBank || bankedKind == MidiBindingTarget::TrackEqFreqBank
                     || bankedKind == MidiBindingTarget::TrackEqQBank;
        const int position = (aux ? bankedIndex / kPackedAuxLanes : eq ? bankedIndex / kPackedEqBands : bankedIndex) + 1;
        // The last touch belongs to the clicked insert, even if the bank changes before capture.
        const int learnIndex = bankedKind == MidiBindingTarget::TrackPluginParamBank ? index : bankedIndex;
        menu.addItem (kLearnMenuLearnBanked,
                      "MIDI Learn (follow bank, position " + std::to_string (position) + ")...", true, false,
                      learn (bankedKind, learnIndex));
    }

    const auto addExisting = [&] (const MidiBinding* binding, MidiBindingTarget k, int i, const std::string& suffix,
                                  int firstId)
    {
        if (binding == nullptr) return;
        menu.addItem (0, "Bound" + suffix + ": " + bindingSourceText (*binding), false);
        if (isToggleTarget (k))
        {
            const auto mode = binding->buttonMode;
            dusk::MenuModel modes;
            modes.addItem (firstId, "Press (momentary 127 \xe2\x86\x92 0)", true, mode == MidiButtonMode::Press,
                           [&session, k, i] { setButtonMode (session, k, i, MidiButtonMode::Press); });
            modes.addItem (firstId + 1, "Toggle (latching 127 \xe2\x86\x94 0)", true, mode == MidiButtonMode::Toggle,
                           [&session, k, i] { setButtonMode (session, k, i, MidiButtonMode::Toggle); });
            menu.addSubMenu ("Button mode" + suffix, std::move (modes));
        }
        menu.addItem (firstId + 2, "Forget binding" + suffix, true, false, [&session, k, i]
        {
            session.midiBindings.mutate ([k, i] (std::vector<MidiBinding>& binds)
            {
                binds.erase (std::remove_if (binds.begin(), binds.end(),
                                             [k, i] (const MidiBinding& x) { return x.target == k && x.targetIndex == i; }),
                             binds.end());
            });
        });
    };
    addExisting (existingAbsolute, kind, index, " (this track)", kLearnMenuPressMode);
    addExisting (existingBanked, bankedKind, bankedIndex, " (banked)", kLearnMenuBankedPressMode);
    return menu;
}
} // namespace midilearn
} // namespace duskstudio
