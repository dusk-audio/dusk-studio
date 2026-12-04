#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace duskstudio::vst3::standardhost
{
// A migrated slot names its class by JUCE's two hashes of the class id until
// the module is open and the native host can resolve them (Vst3SlotTraits).
inline constexpr std::string_view kClassReferencePrefix = "standard-vst3:";

inline std::string classReference (std::int32_t uniqueId, std::int32_t deprecatedUid)
{
    return std::string (kClassReferencePrefix) + std::to_string (uniqueId)
         + ":" + std::to_string (deprecatedUid);
}

inline bool parseClassReference (const std::string& reference,
                                 std::int32_t& uniqueId, std::int32_t& deprecatedUid) noexcept
{
    if (reference.compare (0, kClassReferencePrefix.size(), kClassReferencePrefix) != 0)
        return false;
    const auto parseInt = [] (std::string_view text, std::int32_t& out) noexcept
    {
        bool negative = false;
        if (! text.empty() && text.front() == '-') { negative = true; text.remove_prefix (1); }
        if (text.empty() || text.size() > 10) return false;
        std::int64_t value = 0;
        for (const char c : text)
        {
            if (c < '0' || c > '9') return false;
            value = value * 10 + (c - '0');
        }
        if (negative) value = -value;
        if (value < std::numeric_limits<std::int32_t>::min()
            || value > std::numeric_limits<std::int32_t>::max()) return false;
        out = (std::int32_t) value;
        return true;
    };
    const std::string_view rest = std::string_view (reference).substr (kClassReferencePrefix.size());
    const auto colon = rest.find (':');
    return colon != std::string_view::npos
        && parseInt (rest.substr (0, colon), uniqueId)
        && parseInt (rest.substr (colon + 1), deprecatedUid);
}
} // namespace duskstudio::vst3::standardhost
