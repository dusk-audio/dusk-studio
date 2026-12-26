#include "UnreferencedAudio.h"

#include "FreezeFiles.h"
#include "Session.h"
#include "SessionBackups.h"
#include "../foundation/Fs.h"
#include "../foundation/Json.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <set>
#include <string>
#include <string_view>
#include <system_error>

#if defined (_WIN32)
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#else
 #include <sys/stat.h>
#endif

namespace duskstudio
{
namespace
{
// The session stores its paths in the framework's file type; everything here
// works in std::filesystem terms.
template <typename File>
std::filesystem::path pathOf (const File& file)
{
    return std::filesystem::u8path (file.getFullPathName().toStdString()).lexically_normal();
}

void addRegionFiles (const AudioRegion& region, std::set<std::filesystem::path>& files)
{
    files.insert (pathOf (region.file));
    // Reversing the region again plays its source forward.
    if (region.reversedFrom)
        files.insert (pathOf (region.reversedFrom->file));
}

bool isWavName (std::string_view name)
{
    static constexpr std::string_view kExtension { ".wav" };
    return name.size() > kExtension.size()
        && std::equal (kExtension.begin(), kExtension.end(), name.end() - (std::ptrdiff_t) kExtension.size(),
                       [] (char wanted, char c) { return wanted == (char) std::tolower ((unsigned char) c); });
}

bool isFreezeRender (std::string_view name)
{
    for (int track = 0; track < Session::kNumTracks; ++track)
        if (freezefiles::isRenderOf (name, track)) return true;
    return false;
}

// Two names for one file (a symbolic or hard link, a case variant on a
// case-insensitive volume) share this. One lookup per path keeps the scan
// linear; std::filesystem::equivalent opens both files of every pair it is given.
struct FileIdentity
{
    std::uint64_t volume = 0;
    std::uint64_t high = 0;
    std::uint64_t low = 0;

    bool operator== (const FileIdentity& other) const noexcept
    {
        return volume == other.volume && high == other.high && low == other.low;
    }
};

enum class Lookup { found, missing, failed };

Lookup identify (const std::filesystem::path& path, FileIdentity& identity)
{
   #if defined (_WIN32)
    const HANDLE handle = CreateFileW (path.c_str(), 0,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        switch (GetLastError())
        {
            case ERROR_FILE_NOT_FOUND:
            case ERROR_PATH_NOT_FOUND:
            case ERROR_INVALID_NAME:
            case ERROR_INVALID_DRIVE:
            case ERROR_BAD_NETPATH:
            case ERROR_BAD_NET_NAME:
                return Lookup::missing;
            default:
                return Lookup::failed;
        }
    }
    // The 128-bit id is the only unique one on ReFS. A volume that does not
    // report it (FAT) reports it for none of its files, so ids never mix kinds.
    bool okay = false;
    FILE_ID_INFO id {};
    if (GetFileInformationByHandleEx (handle, FileIdInfo, &id, sizeof (id)))
    {
        identity.volume = id.VolumeSerialNumber;
        std::memcpy (&identity.high, id.FileId.Identifier, sizeof (identity.high));
        std::memcpy (&identity.low, id.FileId.Identifier + sizeof (identity.high), sizeof (identity.low));
        okay = true;
    }
    else if (GetLastError() == ERROR_INVALID_PARAMETER)
    {
        BY_HANDLE_FILE_INFORMATION info {};
        if (GetFileInformationByHandle (handle, &info))
        {
            identity.volume = info.dwVolumeSerialNumber;
            identity.high = 0;
            identity.low = ((std::uint64_t) info.nFileIndexHigh << 32) | info.nFileIndexLow;
            okay = true;
        }
    }
    CloseHandle (handle);
    return okay ? Lookup::found : Lookup::failed;
   #else
    struct stat info {};
    if (::stat (path.c_str(), &info) == 0)
    {
        identity.volume = (std::uint64_t) info.st_dev;
        identity.high = 0;
        identity.low = (std::uint64_t) info.st_ino;
        return Lookup::found;
    }
    return errno == ENOENT || errno == ENOTDIR ? Lookup::missing : Lookup::failed;
   #endif
}

struct References
{
    std::set<std::filesystem::path> paths;
    std::vector<FileIdentity> files;

    Lookup add (const std::filesystem::path& path)
    {
        if (path.empty() || ! paths.insert (path).second) return Lookup::found;
        FileIdentity identity;
        const auto lookup = identify (path, identity);
        if (lookup == Lookup::found) files.push_back (identity);
        return lookup;
    }

