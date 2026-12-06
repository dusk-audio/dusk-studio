#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <string>
#include <vector>

// JUCE's LV2 host writes the LV2 specifications it carries to a temp_<hex>
// folder and removes it only in its destructor, so a process that is killed or
// crashes leaves the folder behind. A process that builds the format records
// the folder as its own in a file beside it, which it holds locked for as long
// as it runs: the operating system lets go of the lock however the process
// ends, so pid reuse cannot fool the test. The next process to build the format
// in that temp folder removes every recorded folder whose record nobody holds.
// A folder with no record, another program's or another user's, is never
// touched.
namespace duskstudio::lv2temp
{
// The folder JUCE's temporary files go to in a process started from this
// executable: on macOS a folder of the executable's own among the user's
// caches, elsewhere the temp folder, whichever the executable.
std::filesystem::path juceTempDirectory (const std::filesystem::path& executable);
std::filesystem::path juceTempDirectory();

bool isFolderName (const std::string& name);

// A real folder of this user's, holding nothing but real *.lv2 folders of
// *.ttl files.
bool isSpecificationFolder (const std::filesystem::path& folder);

// The temp_<hex> folder names in the directory, sorted. The content of a
// folder is checked only when it is claimed or removed.
std::vector<std::string> folderNames (const std::filesystem::path& directory);
std::filesystem::path recordFor (const std::filesystem::path& folder);
void sweep (const std::filesystem::path& directory);

class OwnedFolder
{
public:
    OwnedFolder() = default;
    explicit OwnedFolder (const std::filesystem::path& folder);
    ~OwnedFolder();
    OwnedFolder (OwnedFolder&& other) noexcept;
    OwnedFolder& operator= (OwnedFolder&& other) noexcept;
    OwnedFolder (const OwnedFolder&) = delete;
    OwnedFolder& operator= (const OwnedFolder&) = delete;

    bool owns() const noexcept { return handle != -1; }

private:
    void release() noexcept;

    std::filesystem::path record;
    std::intptr_t handle = -1;
};

class BuildLock
{
public:
    explicit BuildLock (const std::filesystem::path& directory);
    ~BuildLock();
    BuildLock (const BuildLock&) = delete;
    BuildLock& operator= (const BuildLock&) = delete;

    bool held() const noexcept { return handle != -1; }
    const std::filesystem::path& root() const noexcept { return directory; }

private:
    std::filesystem::path directory;
    std::intptr_t handle = -1;
};

// Hold the startup lock until the new folder has its own lifetime lease.
template <typename Build>
OwnedFolder buildOwned (const std::filesystem::path& directory, Build&& build)
{
    const BuildLock lock (directory);
    if (! lock.held())
    {
        build();
        return {};
    }
    const auto& root = lock.root();
    sweep (root);
    const auto before = folderNames (root);
    build();
    const auto after = folderNames (root);
    std::vector<std::string> appeared;
    std::set_difference (after.begin(), after.end(), before.begin(), before.end(),
                         std::back_inserter (appeared));
    if (appeared.size() != 1) return {};
    const auto folder = root / std::filesystem::u8path (appeared.front());
    if (! isSpecificationFolder (folder)) return {};
    return OwnedFolder (folder);
}
} // namespace duskstudio::lv2temp
