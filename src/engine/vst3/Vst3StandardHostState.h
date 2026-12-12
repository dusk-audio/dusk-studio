#pragma once

#include "Vst3StandardHostReference.h"
#include "Vst3StateBlob.h"
#include "../LegacyStateBase64.h"
#include "../PluginDescriptor.h"
#include "../../foundation/Base64.h"
#include "../../foundation/LegacyXmlAttributes.h"

#include <charconv>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Sessions saved while VST3 plug-ins could still run in the standard (JUCE)
// host name one by JUCE's descriptor and carry the state JUCE's host wrote.
// These read both into what the native VST3 host restores. Framework-free, so
// the session restore and its tests share one reading of the old format.
namespace duskstudio::vst3::standardhost
{
// JUCE's AudioProcessor::copyXmlToBinary: this magic, a u32 little-endian
// count, then the XML text and a terminating NUL.
inline constexpr std::uint32_t kXmlMagic = 0x21324356;

namespace detail
{
inline std::string_view trimmed (std::string_view text) noexcept
{
    while (! text.empty() && std::isspace ((unsigned char) text.front())) text.remove_prefix (1);
    while (! text.empty() && std::isspace ((unsigned char) text.back())) text.remove_suffix (1);
    return text;
}

// One child element's text as JUCE's writer laid it down: "<name>text</name>",
// or "<name/>" for none. Base64 never needs an XML escape, so the text is the
// bytes between the tags.
enum class Element { Absent, Present, Malformed };
inline Element childText (std::string_view& xml, std::string_view name, std::string_view& out)
{
    const std::string open = "<" + std::string (name) + ">";
    const std::string empty = "<" + std::string (name) + "/>";
    const std::string close = "</" + std::string (name) + ">";
    if (xml.compare (0, open.size(), open) == 0)
    {
        const auto end = xml.find (close, open.size());
        if (end == std::string_view::npos) return Element::Malformed;
        out = trimmed (xml.substr (open.size(), end - open.size()));
        xml = trimmed (xml.substr (end + close.size()));
        return Element::Present;
    }
    if (xml.compare (0, empty.size(), empty) == 0)
    {
        out = {};
        xml = trimmed (xml.substr (empty.size()));
        return Element::Present;
    }
    return Element::Absent;
}

// "<name>" in JUCE's MemoryBlock base64. False for text it could not have written.
inline Element streamBytes (std::string_view& xml, std::string_view name, std::vector<std::uint8_t>& out)
{
    out.clear();
    std::string_view text;
    const auto element = childText (xml, name, text);
    if (element != Element::Present) return element;
    if (text.empty()) return Element::Absent;
    return duskstudio::detail::decodeLegacyBlob (std::string (text), out) ? Element::Present
                                                                         : Element::Malformed;
}

inline std::string bundlePathOf (const std::string& location)
{
    // JUCE's Linux scanner could name the module inside the bundle; the native
    // host loads the bundle itself.
    const auto isBundle = [] (const std::filesystem::path& p)
    {
        auto extension = p.extension().u8string();
        for (auto& c : extension) c = (char) std::tolower ((unsigned char) c);
        return extension == ".vst3";
    };
    for (auto p = std::filesystem::u8path (location); ! p.empty(); p = p.parent_path())
    {
        if (isBundle (p)) return p.u8string();
        if (p.parent_path() == p) break;
    }
    return location;
}
} // namespace detail

// The state JUCE's VST3 host wrote - a VST3PluginState element holding the
// component and controller streams - as the native host's blob, with an empty
// blob when there is no state to restore. False leaves the session's original
// bytes available to the caller.
inline bool stateToNative (const std::vector<std::uint8_t>& standardState,
                           std::vector<std::uint8_t>& nativeState)
{
    nativeState.clear();
    if (standardState.empty()) return true;
    if (standardState.size() <= 8) return false;

    const auto u32At = [&standardState] (std::size_t at)
    {
        return (std::uint32_t) standardState[at]
             | ((std::uint32_t) standardState[at + 1] << 8)
             | ((std::uint32_t) standardState[at + 2] << 16)
             | ((std::uint32_t) standardState[at + 3] << 24);
    };
    if (u32At (0) != kXmlMagic) return false;
    const auto declared = (std::size_t) u32At (4);
    if (declared == 0 || declared != standardState.size() - 9 || standardState.back() != '\0') return false;
    std::string_view xml (reinterpret_cast<const char*> (standardState.data() + 8), declared);

    xml = detail::trimmed (xml);
    if (xml.compare (0, 5, "<?xml") == 0)
    {
        const auto end = xml.find ("?>");
        if (end == std::string_view::npos) return false;
        xml = detail::trimmed (xml.substr (end + 2));
    }
    if (xml == "<VST3PluginState/>") return true;
    static constexpr std::string_view kOpen = "<VST3PluginState>", kClose = "</VST3PluginState>";
    if (xml.size() < kOpen.size() + kClose.size() || xml.compare (0, kOpen.size(), kOpen) != 0
        || xml.compare (xml.size() - kClose.size(), kClose.size(), kClose) != 0)
        return false;
    xml = detail::trimmed (xml.substr (kOpen.size(), xml.size() - kOpen.size() - kClose.size()));

    std::vector<std::uint8_t> component, controller;
    const auto componentElement = detail::streamBytes (xml, "IComponent", component);
    const auto controllerElement = detail::streamBytes (xml, "IEditController", controller);
    if (componentElement == detail::Element::Malformed || controllerElement == detail::Element::Malformed || ! xml.empty())
        return false;
    if (componentElement == detail::Element::Absent && controllerElement == detail::Element::Absent) return true;

    stateblob::Streams streams;
    streams.component = component.data();
    streams.componentSize = component.size();
    streams.controller = controller.data();
    streams.controllerSize = controller.size();
    streams.hasComponent = componentElement == detail::Element::Present;
    return stateblob::pack (streams, nativeState);
}

// What a standard-host VST3 slot becomes on the native keys.
struct NativeReference
{
    std::string path;
    std::string pluginId;
    std::string stateBase64;
};

inline std::optional<PluginDescriptor> readLegacyDescriptor (const std::string& xml)
{
    const auto root = dusk::legacyxml::readRootAttributes (xml, "PLUGIN");
    if (! root) return std::nullopt;
    const std::string_view ending = std::string_view (xml).substr (root->endOfAttributes);
    if (ending.compare (0, 2, "/>") == 0)
    {
        if (! detail::trimmed (ending.substr (2)).empty()) return std::nullopt;
    }
    else if (ending.empty() || ending.front() != '>' || detail::trimmed (ending.substr (1)) != "</PLUGIN>")
        return std::nullopt;

    const auto attribute = [&root] (const char* name) -> std::string_view
    {
        const auto it = root->values.find (name);
        return it == root->values.end() ? std::string_view {} : std::string_view (it->second);
    };
    const auto readHash = [&attribute] (const char* name, std::int32_t& hash)
    {
        const auto text = attribute (name);
        if (text.empty()) return true;
        std::uint32_t bits = 0;
        const auto end = text.data() + text.size();
        const auto result = std::from_chars (text.data(), end, bits, 16);
        if (result.ec != std::errc {} || result.ptr != end) return false;
        const auto signedValue = bits <= static_cast<std::uint32_t> (std::numeric_limits<std::int32_t>::max())
            ? static_cast<std::int64_t> (bits) : static_cast<std::int64_t> (bits) - 0x100000000ll;
        hash = static_cast<std::int32_t> (signedValue);
        return true;
    };
    PluginDescriptor result;
    result.formatName = attribute ("format");
    result.location = attribute ("file");
    result.version = attribute ("version");
    if (result.formatName != "VST3" || result.location.empty() || result.location.find ('\0') != std::string::npos
        || ! readHash ("uniqueId", result.uniqueId) || ! readHash ("uid", result.deprecatedUid))
        return std::nullopt;
    // Older native picker rows appended a class ID to the bundle path.
    const auto classSeparator = result.location.find ('\n');
    if (classSeparator != std::string::npos && classSeparator + 1 < result.location.size())
        return std::nullopt;
    return result;
}

// False, with `out` untouched, for anything but a standard-host VST3 whose
// saved state reads back: the caller then leaves the slot as it is rather than
// move it with its state lost.
inline bool migrate (const PluginDescriptor& descriptor, const std::string& standardStateBase64,
                     NativeReference& out)
{
    if (descriptor.formatName != "VST3" || descriptor.backend != PluginBackend::JuceLegacy
        || descriptor.location.empty())
        return false;

    const auto decoded = decodeStoredStateBase64 (standardStateBase64);
    if (decoded.unreadable) return false;
    std::vector<std::uint8_t> native;
    if (! stateToNative (decoded.bytes, native)) return false;

    out.path = detail::bundlePathOf (descriptor.location);
    out.pluginId = classReference (descriptor.uniqueId, descriptor.deprecatedUid);
    out.stateBase64 = native.empty() ? std::string()
                                     : dusk::base64::encode (native.data(), native.size());
    return true;
}
} // namespace duskstudio::vst3::standardhost
