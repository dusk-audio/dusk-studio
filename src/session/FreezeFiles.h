#pragma once

#include <algorithm>
#include <cstdio>
#include <random>
#include <string>
#include <string_view>

// The audio a frozen track plays, in <session>/audio/freeze. Every render gets
// a name of its own, so a session or backup saved while a track was frozen
// finds the render it was saved with or none, never a later one.
namespace duskstudio::freezefiles
{
inline constexpr char kFolder[] = "freeze";

inline std::string trackPrefix (int trackIndex)
{
    char prefix[24] {};
    std::snprintf (prefix, sizeof prefix, "freeze_track%02d", trackIndex + 1);
    return prefix;
}

// "freeze_track01-4f6c9a02b7d1e835.wav": the track's number, then 64 random bits.
inline std::string newName (int trackIndex)
{
    std::random_device random;
    char id[24] {};
    std::snprintf (id, sizeof id, "-%08x%08x.wav", (unsigned) random(), (unsigned) random());
    return trackPrefix (trackIndex) + id;
}

// Whether freezing that track gave a file the name. Up to 0.16 every render of
// a track was called "freeze_track01.wav".
inline bool isRenderOf (std::string_view name, int trackIndex)
{
    static constexpr std::string_view kExtension { ".wav" };
    static constexpr std::size_t kIdLength = 16;
    const auto prefix = trackPrefix (trackIndex);
    if (name.substr (0, prefix.size()) != prefix) return false;
    name.remove_prefix (prefix.size());
    if (name == kExtension) return true;
    if (name.size() != 1 + kIdLength + kExtension.size() || name.front() != '-'
        || name.substr (1 + kIdLength) != kExtension)
        return false;
    const auto id = name.substr (1, kIdLength);
    return std::all_of (id.begin(), id.end(), [] (char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
} // namespace duskstudio::freezefiles
