#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <vector>

namespace duskstudio::vst3::stateblob
{
// The native host's session state for one VST3 instance: "DV31", then the
// component stream and the controller stream, each behind its u32
// little-endian length. VST3 state is dual-stream - keeping only the component
// stream loses controller-private data (UI prefs, custom curves).
inline constexpr std::uint8_t kMagic[4] = { 'D', 'V', '3', '1' };
// DV3C uses the same lengths and distinguishes an absent component from a
// component that deliberately wrote an empty stream.
inline constexpr std::uint8_t kControllerOnlyMagic[4] = { 'D', 'V', '3', 'C' };

struct Streams
{
    const std::uint8_t* component = nullptr;
    std::size_t componentSize = 0;
    const std::uint8_t* controller = nullptr;
    std::size_t controllerSize = 0;
    bool hasComponent = true;
};

namespace detail
{
inline void appendU32 (std::vector<std::uint8_t>& v, std::uint32_t x)
{
    for (int shift = 0; shift < 32; shift += 8)
        v.push_back ((std::uint8_t) ((x >> shift) & 0xffu));
}

inline bool readU32 (const std::vector<std::uint8_t>& v, std::size_t& pos, std::uint32_t& out) noexcept
{
    if (v.size() - pos < 4) return false;
    out = (std::uint32_t) v[pos]
        | ((std::uint32_t) v[pos + 1] << 8)
        | ((std::uint32_t) v[pos + 2] << 16)
        | ((std::uint32_t) v[pos + 3] << 24);
    pos += 4;
    return true;
}

inline void appendStream (std::vector<std::uint8_t>& v, const std::uint8_t* data, std::size_t size)
{
    appendU32 (v, (std::uint32_t) size);
    if (size > 0) v.insert (v.end(), data, data + size);
}
} // namespace detail

// Replaces out when the streams fit their length fields and form a valid blob.
inline bool pack (const Streams& streams, std::vector<std::uint8_t>& out)
{
    if (streams.componentSize > 0xffffffffu || streams.controllerSize > 0xffffffffu)
        return false;
    if (! streams.hasComponent && streams.componentSize != 0)
        return false;
    out.clear();
    out.reserve (sizeof (kMagic) + 8 + streams.componentSize + streams.controllerSize);
    const auto& magic = streams.hasComponent ? kMagic : kControllerOnlyMagic;
    out.insert (out.end(), std::begin (magic), std::end (magic));
    detail::appendStream (out, streams.component, streams.componentSize);
    detail::appendStream (out, streams.controller, streams.controllerSize);
    return true;
}

// The streams point into `in`, which must outlive them.
inline bool unpack (const std::vector<std::uint8_t>& in, Streams& out) noexcept
{
    if (in.size() < sizeof (kMagic) + 8)
        return false;
    const bool hasComponent = std::memcmp (in.data(), kMagic, sizeof (kMagic)) == 0;
    if (! hasComponent && std::memcmp (in.data(), kControllerOnlyMagic, sizeof (kControllerOnlyMagic)) != 0)
        return false;

    std::size_t pos = sizeof (kMagic);
    std::uint32_t componentSize = 0, controllerSize = 0;
    if (! detail::readU32 (in, pos, componentSize) || in.size() - pos < componentSize) return false;
    const std::size_t componentPos = pos;
    pos += componentSize;
    if (! detail::readU32 (in, pos, controllerSize) || in.size() - pos < controllerSize) return false;
    if (! hasComponent && componentSize != 0) return false;

    out.component = in.data() + componentPos;
    out.componentSize = componentSize;
    out.controller = in.data() + pos;
    out.controllerSize = controllerSize;
    out.hasComponent = hasComponent;
    return true;
}
} // namespace duskstudio::vst3::stateblob
