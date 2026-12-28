#include "MidiBindingState.h"

#include "../foundation/Json.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <string>

namespace duskstudio
{
namespace
{
constexpr int kPresetFormatVersion = 3;
}

bool readControllerSource (const dusk::json::Json& entry, MidiBinding& binding)
{
    if (! entry.contains ("controller")) return true;
    const auto& source = entry["controller"];
    const auto integer = [] (const auto& parent, const char* key, int lo, int hi)
    {
        if (! parent.contains (key) || ! parent[key].is_number_integer()) return false;
        const int n = dusk::json::getInt (parent, key, -1);
        return n >= lo && n <= hi;
    };
    if (! source.is_object() || ! integer (entry, "trigger", 0, 0)
        || ! integer (entry, "channel", 1, 16) || ! integer (entry, "data", 0, 127))
        return false;

    for (auto it = source.begin(); it != source.end(); ++it)
        if (it.key() != "input" && it.key() != "bank_channel" && it.key() != "bank" && it.key() != "curve")
            return false;
    MidiControllerSource cc;
    if (source.contains ("input"))
    {
        cc.input = dusk::json::getString (source, "input");
        if (cc.input.empty()) return false;
    }
    if (source.contains ("bank_channel") || source.contains ("bank"))
    {
        if (! integer (source, "bank_channel", 1, 16) || ! integer (source, "bank", 0, 127))
            return false;
        cc.bankChannel = source["bank_channel"].get<int>();
        cc.bank = source["bank"].get<int>();
    }
    if (source.contains ("curve"))
    {
        const auto& curve = source["curve"];
        if (! curve.is_array() || curve.size() < 2 || curve.size() > 128) return false;
        for (const auto& point : curve)
        {
            if (! point.is_array() || point.size() != 2 || ! point[0].is_number_integer()
                || ! point[1].is_number()) return false;
            const double x = point[0].get<double>(), y = point[1].get<double>();
            if (x < 0 || x > 127 || ! std::isfinite (y) || y < 0 || y > 1
                || (! cc.curve.empty() && x <= cc.curve.back().first)) return false;
            cc.curve.emplace_back (static_cast<int> (x), static_cast<float> (y));
        }
        if (cc.curve.front().first != 0 || cc.curve.back().first != 127) return false;
    }
    binding.controller = std::move (cc);
    return true;
}

std::string serializeBindingsPreset (const std::vector<MidiBinding>& binds)
{
    nlohmann::json root;
    root["format_version"] = kPresetFormatVersion;
    auto arr = nlohmann::json::array();
    for (const auto& b : binds)
        arr.push_back (writeMidiBinding<nlohmann::json> (b));
    root["bindings"] = std::move (arr);
    return root.dump (2);
}

std::optional<std::vector<MidiBinding>> deserializeBindingsPreset (const std::string& json)
{
    // Parses the format produced by serializeBindingsPreset. Returns
    // nullopt on a malformed file / wrong schema; returns an empty
    // vector for a well-formed but intentionally empty preset (valid
    // "clear all bindings" preset). Per-entry isValid() filter drops
    // garbage entries without rejecting the whole preset.
    std::vector<MidiBinding> out;
    const auto parsed = nlohmann::json::parse (json, nullptr, false);
    if (! parsed.is_object()) return std::nullopt;
    // A file from a later version can carry the same key names with different
    // meanings; parsing it as far as it happens to fit would import bindings
    // the user never made.
    if (! dusk::json::has (parsed, "format_version") || ! parsed["format_version"].is_number_integer())
        return std::nullopt;
    const auto version = dusk::json::getInt (parsed, "format_version", 0);
    if (version < 1 || version > kPresetFormatVersion)
        return std::nullopt;
    if (! parsed.contains ("bindings") || ! parsed["bindings"].is_array()) return std::nullopt;

    for (const auto& v : parsed["bindings"])
    {
        if (! v.is_object()) continue;
        MidiBinding b;
        b.channel    = std::clamp (dusk::json::getInt (v, "channel", 0), 0, 16);
        b.dataNumber = std::clamp (dusk::json::getInt (v, "data", 0), 0, 127);
        const int rawTrig = dusk::json::getInt (v, "trigger", (int) MidiBindingTrigger::CC);
        switch (rawTrig)
        {
            case (int) MidiBindingTrigger::Note:       b.trigger = MidiBindingTrigger::Note;       break;
            case (int) MidiBindingTrigger::PitchBend:  b.trigger = MidiBindingTrigger::PitchBend;  break;
            case (int) MidiBindingTrigger::MmcCommand: b.trigger = MidiBindingTrigger::MmcCommand; break;
            default:                                   b.trigger = MidiBindingTrigger::CC;         break;
        }
        const int rawTgt = dusk::json::getInt (v, "target", (int) MidiBindingTarget::None);
        // Reject unknown target ints up front so a malformed / forward-
        // version preset never injects an out-of-range enum into the
        // bindings vector (apply / describe switches have fallbacks but
        // an unknown target is dead weight either way).
        switch ((MidiBindingTarget) rawTgt)
        {
            case MidiBindingTarget::None:
            case MidiBindingTarget::TransportPlay:
            case MidiBindingTarget::TransportStop:
            case MidiBindingTarget::TransportRecord:
            case MidiBindingTarget::TransportToggle:
            case MidiBindingTarget::TrackFader:
            case MidiBindingTarget::TrackPan:
            case MidiBindingTarget::TrackMute:
            case MidiBindingTarget::TrackSolo:
            case MidiBindingTarget::TrackArm:
            case MidiBindingTarget::TrackAuxSend:
            case MidiBindingTarget::TrackHpfFreq:
            case MidiBindingTarget::TrackEqGain:
            case MidiBindingTarget::TrackEqFreq:
            case MidiBindingTarget::TrackEqQ:
            case MidiBindingTarget::TrackCompThresh:
            case MidiBindingTarget::TrackCompMakeup:
            case MidiBindingTarget::TrackPluginParam:
            case MidiBindingTarget::BusFader:
            case MidiBindingTarget::BusPan:
            case MidiBindingTarget::BusMute:
            case MidiBindingTarget::BusSolo:
            case MidiBindingTarget::BusHpfFreq:
            case MidiBindingTarget::AuxLaneFader:
            case MidiBindingTarget::AuxLaneMute:
            case MidiBindingTarget::AuxPluginParam:
            case MidiBindingTarget::MasterFader:
            // Bank-relative variants - were silently dropped, breaking preset
            // round-trip for any banked binding.
            case MidiBindingTarget::TrackFaderBank:
            case MidiBindingTarget::TrackPanBank:
            case MidiBindingTarget::TrackMuteBank:
            case MidiBindingTarget::TrackSoloBank:
            case MidiBindingTarget::TrackArmBank:
            case MidiBindingTarget::TrackAuxSendBank:
            case MidiBindingTarget::TrackHpfFreqBank:
            case MidiBindingTarget::TrackEqGainBank:
            case MidiBindingTarget::TrackEqFreqBank:
            case MidiBindingTarget::TrackEqQBank:
            case MidiBindingTarget::TrackCompThreshBank:
            case MidiBindingTarget::TrackCompMakeupBank:
            case MidiBindingTarget::TrackPluginParamBank:
            // Likewise missing from the round-trip whitelist.
            case MidiBindingTarget::TrackEqEnabled:
            case MidiBindingTarget::TrackCompEnabled:
            case MidiBindingTarget::TrackInsertBypass:
            case MidiBindingTarget::TrackAuxSendPrePost:
            case MidiBindingTarget::BusEqGain:
            case MidiBindingTarget::MasterEqLfBoost:
            case MidiBindingTarget::MasterEqHfBoost:
            case MidiBindingTarget::MasterCompThresh:
            case MidiBindingTarget::MasterCompMakeup:
            case MidiBindingTarget::MasterCompRatio:
                b.target = (MidiBindingTarget) rawTgt;
                break;
            default:
                continue; // skip this entry, unknown target
        }
        // Dropped rather than clamped: a clamped index binds a control the
        // preset never named.
        const int rawIdx = dusk::json::getInt (v, "target_idx", 0);
        if (rawIdx < 0 || rawIdx > maxTargetIndexFor (b.target)) continue;
        b.targetIndex = rawIdx;
        b.paramIndex  = std::clamp (dusk::json::getInt (v, "param_idx", 0),
                                    0, kMaxBindingParamIndex);
        if (v.contains ("button_mode"))
            b.buttonMode = (MidiButtonMode) std::clamp (dusk::json::getInt (v, "button_mode", 0), 0, 1);
        if (! readControllerSource (v, b)) return std::nullopt;
        if (version >= 2) readPluginBindingParameters (v, b);
        if (b.isValid()) out.push_back (b);
    }
    return out;
}
} // namespace duskstudio
