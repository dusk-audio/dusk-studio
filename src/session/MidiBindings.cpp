#include "MidiBindings.h"
#include "Session.h"
#include "../engine/AudioEngine.h"
#include "../engine/PluginSlot.h"
#include <algorithm>

namespace duskstudio
{
juce::String describeBindingSource (const MidiBinding& b)
{
    return bindingSourceText (b);
}

juce::String describeBindingTarget (const MidiBinding& b,
                                     const AudioEngine* engine)
{
    // Centralised so the menu, the readout, and the bindings panel
    // all render the same label for any binding.
    auto trk = [&] { return juce::String (b.targetIndex + 1); };
    switch (b.target)
    {
        case MidiBindingTarget::None:            return "(unbound)";
        case MidiBindingTarget::TransportPlay:   return "Transport: Play";
        case MidiBindingTarget::TransportStop:   return "Transport: Stop";
        case MidiBindingTarget::TransportRecord: return "Transport: Record";
        case MidiBindingTarget::TransportToggle: return "Transport: Play/Stop";
        case MidiBindingTarget::TrackFader:      return "Track " + trk() + " fader";
        case MidiBindingTarget::TrackPan:        return "Track " + trk() + " pan";
        case MidiBindingTarget::TrackMute:       return "Track " + trk() + " mute";
        case MidiBindingTarget::TrackSolo:       return "Track " + trk() + " solo";
        case MidiBindingTarget::TrackArm:        return "Track " + trk() + " arm";
        case MidiBindingTarget::TrackAuxSend:
        {
            const int track = unpackTrackAuxTrack (b.targetIndex);
            const int aux   = unpackTrackAuxLane  (b.targetIndex);
            return "Track " + juce::String (track + 1)
                 + " AUX " + juce::String (aux + 1) + " send";
        }
        case MidiBindingTarget::TrackHpfFreq:    return "Track " + trk() + " HPF";
        case MidiBindingTarget::TrackEqGain:
        {
            const int track = unpackTrackEqTrack (b.targetIndex);
            const int band  = unpackTrackEqBand  (b.targetIndex);
            static const char* kBandNames[] = { "LF", "LM", "HM", "HF" };
            const char* bandName = (band >= 0 && band < 4) ? kBandNames[band] : "?";
            return "Track " + juce::String (track + 1)
                 + " EQ " + juce::String (bandName) + " gain";
        }
        case MidiBindingTarget::TrackEqFreq:
        {
            const int track = unpackTrackEqTrack (b.targetIndex);
            const int band  = unpackTrackEqBand  (b.targetIndex);
            static const char* kBandNames[] = { "LF", "LM", "HM", "HF" };
            const char* bandName = (band >= 0 && band < 4) ? kBandNames[band] : "?";
            return "Track " + juce::String (track + 1)
                 + " EQ " + juce::String (bandName) + " freq";
        }
        case MidiBindingTarget::TrackEqQ:
        {
            const int track = unpackTrackEqTrack (b.targetIndex);
            const int band  = unpackTrackEqBand  (b.targetIndex);
            static const char* kBandNames[] = { "LF", "LM", "HM", "HF" };
            const char* bandName = (band >= 0 && band < 4) ? kBandNames[band] : "?";
            return "Track " + juce::String (track + 1)
                 + " EQ " + juce::String (bandName) + " Q";
        }
        case MidiBindingTarget::TrackCompThresh: return "Track " + trk() + " comp threshold";
        case MidiBindingTarget::TrackCompMakeup: return "Track " + trk() + " comp makeup";
        case MidiBindingTarget::TrackPluginParam:
        {
            // Try to resolve the parameter's name via the engine. If
            // no plugin is loaded or paramIndex is out of range, fall
            // back to the index so the user still sees something
            // identifiable (and can right-click -> Remove it).
            juce::String paramName;
            if (engine != nullptr
                && b.targetIndex >= 0
                && b.targetIndex < Session::kNumTracks)
            {
                const auto& slot = engine->getChannelStrip (b.targetIndex)
                                          .getPluginSlot();
                if (auto* instance = slot.getInstance())
                {
                    const auto& params = instance->getParameters();
                    if (b.paramIndex >= 0 && b.paramIndex < params.size())
                        if (auto* p = params[b.paramIndex])
                            paramName = p->getName (32);
                }
            }
            if (paramName.isEmpty())
                paramName = "param " + juce::String (b.paramIndex);
            return "Track " + trk() + " " + paramName;
        }
        // Bank-relative variants. targetIndex is a POSITION 0..kBankSize-1
        // (or packed pos*N+sub for AuxSend/EqGain). Display "Bank pos N"
        // so the bindings panel reads the right grammar.
        case MidiBindingTarget::TrackFaderBank:       return "Bank pos " + trk() + " fader (banked)";
        case MidiBindingTarget::TrackPanBank:         return "Bank pos " + trk() + " pan (banked)";
        case MidiBindingTarget::TrackMuteBank:        return "Bank pos " + trk() + " mute (banked)";
        case MidiBindingTarget::TrackSoloBank:        return "Bank pos " + trk() + " solo (banked)";
        case MidiBindingTarget::TrackArmBank:         return "Bank pos " + trk() + " arm (banked)";
        case MidiBindingTarget::TrackAuxSendBank:
        {
            const int pos = b.targetIndex / kPackedAuxLanes;
            const int aux = b.targetIndex % kPackedAuxLanes;
            return "Bank pos " + juce::String (pos + 1)
                 + " AUX " + juce::String (aux + 1) + " send (banked)";
        }
        case MidiBindingTarget::TrackHpfFreqBank:     return "Bank pos " + trk() + " HPF (banked)";
        case MidiBindingTarget::TrackEqGainBank:
        {
            const int pos  = b.targetIndex / kPackedEqBands;
            const int band = b.targetIndex % kPackedEqBands;
            static const char* kBandNames[] = { "LF", "LM", "HM", "HF" };
            const char* bandName = (band >= 0 && band < 4) ? kBandNames[band] : "?";
            return "Bank pos " + juce::String (pos + 1)
                 + " EQ " + juce::String (bandName) + " gain (banked)";
        }
        case MidiBindingTarget::TrackEqFreqBank:
        case MidiBindingTarget::TrackEqQBank:
        {
            const int pos  = b.targetIndex / kPackedEqBands;
            const int band = b.targetIndex % kPackedEqBands;
            static const char* kBandNames[] = { "LF", "LM", "HM", "HF" };
            const char* bandName = (band >= 0 && band < 4) ? kBandNames[band] : "?";
            const char* knob = (b.target == MidiBindingTarget::TrackEqFreqBank) ? " freq" : " Q";
            return "Bank pos " + juce::String (pos + 1)
                 + " EQ " + juce::String (bandName) + juce::String (knob) + " (banked)";
        }
        case MidiBindingTarget::TrackCompThreshBank:  return "Bank pos " + trk() + " comp threshold (banked)";
        case MidiBindingTarget::TrackCompMakeupBank:  return "Bank pos " + trk() + " comp makeup (banked)";
        case MidiBindingTarget::TrackPluginParamBank: return "Bank pos " + trk() + " plugin param (banked)";

        case MidiBindingTarget::BusFader:        return "Bus " + trk() + " fader";
        case MidiBindingTarget::BusPan:          return "Bus " + trk() + " pan";
        case MidiBindingTarget::BusMute:         return "Bus " + trk() + " mute";
        case MidiBindingTarget::BusSolo:         return "Bus " + trk() + " solo";
        case MidiBindingTarget::BusHpfFreq:      return "Bus " + trk() + " HPF cutoff";
        case MidiBindingTarget::AuxLaneFader:    return "AUX " + trk() + " return";
        case MidiBindingTarget::AuxLaneMute:     return "AUX " + trk() + " mute";
        case MidiBindingTarget::AuxPluginParam:  return "AUX " + trk() + " plugin param "
                                                        + juce::String (b.paramIndex + 1);
        case MidiBindingTarget::MasterFader:     return "Master fader";

        // Mirror the grammar of the track / bus / master labels so the
        // bindings panel + right-click menu read consistently.
        case MidiBindingTarget::TrackEqEnabled:     return "Track " + trk() + " EQ on/off";
        case MidiBindingTarget::TrackCompEnabled:   return "Track " + trk() + " comp on/off";
        case MidiBindingTarget::TrackInsertBypass:  return "Track " + trk() + " insert bypass";

        case MidiBindingTarget::TrackAuxSendPrePost:
        {
            const int track = unpackTrackAuxTrack (b.targetIndex);
            const int aux   = unpackTrackAuxLane  (b.targetIndex);
            return "Track " + juce::String (track + 1)
                 + " AUX " + juce::String (aux + 1) + " pre/post";
        }

        case MidiBindingTarget::BusEqGain:
        {
            const int bus  = unpackBusEqBus  (b.targetIndex);
            const int band = unpackBusEqBand (b.targetIndex);
            static const char* kBusBandNames[] = { "LF", "MID", "HF" };
            const char* bandName = (band >= 0 && band < kBusEqBands)
                                       ? kBusBandNames[band] : "?";
            return "Bus " + juce::String (bus + 1)
                 + " EQ " + juce::String (bandName) + " gain";
        }

        case MidiBindingTarget::MasterEqLfBoost:    return "Master EQ low boost";
        case MidiBindingTarget::MasterEqHfBoost:    return "Master EQ high boost";
        case MidiBindingTarget::MasterCompThresh:   return "Master comp threshold";
        case MidiBindingTarget::MasterCompMakeup:   return "Master comp makeup";
        case MidiBindingTarget::MasterCompRatio:    return "Master comp ratio";
    }
    return "(unknown target)";
}

namespace midilearn
{
namespace
{
// Set by the UI layer (setLearnMenuShowHook) to render the learn menu
// in-window. Null until then -> showLearnMenu logs, asserts and drops the menu.
LearnMenuShowFn& learnMenuShowHook()
{
    static LearnMenuShowFn hook;
    return hook;
}

// The learn menu has no colour swatches, so none are carried over.
juce::PopupMenu popupMenuFor (const std::vector<dusk::MenuItem>& items)
{
    juce::PopupMenu menu;
    for (const auto& item : items)
    {
        switch (item.kind)
        {
            case dusk::MenuItem::Kind::header:    menu.addSectionHeader (item.text); break;
            case dusk::MenuItem::Kind::separator: menu.addSeparator(); break;
            case dusk::MenuItem::Kind::submenu:   menu.addSubMenu (item.text, popupMenuFor (item.submenu), item.enabled); break;
            case dusk::MenuItem::Kind::item:
                menu.addItem (item.text, item.enabled, item.ticked, item.action ? item.action : [] {});
                break;
        }
    }
    return menu;
}
} // namespace

void showLearnMenu (juce::Component& target,
                    Session& session,
                    MidiBindingTarget kind,
                    int index)
{
    const juce::PopupMenu menu = popupMenuFor (buildLearnMenu (session, kind, index).items());

    // The UI installs the in-window renderer at startup; a native popup must
    // never ship (Wayland policy), so a missing hook is a programming error.
    if (auto& hook = learnMenuShowHook())
    {
        hook (menu, target);
    }
    else
    {
        // Log too - the assert compiles out in release, and the menu silently
        // not opening must stay diagnosable in the field.
        juce::Logger::writeToLog ("MidiBindings::showLearnMenu: no in-window "
                                  "menu hook installed; learn menu dropped");
        jassertfalse;
    }
}

void setLearnMenuShowHook (LearnMenuShowFn fn)
{
    learnMenuShowHook() = std::move (fn);
}
} // namespace midilearn

} // namespace duskstudio
