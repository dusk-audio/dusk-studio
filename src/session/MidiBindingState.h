#pragma once

#include "MidiBindings.h"
#include "../foundation/Json.h"

#include <algorithm>

namespace duskstudio
{
namespace detail
{
template <typename Json>
Json writeVst3Parameter (const std::optional<Vst3BindingParameter>& value)
{
    if (! value) return nullptr;
    const auto& parameter = *value;
    Json target;
    target["class"] = parameter.classReference;
    if (parameter.id) target["id"] = *parameter.id;
    if (! parameter.legacyVersion.empty()) target["legacy_version"] = parameter.legacyVersion;
    return target;
}

inline Vst3BindingParameter readVst3Parameter (const dusk::json::Json& target)
{
    Vst3BindingParameter parameter;
    parameter.classReference = dusk::json::getString (target, "class");
    parameter.legacyVersion = dusk::json::getString (target, "legacy_version");
    const auto id = dusk::json::getInt64 (target, "id", -1);
    if (dusk::json::has (target, "id"))
    {
        if (target["id"].is_number_integer() && ! parameter.classReference.empty() && id >= 0 && id <= 0x7fffffff)
            parameter.id = static_cast<std::uint32_t> (id);
        else
            parameter.classReference.clear();
    }
    return parameter;
}
} // namespace detail

template <typename Json>
void writeBankParamIndices (Json& entry, const MidiBinding& binding)
{
    if (binding.target != MidiBindingTarget::TrackPluginParamBank) return;
    const auto& indices = binding.bankParamIndices;
    if (std::none_of (indices.begin(), indices.end(), [] (const auto& index) { return index.has_value(); }))
    {
        entry.erase ("param_idx_banks");
        return;
    }
    auto entries = Json::array();
    for (const auto& index : indices) entries.push_back (index ? Json (*index) : Json (nullptr));
    entry["param_idx_banks"] = std::move (entries);
}

template <typename Json>
Json writeMidiBinding (const MidiBinding& binding)
{
    Json entry;
    entry["channel"]     = binding.channel;
    entry["data"]        = binding.dataNumber;
    entry["trigger"]     = static_cast<int> (binding.trigger);
    entry["target"]      = static_cast<int> (binding.target);
    entry["target_idx"]  = binding.targetIndex;
    entry["param_idx"]   = binding.paramIndex;
    entry["button_mode"] = static_cast<int> (binding.buttonMode);
    if (binding.controller)
    {
        auto& source = entry["controller"] = Json::object();
        const auto& cc = *binding.controller;
        if (! cc.input.empty()) source["input"] = cc.input;
        if (cc.bankChannel != 0)
        {
            source["bank_channel"] = cc.bankChannel;
            source["bank"] = cc.bank;
        }
        if (! cc.curve.empty()) source["curve"] = cc.curve;
    }
    if (binding.vst3Parameter)
        entry["vst3_parameter"] = detail::writeVst3Parameter<Json> (binding.vst3Parameter);
    const auto& banks = binding.vst3BankParameters;
    if (std::any_of (banks.begin(), banks.end(), [] (const auto& value) { return value.has_value(); }))
    {
        auto entries = Json::array();
        for (const auto& value : banks) entries.push_back (detail::writeVst3Parameter<Json> (value));
        entry["vst3_parameter_banks"] = std::move (entries);
    }
    writeBankParamIndices (entry, binding);
    return entry;
}

bool readControllerSource (const dusk::json::Json& entry, MidiBinding& binding);

inline void readPluginBindingParameters (const dusk::json::Json& entry, MidiBinding& binding)
{
    if (binding.target == MidiBindingTarget::TrackPluginParamBank && entry.contains ("param_idx_banks"))
    {
        const auto& values = dusk::json::array (entry, "param_idx_banks");
        auto& indices = binding.bankParamIndices;
        indices.fill (-1);
        if (values.size() == indices.size())
            for (std::size_t i = 0; i < indices.size(); ++i)
            {
                if (values[i].is_null()) indices[i].reset();
                else if (values[i].is_number_integer())
                {
                    const auto index = values[i].get<std::uint64_t>();
                    if (index <= kMaxBindingParamIndex) indices[i] = static_cast<int> (index);
                }
            }
    }
    if (dusk::json::has (entry, "vst3_parameter"))
        binding.vst3Parameter = detail::readVst3Parameter (dusk::json::child (entry, "vst3_parameter"));
    if (! dusk::json::has (entry, "vst3_parameter_banks")) return;
    const auto& entries = dusk::json::array (entry, "vst3_parameter_banks");
    auto& banks = binding.vst3BankParameters;
    if (entries.size() != banks.size())
    {
        banks.fill (Vst3BindingParameter {});
        return;
    }
    for (std::size_t i = 0; i < banks.size(); ++i)
        if (! entries[i].is_null()) banks[i] = detail::readVst3Parameter (entries[i]);
}
} // namespace duskstudio
