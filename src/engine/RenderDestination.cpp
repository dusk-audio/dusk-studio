#include "RenderDestination.h"

#include "../foundation/Fs.h"

#include <system_error>
#include <utility>

namespace duskstudio
{
RenderDestination::RenderDestination (std::filesystem::path chosen)
    : file (std::move (chosen)), replaces (existingAt (file))
{}

std::optional<RenderDestination::Existing> RenderDestination::existingAt (const std::filesystem::path& path)
{
    auto reached = dusk::fs::nativeIOPath (path);
    std::error_code error;
    if (! std::filesystem::is_regular_file (reached, error)) return std::nullopt;

    Existing existing;
    existing.location = std::filesystem::canonical (reached, error);
    if (error) return std::nullopt;
    reached = dusk::fs::nativeIOPath (existing.location);
    existing.size = std::filesystem::file_size (reached, error);
    if (error) return std::nullopt;
    existing.modified = std::filesystem::last_write_time (reached, error);
    if (error) return std::nullopt;
    return existing;
}

bool RenderDestination::sameName (const std::filesystem::path& a, const std::filesystem::path& b)
{
    if (a == b) return true;
    const auto first = dusk::fs::nativeIOPath (a), second = dusk::fs::nativeIOPath (b);
    std::error_code error;
    if (! std::filesystem::equivalent (first, second, error)) return false;
    return std::filesystem::hard_link_count (first, error) == 1
        || std::filesystem::canonical (first, error) == std::filesystem::canonical (second, error);
}
} // namespace duskstudio
