#include "FolderRoute.h"

#include "Fs.h"

namespace dusk::fs
{
namespace
{
// How many links to follow before taking them for a circle, as the system does.
constexpr int kMostLinks = 40;

// Where a link leads. Empty for anything else.
std::filesystem::path targetOf (const std::filesystem::path& path)
{
    std::error_code notALink;
    auto target = std::filesystem::read_symlink (nativeIOPath (path), notALink);
    if (notALink) return {};
   #if defined(_WIN32)
    // A junction can hold the system's own form of the name, "\??\C:\folder". One that
    // names a volume instead is a drive mounted on the folder, which leads to no other.
    auto name = target.make_preferred().native();
    if (name.compare (0, 4, L"\\??\\") == 0 || name.compare (0, 4, L"\\\\?\\") == 0)
    {
        name.erase (0, 4);
        if (name.compare (0, 4, L"UNC\\") == 0) name.replace (0, 3, L"\\");
        else if (name.size() < 2 || name[1] != L':') return {};
        target = name;
    }
   #endif
    return target;
}

std::filesystem::path follow (const std::filesystem::path& path, int& links, Route& route)
{
    auto at = path.root_path();
    for (const auto& name : path.relative_path())
    {
        if (name.empty() || name == ".") continue;
        if (name == "..")
        {
            at = at.parent_path();
            continue;
        }
        const auto target = links > 0 ? targetOf (at / name) : std::filesystem::path {};
        if (target.empty())
            at /= name;
        else
        {
            --links;
            route.linked = true;
            at = follow (at / target, links, route);
        }
        route.passed.push_back (at);
    }
    return at;
}
} // namespace

Route routeOf (const std::filesystem::path& path)
{
    Route route;
    int links = kMostLinks;
    route.end = follow (path, links, route);
    return route;
}

bool isSamePlace (const std::filesystem::path& a, const std::filesystem::path& b)
{
    std::error_code unknown;
    return a == b || std::filesystem::equivalent (nativeIOPath (a), nativeIOPath (b), unknown);
}
} // namespace dusk::fs