    bool hold (const std::filesystem::path& path, const FileIdentity& identity) const
    {
        return paths.count (path) != 0 || std::find (files.begin(), files.end(), identity) != files.end();
    }
};

// Every .wav name in a stored session counts, whatever key it is under, so one
// saved by a later Dusk Studio keeps its audio too.
void collectWavNames (const dusk::json::Json& root, std::set<std::string>& names)
{
    std::vector<const dusk::json::Json*> pending { &root };
    while (! pending.empty())
    {
        const auto& node = *pending.back();
        pending.pop_back();
        if (node.is_string())
        {
            const auto& text = node.get_ref<const std::string&>();
            if (isWavName (text)) names.insert (text);
        }
        else if (node.is_structured())
            for (const auto& item : node)
                pending.push_back (&item);
    }
}

// What the session's own files on disk play: session.json, its autosave and the
// backups. False, naming the one that could not be read, when any of it is unknown.
bool collectSavedCopies (const std::filesystem::path& sessionDir, std::set<std::string>& names,
                         std::filesystem::path& unreadable)
{
    std::error_code error;
    auto copies = sessionbackups::all (sessionDir, error);
    if (error)
    {
        unreadable = sessionDir / "backups";
        return false;
    }
    for (const char* name : { "session.json", "session.json.autosave" })
    {
        const auto copy = sessionDir / name;
        if (std::filesystem::status (dusk::fs::nativeIOPath (copy), error).type() != std::filesystem::file_type::not_found)
            copies.push_back (copy);
    }
    for (const auto& copy : copies)
    {
        const auto root = dusk::json::Json::parse (dusk::fs::loadFileAsString (copy), nullptr, false);
        if (! root.is_object())
        {
            unreadable = copy;
            return false;
        }
        collectWavNames (root, names);
    }
    return true;
}
} // namespace

std::set<std::filesystem::path> trackAudioFiles (const Session& session)
{
    std::set<std::filesystem::path> files;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto& track = session.track (t);
        for (const auto& region : track.regions)
            addRegionFiles (region, files);
        for (const auto& take : track.takes)
            files.insert (pathOf (take.file));
        files.insert (std::filesystem::u8path (track.frozenAudioPath.toStdString()).lexically_normal());
        files.insert (pathOf (track.frozenRegion.file));
    }
    files.erase (std::filesystem::path());
    return files;
}

UnreferencedAudio findUnreferencedAudio (const Session& session, const AudioRegion* heldRegion)
{
    UnreferencedAudio found;
    const auto sessionDir = pathOf (session.getSessionDirectory());
    const auto audioDir = pathOf (session.getAudioDirectory());
    std::error_code error;
    if (! std::filesystem::is_directory (audioDir, error))
    {
        // A session that has recorded nothing yet has no audio directory, which
        // is not a failure; anything else is.
        found.scanFailed = error && error != std::errc::no_such_file_or_directory;
        return found;
    }
    const auto freezeDir = audioDir / freezefiles::kFolder;
    found.linkedFolder = dusk::fs::linkedFolderBelow (sessionDir, freezeDir, error);
    if (error)
    {
        found.linkedFolder.clear();
        found.scanFailed = true;
    }
    if (error || ! found.linkedFolder.empty()) return found;

    auto inUse = trackAudioFiles (session);
    if (heldRegion != nullptr)
        addRegionFiles (*heldRegion, inUse);
    // A bounce loaded into the Mastering stage may live in audio/ too.
    inUse.insert (pathOf (session.mastering().sourceFile));
    References live;
    for (const auto& path : inUse)
        if (live.add (path) == Lookup::failed) found.referenceUnreadable = true;
    if (found.referenceUnreadable) return found;

    std::set<std::string> savedNames;
    if (! collectSavedCopies (sessionDir, savedNames, found.unreadableSavedCopy)) return found;
    References saved;
    for (auto name : savedNames)
    {
        std::replace (name.begin(), name.end(), '\\', '/');
        const auto named = std::filesystem::u8path (name);
        // Loading looks for a file that has gone from its place under its name in audio/.
        auto lookup = saved.add ((sessionDir / named).lexically_normal());
        if (lookup == Lookup::missing) lookup = saved.add (audioDir / named.filename());
        if (lookup == Lookup::failed) found.referenceUnreadable = true;
    }
    if (found.referenceUnreadable) return found;

    const auto scan = [&] (const std::filesystem::path& folder, bool (*offered) (std::string_view))
    {
        for (std::filesystem::directory_iterator it (folder, error), end; ! error && it != end;
             it.increment (error))
        {
            const auto path = it->path().lexically_normal();
            std::error_code entryError;
            const bool regular = it->is_regular_file (entryError);
            if (entryError) { found.scanFailed = true; continue; }
            if (! regular || ! offered (path.filename().u8string())) continue;
            FileIdentity identity;
            const auto lookup = identify (path, identity);
            if (lookup == Lookup::missing) continue;
            if (lookup == Lookup::failed) { found.scanFailed = true; continue; }
            if (live.hold (path, identity)) continue;
            const auto size = std::filesystem::file_size (path, entryError);
            if (entryError) { found.scanFailed = true; continue; }
            if (saved.hold (path, identity))
            {
                ++found.savedCopiesFiles;
                found.savedCopiesBytes += (std::int64_t) size;
                continue;
            }
            found.files.push_back (path);
            found.totalBytes += (std::int64_t) size;
        }
        if (error) found.scanFailed = true;
    };
    scan (audioDir, isWavName);
    if (std::filesystem::exists (freezeDir, error)) scan (freezeDir, isFreezeRender);
    else if (error) found.scanFailed = true;
    return found;
}
} // namespace duskstudio
