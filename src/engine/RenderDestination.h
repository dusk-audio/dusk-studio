#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>

namespace duskstudio
{
// A file to render to, and the file that was there when it was chosen. Made
// before the user is asked about replacing that file and handed to the render,
// which replaces the one they were asked about and no other: not one put there
// since, and not one a link has come to lead to since.
struct RenderDestination
{
    struct Existing
    {
        std::filesystem::path location;   // every link followed; empty when that failed
        std::uintmax_t size = 0;
        std::filesystem::file_time_type modified {};

        bool operator== (const Existing& other) const
        {
            return location == other.location && size == other.size && modified == other.modified;
        }
        bool operator!= (const Existing& other) const { return ! (*this == other); }
    };

    RenderDestination() = default;
    // Implicit, for a caller with nothing to ask: it looks at the file now.
    RenderDestination (std::filesystem::path chosen);

    std::filesystem::path file;
    std::optional<Existing> replaces;   // empty when no file was there

    // The file that `path` leads to now.
    static std::optional<Existing> existingAt (const std::filesystem::path& path);

    // Whether two paths lead to one existing file under one name. Hard links are
    // names of their own: a render replaces the name it is given and leaves the
    // others with the old file.
    static bool sameName (const std::filesystem::path& a, const std::filesystem::path& b);
};
} // namespace duskstudio
