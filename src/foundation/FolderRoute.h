#pragma once

#include <filesystem>
#include <vector>

// Where symbolic links and Windows junctions lead. Apart from Fs.h, so that a header
// other files share can use it without the system headers that one brings in.
namespace dusk::fs
{
struct Route
{
    std::filesystem::path end;
    std::vector<std::filesystem::path> passed;   // every folder on the way there, the end included
    bool linked = false;                         // whether a link is on the way
};

// Where an absolute path leads, followed a name at a time as the system does it: a ".."
// behind a link leaves the folder the link leads to and not the one it is in, which the
// text of the path does not tell. What is not there is taken as it is named.
Route routeOf (const std::filesystem::path& path);

// Whether both paths lead to one file or folder. Ones that are not there compare by name.
bool isSamePlace (const std::filesystem::path& a, const std::filesystem::path& b);
} // namespace dusk::fs
