#include "DeviceStateBlob.h"
#include "DeviceManager.h"

#include "../../foundation/Json.h"
#include "../../foundation/LegacyXmlAttributes.h"

#include <nlohmann/json.hpp>

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace duskstudio::device
{
namespace
{
std::vector<int> channelIndices (const ChannelSet& cs)
{
    std::vector<int> out;
    for (int i = 0; i < ChannelSet::kMaxChannels; ++i)
        if (cs[i]) out.push_back (i);
    return out;
}

ChannelSet maskFromJsonArray (const nlohmann::json& arr)
{
    ChannelSet cs;
    for (const auto& e : arr)
        if (e.is_number_integer() || e.is_number_unsigned())
        {
            const auto v = e.get<std::int64_t>();
            if (v >= 0 && v < ChannelSet::kMaxChannels) cs.setBit ((int) v);
        }
    return cs;
}

// MSB-first base-2 mask parse, matching JUCE's BigInteger::parseString(str, 2):
// leading whitespace and a leading '-' are skipped, each '0'/'1' shifts the
// accumulator left (high bit first), and any other character is ignored while
// scanning continues to the end. Channel masks never exceed 64 bits (ChannelSet's
// documented ceiling), so a uint64 accumulator is sufficient.
ChannelSet parseMaskBase2 (const std::string& t)
{
    std::uint64_t v = 0;
    size_t i = 0;
    while (i < t.size() && std::isspace ((unsigned char) t[i])) ++i;
    if (i < t.size() && t[i] == '-') ++i;   // negative flag has no meaning for a mask
    for (; i < t.size(); ++i)
    {
        if      (t[i] == '0') v <<= 1;
        else if (t[i] == '1') v = (v << 1) | 1u;
        // any other character is skipped, matching BigInteger's digit >= base path
    }
    return ChannelSet::fromRaw (v);
}

std::optional<DeviceStateBlob> parseJson (const std::string& s)
{
    const auto j = nlohmann::json::parse (s, nullptr, false);
    if (j.is_discarded() || ! j.is_object()) return std::nullopt;

    DeviceStateBlob b;
    b.deviceType             = dusk::json::getString (j, "deviceType");
    b.setup.outputDeviceName = dusk::json::getString (j, "outputDevice");
    b.setup.inputDeviceName  = dusk::json::getString (j, "inputDevice");
    b.setup.sampleRate       = dusk::json::getDouble (j, "sampleRate", 0.0);
    b.setup.bufferSize       = dusk::json::getInt (j, "bufferSize", 0);

    // Presence of the channel array is the useDefault toggle: key absent leaves
    // useDefault*Channels at its true default and the mask cleared.
    if (dusk::json::has (j, "outputChans"))
    {
        b.setup.useDefaultOutputChannels = false;
        b.setup.outputChannels = maskFromJsonArray (dusk::json::array (j, "outputChans"));
    }
    if (dusk::json::has (j, "inputChans"))
    {
        b.setup.useDefaultInputChannels = false;
        b.setup.inputChannels = maskFromJsonArray (dusk::json::array (j, "inputChans"));
    }
    return b;
}

std::optional<DeviceStateBlob> parseLegacyXml (const std::string& s)
{
    const auto root = dusk::legacyxml::readRootAttributes (s, "DEVICESETUP");
    if (! root) return std::nullopt;
    const auto& attrs = root->values;
    const auto find = [&attrs] (const char* k) -> const std::string*
    {
        const auto it = attrs.find (k);
        return it == attrs.end() ? nullptr : &it->second;
    };

    DeviceStateBlob b;
    if (auto* v = find ("deviceType"))            b.deviceType             = *v;
    if (auto* v = find ("audioOutputDeviceName")) b.setup.outputDeviceName = *v;
    if (auto* v = find ("audioInputDeviceName"))  b.setup.inputDeviceName  = *v;
    if (auto* v = find ("audioDeviceRate"))       b.setup.sampleRate = std::strtod (v->c_str(), nullptr);
    if (auto* v = find ("audioDeviceBufferSize")) b.setup.bufferSize = (int) std::strtol (v->c_str(), nullptr, 10);

    const std::string* inCh  = find ("audioDeviceInChans");
    const std::string* outCh = find ("audioDeviceOutChans");
    b.setup.useDefaultInputChannels  = (inCh  == nullptr);
    b.setup.useDefaultOutputChannels = (outCh == nullptr);
    // Absent attribute still parses the "11" default the way JUCE does, so the
    // stored mask matches even though useDefault makes the engine ignore it.
    b.setup.inputChannels  = parseMaskBase2 (inCh  != nullptr ? *inCh  : std::string ("11"));
    b.setup.outputChannels = parseMaskBase2 (outCh != nullptr ? *outCh : std::string ("11"));
    return b;
}
} // namespace

std::string DeviceStateBlob::toJson() const
{
    nlohmann::ordered_json j;
    j["version"]      = 1;
    j["deviceType"]   = deviceType;
    j["outputDevice"] = setup.outputDeviceName;
    j["inputDevice"]  = setup.inputDeviceName;
    j["sampleRate"]   = setup.sampleRate;
    j["bufferSize"]   = setup.bufferSize;
    if (! setup.useDefaultOutputChannels) j["outputChans"] = channelIndices (setup.outputChannels);
    if (! setup.useDefaultInputChannels)  j["inputChans"]  = channelIndices (setup.inputChannels);
    return j.dump (2);
}

std::optional<DeviceStateBlob> DeviceStateBlob::parse (const std::string& blob)
{
    size_t i = 0;
    while (i < blob.size() && std::isspace ((unsigned char) blob[i])) ++i;
    if (i >= blob.size()) return std::nullopt;

    if (blob[i] == '{') return parseJson (blob);
    if (blob[i] == '<') return parseLegacyXml (blob);
    return std::nullopt;
}

DeviceIdentity DeviceManager::deviceIdentityFromState (
    const std::string& savedState) const
{
    const auto saved = DeviceStateBlob::parse (savedState);
    if (! saved) return {};
    const auto outputName = ! saved->setup.outputDeviceName.empty()
                              ? saved->setup.outputDeviceName
                              : saved->setup.inputDeviceName;
    return { saved->deviceType, outputName };
}
} // namespace duskstudio::device
