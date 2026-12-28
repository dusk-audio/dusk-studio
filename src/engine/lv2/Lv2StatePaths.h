#pragma once

#include "../../foundation/FolderRoute.h"
#include "../../session/SessionBackups.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#if defined(__linux__) || defined(__APPLE__)
 #include <cerrno>
 #include <fcntl.h>
 #include <sys/stat.h>
 #include <unistd.h>
#endif

// LV2 state:mapPath translation and crash-safe generation management. Split
// out so it can be unit-tested without a lilv world or a real
// file-writing plugin (the live path is otherwise only exercised by a gated
// integration test). stateDir empty => paths pass through unchanged, matching
// the blob-only (in-memory) save behaviour.
namespace duskstudio::lv2::statepaths
{
// A slot's state folder holds one generation per save: cur/ is the latest and
// prev/ the one before it. An older one with files in it becomes kept-N/, for
// the saved copies of the session that may still name it. The files the
// generations share are in lilv's own stores, copy/ and link/.
inline constexpr const char* kKeptPrefix = "kept-";
inline constexpr const char* kReadyMarkerName = ".ready";
inline constexpr const char* kStateFileName = "state.ttl";

struct SharedStoreEntry
{
    std::filesystem::file_type type = std::filesystem::file_type::none;
    std::uintmax_t size = 0;
    std::filesystem::file_time_type writeTime {};
    std::filesystem::path symlinkTarget;

    bool operator== (const SharedStoreEntry& other) const noexcept
    {
        return type == other.type && size == other.size
            && writeTime == other.writeTime && symlinkTarget == other.symlinkTarget;
    }
};

struct SharedStoreSnapshot
{
    bool rootExisted = false;
    std::filesystem::file_time_type takenAt {};
    std::map<std::filesystem::path, SharedStoreEntry> entries;
};

// Coarsest timestamp step a session directory can land on: ext4 and XFS stamp
// nanoseconds, but ext3, HFS+ and most NFS servers stamp whole seconds and
// FAT/exFAT stamps two-second steps. A file rewritten in place at an identical
// size inside one step keeps an identical (size, mtime) pair, so anything
// stamped this close to the snapshot has to be treated as changed.
inline constexpr std::chrono::seconds kSharedStoreMtimeGranularity { 2 };

struct GenerationTransaction
{
    std::filesystem::path stateDir;
    std::filesystem::path next;
    SharedStoreSnapshot copyBefore;
    SharedStoreSnapshot linkBefore;
};

// Resolve symlinked existing prefixes while preserving a state-directory
// suffix that has not been created yet. On macOS this also normalizes the
// /var -> /private/var alias before lilv hands mapPath a canonical path.
inline std::filesystem::path normalizeStateDirectory (
    const std::filesystem::path& stateDir)
{
    if (stateDir.empty()) return {};
    std::error_code ec;
    const auto canonical = std::filesystem::weakly_canonical (stateDir, ec);
    return ec ? stateDir.lexically_normal() : canonical;
}

// The links directly in a folder, by their own names.
inline std::vector<std::filesystem::path> linksIn (const std::filesystem::path& folder, std::error_code& ec)
{
    std::vector<std::filesystem::path> links;
    std::filesystem::directory_iterator it (folder, ec);
    if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory) ec.clear();
    const std::filesystem::directory_iterator end;
    for (; ! ec && it != end; it.increment (ec))
    {
        std::error_code notALink;
        if (! std::filesystem::read_symlink (it->path(), notALink).empty()) links.push_back (it->path());
    }
    return links;
}

// The session whose folders a link makes this one use for a slot, whose own is
// <session>/state/lv2/<slot>, or for a generation or store in it. Empty when the links in
// the session's folder come through no other session, or go on to where that one keeps no
// slots: a folder of its own on a larger drive is still its own. The other session can
// have links to its folders too, so what counts is where both end. A folder that two
// sessions both link to, outside either, does not tell of the other one.
inline std::filesystem::path otherSessionHolding (const std::filesystem::path& slotDir)
{
    const auto given = slotDir.parent_path().parent_path().parent_path();
    std::error_code ec;
    const auto session = std::filesystem::canonical (given, ec);
    if (ec) return {};

    bool linked = false;
    std::vector<std::filesystem::path> used, passed;
    const auto use = [&] (const std::filesystem::path& folder)
    {
        const auto route = dusk::fs::routeOf (folder);
        used.push_back (route.end);
        passed.insert (passed.end(), route.passed.begin(), route.passed.end());
        linked = linked || route.linked;
    };
    use (session / slotDir.lexically_relative (given));
    for (const auto& link : linksIn (used.front(), ec)) use (link);
    // A cycle has no destination, and its repeated names are not sessions.
    if (ec == std::errc::too_many_symbolic_link_levels) return {};
    // Even without list permission, recovery and save can reach these by name.
    if (ec)
        for (const auto* name : { "cur", "prev", "prev.old", "next", "copy", "link" })
            use (used.front() / name);
    if (! linked) return {};

    const auto isIn = [&used] (const std::filesystem::path& folder)
    {
        return std::any_of (used.begin(), used.end(), [place = dusk::fs::routeOf (folder).end] (auto at)
        {
            for (; at.has_relative_path(); at = at.parent_path())
                if (dusk::fs::isSamePlace (at, place)) return true;
            return false;
        });
    };
    for (const auto& folder : passed)
    {
        if (! sessionbackups::holdsAnotherSession (folder, session)) continue;
        const auto slots = folder / "state" / "lv2";
        if (isIn (slots.parent_path()) || isIn (slots)) return folder;
        std::filesystem::directory_iterator other (slots, ec);
        if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory) continue;
        const std::filesystem::directory_iterator end;
        for (; ! ec && other != end; other.increment (ec))
        {
            const auto links = linksIn (other->path(), ec);
            if (ec || isIn (other->path()) || std::any_of (links.begin(), links.end(), isIn)) return folder;
        }
        // A link can still reach a writable slot by name when the directory
        // containing that name cannot be listed. Do not assume the slot is ours.
        if (ec) return folder;
    }
    return {};
}

// Match SessionSerializer's durability policy without coupling this pure
// filesystem helper to JUCE. The LV2 host currently ships on Linux and macOS;
// other platforms keep the same process-crash-safe rename protocol but omit
// the platform-specific durability sync here.
inline void syncPathBestEffort (const std::filesystem::path& path) noexcept
{
#if defined(__linux__) || defined(__APPLE__)
    int flags = O_RDONLY;
   #ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
   #endif
    const int fd = ::open (path.c_str(), flags);
    if (fd < 0) return;
    (void) ::fsync (fd);
    (void) ::close (fd);
#else
    (void) path;
#endif
}

inline void syncTreeBestEffort (const std::filesystem::path& root) noexcept
{
    std::error_code ec;
    if (! std::filesystem::exists (root, ec) || ec) return;
    std::filesystem::recursive_directory_iterator it (
        root, std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::recursive_directory_iterator end;
    while (! ec && it != end)
    {
        const auto status = it->symlink_status (ec);
        if (ec) break;
        if (std::filesystem::is_regular_file (status)
            || std::filesystem::is_directory (status))
            syncPathBestEffort (it->path());
        it.increment (ec);
    }
    syncPathBestEffort (root);
}

// Lilv treats copy/ and link/ as immutable shared stores: a changed scratch
// file gets a new revision name, and a new external path gets a new link. Keep
// the identities present before a save so commit can make only additions
// durable instead of opening and fsyncing every older sample on every autosave.
inline SharedStoreSnapshot snapshotSharedStore (
    const std::filesystem::path& root)
{
    SharedStoreSnapshot snapshot;
    snapshot.takenAt = std::filesystem::file_time_type::clock::now();
    std::error_code ec;
    const auto rootStatus = std::filesystem::symlink_status (root, ec);
    if (ec || rootStatus.type() == std::filesystem::file_type::not_found)
        return snapshot;

    snapshot.rootExisted = true;
    if (! std::filesystem::is_directory (rootStatus)) return snapshot;

    std::filesystem::recursive_directory_iterator it (
        root, std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::recursive_directory_iterator end;
    while (! ec && it != end)
    {
        const auto path = it->path();
        const auto status = it->symlink_status (ec);
        if (ec) break;

        SharedStoreEntry entry;
        entry.type = status.type();
        if (std::filesystem::is_regular_file (status))
        {
            entry.size = it->file_size (ec);
            if (ec) break;
            entry.writeTime = it->last_write_time (ec);
            if (ec) break;
        }
        else if (std::filesystem::is_symlink (status))
        {
            entry.symlinkTarget = std::filesystem::read_symlink (path, ec);
            if (ec) break;
        }
        snapshot.entries.emplace (path.lexically_relative (root), std::move (entry));
        it.increment (ec);
    }
    return snapshot;
}

struct SharedStoreSyncPlan
{
    std::vector<std::filesystem::path> files;
    std::vector<std::filesystem::path> directories;

    bool empty() const noexcept { return files.empty() && directories.empty(); }
};

inline SharedStoreSyncPlan planSharedStoreSync (
    const std::filesystem::path& root, const SharedStoreSnapshot& before)
{
    SharedStoreSyncPlan plan;
    std::set<std::filesystem::path> changedDirectories;
    std::error_code ec;
    const auto rootStatus = std::filesystem::symlink_status (root, ec);
    if (ec || rootStatus.type() == std::filesystem::file_type::not_found)
    {
        if (before.rootExisted) plan.directories.push_back (root.parent_path());
        return plan;
    }

    if (! before.rootExisted)
    {
        changedDirectories.insert (root);
        changedDirectories.insert (root.parent_path());
    }
    if (! std::filesystem::is_directory (rootStatus))
    {
        plan.directories.assign (changedDirectories.begin(), changedDirectories.end());
        return plan;
    }

    const auto rememberParents = [&] (const std::filesystem::path& path)
    {
        auto parent = path.parent_path();
        while (! parent.empty())
        {
            changedDirectories.insert (parent);
            if (parent == root) break;
            parent = parent.parent_path();
        }
    };

    std::set<std::filesystem::path> seen;
    std::filesystem::recursive_directory_iterator it (
        root, std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::recursive_directory_iterator end;
    while (! ec && it != end)
    {
        const auto path = it->path();
        const auto relative = path.lexically_relative (root);
        seen.insert (relative);
        const auto status = it->symlink_status (ec);
        if (ec) break;

        SharedStoreEntry current;
        current.type = status.type();
        if (std::filesystem::is_regular_file (status))
        {
            current.size = it->file_size (ec);
            if (ec) break;
            current.writeTime = it->last_write_time (ec);
            if (ec) break;
        }
        else if (std::filesystem::is_symlink (status))
        {
            current.symlinkTarget = std::filesystem::read_symlink (path, ec);
            if (ec) break;
        }

        const auto previous = before.entries.find (relative);
        if (previous == before.entries.end() || ! (previous->second == current))
        {
            if (std::filesystem::is_regular_file (status))
                plan.files.push_back (path);
            else if (std::filesystem::is_directory (status))
                changedDirectories.insert (path);
            rememberParents (path);
        }
        else if (std::filesystem::is_regular_file (status)
                 && current.writeTime > before.takenAt - kSharedStoreMtimeGranularity)
        {
            // Same bytes as far as (size, mtime) can tell, but too recent for
            // that pair to distinguish a rewrite in place from the file it
            // replaced. Only the file itself is at risk - its directory entry
            // is unchanged - so the parents stay out of the plan.
            plan.files.push_back (path);
        }
        it.increment (ec);
    }

    // A removed entry changes its former parent directory even though there is
    // no surviving path to visit after the transaction.
    for (const auto& [relative, entry] : before.entries)
    {
        (void) entry;
        if (seen.find (relative) == seen.end()) rememberParents (root / relative);
    }

    plan.directories.assign (changedDirectories.begin(), changedDirectories.end());
    const auto depth = [] (const std::filesystem::path& path)
    {
        return std::distance (path.begin(), path.end());
    };
    std::sort (plan.directories.begin(), plan.directories.end(),
               [&] (const auto& a, const auto& b)
               {
                   const auto aDepth = depth (a);
                   const auto bDepth = depth (b);
                   return aDepth != bDepth ? aDepth > bDepth : a < b;
               });
    return plan;
}

inline void applySharedStoreSyncPlan (const SharedStoreSyncPlan& plan) noexcept
{
    for (const auto& file : plan.files) syncPathBestEffort (file);
    // Deepest first: persist each new directory's contents before its name in
    // the parent, then finally persist a newly-created shared-store root.
    for (const auto& directory : plan.directories) syncPathBestEffort (directory);
}

inline bool generationIsReady (const std::filesystem::path& generation)
{
    std::ifstream marker (generation / kReadyMarkerName, std::ios::binary);
    std::string markerContents;
    std::getline (marker, markerContents);
    return markerContents == "ready"
        && marker.peek() == std::char_traits<char>::eof();
}

inline bool generationMatches (const std::filesystem::path& generation,
                               std::string_view serializedState)
{
    if (serializedState.empty()) return false;
    const auto stateFile = generation / kStateFileName;
    std::error_code ec;
    const auto size = std::filesystem::file_size (stateFile, ec);
    if (ec || size != serializedState.size()) return false;

    std::ifstream input (stateFile, std::ios::binary);
    if (! input) return false;
    std::array<char, 4096> buffer {};
    size_t offset = 0;
    while (offset < serializedState.size())
    {
        const auto remaining = serializedState.size() - offset;
        const auto chunk = remaining < buffer.size() ? remaining : buffer.size();
        input.read (buffer.data(), static_cast<std::streamsize> (chunk));
        if (input.gcount() != static_cast<std::streamsize> (chunk)
            || std::memcmp (buffer.data(), serializedState.data() + offset, chunk) != 0)
            return false;
        offset += chunk;
    }
    return ! input.bad();
}

enum class StateFileRead { missing, read, failed };

// libstdc++ throws from the stream iterator when a read fails partway (EIO);
// libc++ ends the read early in silence, which the size taken up front catches.
inline StateFileRead readStateFile (const std::filesystem::path& file,
                                    std::vector<std::uint8_t>& bytes)
{
    bytes.clear();
    std::error_code ec;
    const auto status = std::filesystem::status (file, ec);
    if (status.type() == std::filesystem::file_type::not_found)
        return StateFileRead::missing;
    if (! std::filesystem::is_regular_file (status)) return StateFileRead::failed;
    const auto size = std::filesystem::file_size (file, ec);
    if (ec) return StateFileRead::failed;

    std::ifstream input (file, std::ios::binary);
    if (! input) return StateFileRead::failed;
    try
    {
        bytes.assign (std::istreambuf_iterator<char> (input), std::istreambuf_iterator<char>());
    }
    catch (const std::ios_base::failure&)
    {
        bytes.clear();
        return StateFileRead::failed;
    }
    if (bytes.size() != size)
    {
        bytes.clear();
        return StateFileRead::failed;
    }
    return StateFileRead::read;
}

// Releases before generation-managed state still created cur/ for every LV2
// slot, including blob-only slots, but never wrote state.ttl or .ready there.
// Those two files therefore distinguish a managed cur/ (which must match the
// persisted blob) from the legacy restore root (which the blob parser may use).
// Treat an inspection error conservatively as managed so unreadable new state
// cannot silently fall through to a potentially wrong file-backed restore.
inline bool generationUsesManagedFormat (const std::filesystem::path& generation)
{
    const auto markerExists = [] (const std::filesystem::path& marker)
    {
        std::error_code ec;
        const auto status = std::filesystem::symlink_status (marker, ec);
        // A dangling symlink or unreadable marker is still evidence of the
        // managed format and must take the strict failure path.
        if (ec == std::errc::no_such_file_or_directory) return false;
        return ec || status.type() != std::filesystem::file_type::not_found;
    };
    return markerExists (generation / kStateFileName)
        || markerExists (generation / kReadyMarkerName);
}

inline bool isWithin (const std::filesystem::path& root,
                      const std::filesystem::path& candidate)
{
    const auto relative = candidate.lexically_relative (root);
    return ! relative.empty() && relative != std::filesystem::path (".")
        && *relative.begin() != std::filesystem::path ("..");
}

// The state folders of every slot in the session, or only this one's when a link
// has put it somewhere else.
inline std::filesystem::path slotsFolder (const std::filesystem::path& stateDir)
{
    const auto parent = stateDir.parent_path();
    return parent.filename() == "lv2" ? parent : stateDir;
}

// An absolute path without "." and "..", with the links in it by their own names, but for
// one that a ".." comes right behind.
inline std::filesystem::path withoutDots (const std::filesystem::path& path)
{
    auto plain = path.root_path();
    for (const auto& name : path.relative_path())
    {
        if (name.empty() || name == ".") continue;
        std::error_code unknown;
        if (name != "..") plain /= name;
        else plain = (std::filesystem::is_symlink (plain, unknown) ? dusk::fs::routeOf (plain).end : plain).parent_path();
    }
    return plain;
}

// The file each link names in turn, from the one a link itself does to the last.
inline std::vector<std::filesystem::path> linkTargets (const std::filesystem::path& link)
{
    std::vector<std::filesystem::path> targets;
    for (auto file = link; targets.size() < 8; targets.push_back (file))
    {
        std::error_code ec;
        const auto target = std::filesystem::read_symlink (file, ec);
        if (ec) break;
        file = withoutDots (file.parent_path() / target);
    }
    return targets;
}

// The file a link leads to, through others on the way, whether or not it is there.
inline std::filesystem::path linkedFile (const std::filesystem::path& link)
{
    std::error_code ec;
    const auto file = std::filesystem::canonical (link, ec);
    if (! ec) return file;
    const auto targets = linkTargets (link);
    return targets.empty() ? link : targets.back();
}

// Every generation in a state folder: all its folders but lilv's stores.
inline std::vector<std::filesystem::path> generationsIn (const std::filesystem::path& stateDir,
                                                         std::error_code& ec)
{
    std::vector<std::filesystem::path> generations;
    std::filesystem::directory_iterator it (stateDir, ec);
    const std::filesystem::directory_iterator end;
    while (! ec && it != end)
    {
        const auto name = it->path().filename().u8string();
        const auto status = it->symlink_status (ec);
        if (ec) break;
        if (name != "copy" && name != "link" && std::filesystem::is_directory (status))
            generations.push_back (it->path());
        it.increment (ec);
    }
    return generations;
}

inline std::vector<std::filesystem::path> keptGenerations (const std::filesystem::path& stateDir,
                                                           std::error_code& ec)
{
    auto kept = generationsIn (stateDir, ec);
    kept.erase (std::remove_if (kept.begin(), kept.end(), [] (const auto& generation)
                {
                    return generation.filename().u8string().rfind (kKeptPrefix, 0) != 0;
                }), kept.end());
    return kept;
}

// Whether a generation holds more than the state text, which every saved copy
// of the session has as well. A dangling link counts: it names a file the user
// can put back.
inline bool holdsFiles (const std::filesystem::path& generation)
{
    std::error_code ec;
    std::filesystem::directory_iterator it (generation, ec);
    const std::filesystem::directory_iterator end;
    while (! ec && it != end)
    {
        const auto name = it->path().filename().u8string();
        if (name != kStateFileName && name != "manifest.ttl" && name != kReadyMarkerName)
            return true;
        it.increment (ec);
    }
    return ec && ec != std::errc::no_such_file_or_directory;
}

// Whether a generation can stand in for another one that has this state and files.
inline bool matchesWithFiles (const std::filesystem::path& generation, std::string_view serializedState)
{
    return generationMatches (generation, serializedState) && holdsFiles (generation);
}

// Takes a generation out of the rotation. The state folder changes before
// session.json is written, so the last good session file can name it as well as
// a backup: with files in it, it stays until dropKeptGenerations is told that
// nothing does. One without files, or the same as one that stays, is removed.
// Returns what that removed.
inline std::uintmax_t retireGeneration (const std::filesystem::path& stateDir,
                                        const std::filesystem::path& generation,
                                        std::error_code& ec)
{
    ec.clear();
    std::vector<std::uint8_t> state;
    const auto read = readStateFile (generation / kStateFileName, state);
    bool keep = read == StateFileRead::failed
             || (read == StateFileRead::read && holdsFiles (generation));
    std::vector<std::filesystem::path> kept;
    if (keep)
    {
        kept = keptGenerations (stateDir, ec);
        if (ec) return 0;
        auto staying = kept;
        staying.push_back (stateDir / "cur");
        staying.push_back (stateDir / "prev");
        const std::string_view text { reinterpret_cast<const char*> (state.data()), state.size() };
        keep = std::none_of (staying.begin(), staying.end(), [&] (const auto& other)
        {
            return other != generation && matchesWithFiles (other, text);
        });
    }
    if (! keep) return std::filesystem::remove_all (generation, ec);

    auto name = stateDir / (std::string (kKeptPrefix) + "1");
    for (int number = 2; std::find (kept.begin(), kept.end(), name) != kept.end(); ++number)
        name = stateDir / (kKeptPrefix + std::to_string (number));
    std::filesystem::rename (generation, name, ec);
    return 0;
}

// Leaves cur/ free for another generation. What it held becomes prev/, whose
// own retires. Nothing is lost if this stops half way.
inline bool makeRoomForGeneration (const std::filesystem::path& stateDir, std::error_code& ec)
{
    const auto cur = stateDir / "cur";
    const auto prev = stateDir / "prev";
    const bool hasCur = std::filesystem::exists (cur, ec);
    if (ec || ! hasCur) return ! ec;
    const bool hasPrev = std::filesystem::exists (prev, ec);
    if (! ec && hasPrev) retireGeneration (stateDir, prev, ec);
    if (! ec) std::filesystem::rename (cur, prev, ec);
    if (ec) return false;
    syncPathBestEffort (stateDir);
    return true;
}

// The files in lilv's stores that the generations link to, there or not. False when one
// of the generations cannot be read.
inline bool findSharedFiles (const std::filesystem::path& stateDir, std::set<std::filesystem::path>& linked)
{
    std::error_code ec;
    const std::array<std::filesystem::path, 2> sharedRoots { stateDir / "copy", stateDir / "link" };
    const auto generations = generationsIn (stateDir, ec);
    if (ec) return false;
    for (const auto& generation : generations)
    {
        std::filesystem::recursive_directory_iterator it (generation, ec);
        const std::filesystem::recursive_directory_iterator end;
        while (! ec && it != end)
        {
            if (std::filesystem::is_symlink (it->symlink_status (ec)) && ! ec)
            {
                const auto target = std::filesystem::read_symlink (it->path(), ec);
                if (! ec)
                {
                    const auto resolved = (target.is_absolute()
                        ? target : it->path().parent_path() / target).lexically_normal();
                    for (const auto& root : sharedRoots)
                        if (isWithin (root, resolved)) linked.insert (resolved);
                }
            }
            if (ec) break;
            it.increment (ec);
        }
        // What a generation that cannot be read refers to is not known.
        if (ec) return false;
    }
    return true;
}

// Lilv uses symlinks from each saved generation into stable copy/link stores so
// unchanged banks are not duplicated. Retain only entries some generation
// references; older revisions otherwise accumulate for the lifetime of the
// session. This walks the whole store, so callers run it only when a rotation
// can actually have dropped the last reference to something.
inline void pruneUnreferencedSharedFiles (const std::filesystem::path& stateDir) noexcept
{
    std::error_code ec;
    const auto absoluteState = std::filesystem::absolute (stateDir, ec).lexically_normal();
    if (ec) return;
    const std::array<std::filesystem::path, 2> sharedRoots {
        absoluteState / "copy", absoluteState / "link" };
    std::set<std::filesystem::path> referenced;
    if (! findSharedFiles (absoluteState, referenced)) return;

    for (const auto& root : sharedRoots)
    {
        // A store that is a link belongs to another slot or session, whose
        // generations were not read here.
        if (std::filesystem::symlink_status (root, ec).type() != std::filesystem::file_type::directory)
        {
            ec.clear();
            continue;
        }
        std::vector<std::filesystem::path> directories;
        std::filesystem::recursive_directory_iterator it (
            root, std::filesystem::directory_options::skip_permission_denied, ec);
        const std::filesystem::recursive_directory_iterator end;
        if (ec) { ec.clear(); continue; }
        while (! ec && it != end)
        {
            const auto path = std::filesystem::absolute (it->path(), ec).lexically_normal();
            if (ec) break;
            const auto status = it->symlink_status (ec);
            if (ec) break;
            if (std::filesystem::is_directory (status))
                directories.push_back (path);
            else if (referenced.find (path) == referenced.end())
            {
                // A locked or permission-denied orphan must not prevent the
                // rest of the shared store from being swept.
                std::error_code removeError;
                std::filesystem::remove (path, removeError);
            }
            it.increment (ec);
        }
        ec.clear();
        for (auto dir = directories.rbegin(); dir != directories.rend(); ++dir)
        {
            std::filesystem::remove (*dir, ec); // removes empty directories only
            ec.clear();
        }
    }
}

// Removes every kept generation whose state isNamed turns down, and the shared
// files only those used. One whose state text cannot be read stays.
template <typename IsNamed>
void dropKeptGenerations (const std::filesystem::path& stateDir, const IsNamed& isNamed)
{
    std::error_code ec;
    std::uintmax_t removed = 0;
    for (const auto& kept : keptGenerations (stateDir, ec))
    {
        std::vector<std::uint8_t> state;
        if (readStateFile (kept / kStateFileName, state) == StateFileRead::read && ! isNamed (state))
            removed += std::filesystem::remove_all (kept, ec);
    }
    if (removed > 0) pruneUnreferencedSharedFiles (stateDir);
}

// lilv takes a file that was missing already for one of the session's own, and
// links the new generation to a copy it could not make. The link in cur/ leads
// to the user's file, on a drive that may only be unplugged, so that one stays.
// A link into link/ is right as it is, missing file or not: it can lead to
// another file than cur/ has under the same name.
inline void keepLinksToMissingFiles (const std::filesystem::path& cur, const std::filesystem::path& next)
{
    std::error_code ec;
    std::vector<std::filesystem::path> dangling;
    std::filesystem::recursive_directory_iterator it (next, ec);
    const std::filesystem::recursive_directory_iterator end;
    while (! ec && it != end)
    {
        if (std::filesystem::is_symlink (it->symlink_status (ec)))
        {
            std::error_code failed;
            const auto target = it->path().parent_path() / std::filesystem::read_symlink (it->path(), failed);
            if (! failed && std::filesystem::symlink_status (target, failed).type() == std::filesystem::file_type::not_found)
                dangling.push_back (it->path());
        }
        if (! ec) it.increment (ec);
    }
    for (const auto& link : dangling)
    {
        const auto carried = std::filesystem::read_symlink (cur / link.lexically_relative (next), ec);
        if (! ec && std::filesystem::remove (link, ec)) std::filesystem::create_symlink (carried, link, ec);
    }
}

inline bool sameContents (const std::filesystem::path& a, const std::filesystem::path& b)
{
    std::error_code ec;
    if (std::filesystem::equivalent (a, b, ec)) return true;
    const auto size = std::filesystem::file_size (a, ec);
    if (ec || std::filesystem::file_size (b, ec) != size || ec) return false;

    std::ifstream first (a, std::ios::binary), second (b, std::ios::binary);
    std::vector<char> one (65536), two (one.size());
    for (std::uintmax_t left = size; left > 0;)
    {
        const auto chunk = static_cast<std::size_t> (std::min<std::uintmax_t> (left, one.size()));
        if (! first.read (one.data(), static_cast<std::streamsize> (chunk))
            || ! second.read (two.data(), static_cast<std::streamsize> (chunk))
            || std::memcmp (one.data(), two.data(), chunk) != 0)
            return false;
        left -= chunk;
    }
    return first && second;
}

// The file in a store that has the contents of this one, put there by `put` when none
// has. A second one of the same name keeps the extension: plug-ins go by it. A name in
// `linked` whose file has gone stays free, or what links to it would come to this one.
template <typename Put>
std::filesystem::path storedAs (const std::filesystem::path& name, const std::filesystem::path& file,
                                const std::filesystem::path& store, const std::set<std::filesystem::path>& linked,
                                Put&& put, std::error_code& ec)
{
    ec.clear();
    auto stored = store / name;
    for (int number = 2;; ++number)
    {
        std::error_code unknown;
        if (std::filesystem::exists (std::filesystem::symlink_status (stored, unknown)))
        {
            if (sameContents (file, stored)) return stored;
        }
        else if (linked.count (stored) == 0)
        {
            put (file, stored);
            return stored;
        }
        stored = store / name.stem();
        stored += "-" + std::to_string (number);
        stored += name.extension();
    }
}

inline std::filesystem::path storedCopy (const std::filesystem::path& file, const std::filesystem::path& store,
                                         std::error_code& ec)
{
    return storedAs (file.filename(), file, store, {},
                     [&ec] (const auto& from, const auto& to) { std::filesystem::copy_file (from, to, ec); }, ec);
}

// The path in lilv's store for a file that a slot's own state names. Each save gives the
// names in cur/ to the files anew, by those of the files in the store. A plug-in that kept
// its name in cur/ would come to another file by it after a few saves, or to none, and the
// next save would go without it. So a file that is not in the store yet is put there, as
// is one whose name there has lost the extension, and the name in cur/ becomes a link to
// it. Where that cannot be done the plug-in gets the name in cur/. `linked` is what
// findSharedFiles finds, kept from one file of a restore to the next.
inline std::filesystem::path pathInStore (const std::filesystem::path& stateDir, const std::filesystem::path& given,
                                          std::optional<std::set<std::filesystem::path>>& linked)
{
    const auto store = stateDir / "copy";
    const auto file = linkedFile (given);
    if (isWithin (store, file) && file.extension() == given.extension()) return file;

    std::error_code ec;
    std::filesystem::create_directories (store, ec);
    if (ec || std::filesystem::is_symlink (store, ec) || ec) return given;
    if (! linked)
    {
        std::set<std::filesystem::path> found;
        if (! findSharedFiles (stateDir, found)) return given;
        linked = std::move (found);
    }
    const auto stored = storedAs (given.filename(), file, store, *linked, [&ec] (const auto& from, const auto& to)
    {
        std::filesystem::create_hard_link (from, to, ec);
        if (! ec) return;
        ec.clear();
        std::filesystem::copy_file (from, to, ec);
        if (! ec) syncPathBestEffort (to);
    }, ec);
    if (ec) return given;
    auto link = given;
    std::error_code unknown;
    do link += ".dusk-link";
    while (std::filesystem::exists (std::filesystem::symlink_status (link, unknown)));
    std::filesystem::create_symlink (stored.lexically_relative (given.parent_path()), link, ec);
    if (ec) return given;
    std::filesystem::rename (link, given, ec);
    if (! ec) return stored;
    std::filesystem::remove (link, unknown);
    return given;
}

// A restored plug-in keeps the paths it was given. After a Save As they lead to
// the folder of the session before, and in a duplicated track to the first one's.
// lilv links a new generation to those files as to any of the user's, though they
// go once no generation over there needs them. So next/ gets copies instead.
// isState tells the files in a state folder from the user's.
//
// One can have gone from there already: this slot's last save has it then, or
// the other slot has just saved without it, which made its cur/ its prev/.
//
// To a file of the user's that is missing lilv links by the path the plug-in has,
// which can be a link over there: next/ gets one straight to where the file was.
template <typename IsState>
bool copyFilesOfOtherFolders (const std::filesystem::path& stateDir, const IsState& isState, std::error_code& ec)
{
    ec.clear();
    const auto next = stateDir / "next";
    std::vector<std::filesystem::path> links;
    std::filesystem::recursive_directory_iterator it (next, ec);
    const std::filesystem::recursive_directory_iterator end;
    while (! ec && it != end)
    {
        if (std::filesystem::is_symlink (it->symlink_status (ec))) links.push_back (it->path());
        if (! ec) it.increment (ec);
    }
    if (ec) return false;

    const auto isThere = [] (const std::filesystem::path& file)
    {
        std::error_code unknown;
        return std::filesystem::is_regular_file (file, unknown);
    };
    for (const auto& link : links)
    {
        auto file = linkedFile (link);
        if (isWithin (stateDir, file)) continue;
        if (! isState (file))
        {
            const auto way = linkTargets (link);
            if (std::none_of (way.begin(), way.end(), [&] (const auto& hop)
                              { return ! isWithin (stateDir, hop) && isState (hop); }))
                continue;
        }
        else if (! isThere (file))
        {
            auto cur = file.parent_path();
            while (cur.has_relative_path() && cur.filename() != "cur") cur = cur.parent_path();
            const auto rotated = cur.has_relative_path()
                ? linkedFile (cur.parent_path() / "prev" / file.lexically_relative (cur)) : file;
            file = linkedFile (stateDir / "cur" / link.lexically_relative (next));
            if (! isThere (file)) file = rotated;
        }
        const bool usersOwn = ! isWithin (stateDir, file) && ! isState (file);
        if (! usersOwn && ! isThere (file)) continue;

        const auto target = usersOwn ? file : storedCopy (file, stateDir / "copy", ec);
        if (! ec) std::filesystem::remove (link, ec);
        if (! ec) std::filesystem::create_symlink (usersOwn ? target : target.lexically_relative (link.parent_path()),
                                                   link, ec);
        if (ec) return false;
    }
    return true;
}

// Two saves can name their files alike and hold different ones: a looper writes
// loop.wav into every generation. A closing comment with a hash over the files
// makes the state text of each its own, so a backup finds the files it was
// saved with, and tells a state that had files from one that never did.
inline constexpr std::string_view kFilesStamp = "\n# files ";
inline constexpr std::size_t kFilesStampSize = kFilesStamp.size() + 16 + 1;

inline bool stampFiles (const std::filesystem::path& generation, std::error_code& ec, bool snapshot = false)
{
    ec.clear();
    if (! holdsFiles (generation)) return true;

    std::map<std::string, std::filesystem::path> files;
    std::filesystem::recursive_directory_iterator it (generation, ec);
    const std::filesystem::recursive_directory_iterator end;
    while (! ec && it != end)
    {
        const auto status = it->symlink_status (ec);
        if (! ec && (std::filesystem::is_symlink (status) || std::filesystem::is_regular_file (status)))
            files.emplace (it->path().lexically_relative (generation).generic_u8string(), it->path());
        if (! ec) it.increment (ec);
    }
    if (ec) return false;

    std::uint64_t hash = 14695981039346656037ull;
    const auto add = [&hash] (const char* bytes, std::size_t size)
    {
        for (std::size_t i = 0; i < size; ++i)
            hash = (hash ^ static_cast<unsigned char> (bytes[i])) * 1099511628211ull;
    };
    // A snapshot can land in another slot. Its copy/ may have the very same
    // names there for different recordings. Give the snapshot its own stamp
    // over the bytes, leaving ordinary saves free to reuse the store names.
    if (snapshot) add ("\0", 1);
    for (const auto& [name, file] : files)
    {
        if (name == kStateFileName) continue;
        add (name.c_str(), name.size() + 1);
        // A link into the shared stores has a new target for new contents.
        auto target = std::filesystem::read_symlink (file, ec);
        // A snapshot keeps an external sample by its final location. The
        // intermediate link name alone is only unique inside its own slot.
        if (! ec && snapshot) target = linkedFile (file);
        if (! ec && (! snapshot || ! isWithin (generation.parent_path(), target)))
        {
            const auto text = target.generic_u8string();
            if (snapshot) add ("L", 1);
            add (text.c_str(), text.size() + 1);
            continue;
        }
        ec.clear();
        if (snapshot) add ("F", 1);
        std::ifstream input (file, std::ios::binary);
        std::array<char, 65536> buffer;
        while (input)
        {
            input.read (buffer.data(), static_cast<std::streamsize> (buffer.size()));
            add (buffer.data(), static_cast<std::size_t> (input.gcount()));
        }
        if (! input.eof() || input.bad())
        {
            ec = std::make_error_code (std::errc::io_error);
            return false;
        }
    }

    std::string stamp (kFilesStamp);
    for (int shift = 60; shift >= 0; shift -= 4)
        stamp += "0123456789abcdef"[(hash >> shift) & 15u];
    std::ofstream state (generation / kStateFileName, std::ios::binary | std::ios::app);
    state << stamp << '\n';
    state.close();
    if (state) return true;
    ec = std::make_error_code (std::errc::io_error);
    return false;
}

inline bool stampedWithFiles (std::string_view serializedState)
{
    return serializedState.size() >= kFilesStampSize
        && serializedState.substr (serializedState.size() - kFilesStampSize,
                                   kFilesStamp.size()) == kFilesStamp;
}

// Whether a state can depend on files in its generation. Text from before the
// stamp is searched for the ways lilv writes a file: "name"^^atom:Path, and a
// reference without a scheme since. Text that only looks like one gets the
// answer that needs the state folder, never the one that skips it.
inline bool mayNameFiles (std::string_view serializedState)
{
    if (stampedWithFiles (serializedState)) return true;
    for (const auto* spelling : { "atom:Path", "atom#Path", "<file:" })
        if (serializedState.find (spelling) != std::string_view::npos) return true;
    for (auto open = serializedState.find ('<'); open != std::string_view::npos;
         open = serializedState.find ('<', open + 1))
    {
        const auto reference = serializedState.substr (open, serializedState.find ('>', open) - open);
        if (reference.find (':') == std::string_view::npos) return true;
    }
    return false;
}

// Publish an already-marked next/ without deleting prev/ first. prev.old is
// retained until next/ has become cur/, so every intermediate state has at
// least one recoverable generation.
inline bool publishReadyNext (const std::filesystem::path& stateDir,
                              std::error_code& ec)
{
    const auto cur = stateDir / "cur";
    const auto prev = stateDir / "prev";
    const auto older = stateDir / "prev.old";
    const auto next = stateDir / "next";

    if (! std::filesystem::is_directory (next, ec) || ec
        || ! generationIsReady (next))
    {
        if (! ec) ec = std::make_error_code (std::errc::state_not_recoverable);
        return false;
    }

    const bool hadCur = std::filesystem::exists (cur, ec);
    if (ec) return false;
    bool hadPrev = std::filesystem::exists (prev, ec);
    if (ec) return false;
    const bool hadOlder = std::filesystem::exists (older, ec);
    if (ec) return false;

    // Finish housekeeping from an earlier interrupted rotation before starting
    // another. If prev/ exists, prev.old is strictly older and retires.
    if (hadOlder)
    {
        if (! hadPrev)
        {
            std::filesystem::rename (older, prev, ec);
            if (ec) return false;
            syncPathBestEffort (stateDir);
            hadPrev = true;
        }
        else
        {
            retireGeneration (stateDir, older, ec);
            if (ec) return false;
            syncPathBestEffort (stateDir);
        }
    }

    if (! hadCur)
    {
        std::filesystem::rename (next, cur, ec);
        if (ec) return false;
        syncPathBestEffort (stateDir);
        std::error_code ignored;
        std::filesystem::remove (cur / kReadyMarkerName, ignored);
        syncPathBestEffort (cur);
        syncPathBestEffort (stateDir);
        return true;
    }

    if (hadPrev)
    {
        std::filesystem::rename (prev, older, ec);
        if (ec) return false;
        syncPathBestEffort (stateDir);
    }

    std::filesystem::rename (cur, prev, ec);
    if (ec)
    {
        const auto rotationError = ec;
        if (hadPrev)
        {
            std::error_code ignored;
            std::filesystem::rename (older, prev, ignored);
        }
        ec = rotationError;
        return false;
    }
    syncPathBestEffort (stateDir);

    std::filesystem::rename (next, cur, ec);
    if (ec)
    {
        const auto publishError = ec;
        std::error_code rollbackError;
        std::filesystem::rename (prev, cur, rollbackError);
        if (! rollbackError && hadPrev)
        {
            std::error_code ignored;
            std::filesystem::rename (older, prev, ignored);
        }
        ec = publishError;
        return false;
    }
    syncPathBestEffort (stateDir);

    std::error_code ignored;
    std::filesystem::remove (cur / kReadyMarkerName, ignored);
    retireGeneration (stateDir, older, ignored);
    syncPathBestEffort (cur);
    syncPathBestEffort (stateDir);
    return true;
}

// The generation a persisted state blob was saved with: the one whose state.ttl
// holds those exact bytes, however old, and one that still has files before one that
// has none. Without a blob, or with one from before generations were managed, the
// latest. Empty when the folder holds none. state_not_recoverable means that none is
// the blob's; any other error, that the folder could not be read.
inline std::filesystem::path generationFor (const std::filesystem::path& stateDir,
                                            std::string_view serializedState,
                                            std::error_code& ec)
{
    ec.clear();
    const auto cur = stateDir / "cur";
    const auto prev = stateDir / "prev";
    const auto older = stateDir / "prev.old";
    const auto next = stateDir / "next";

    if (! std::filesystem::exists (stateDir, ec) || ec) return {};
    const bool hasCur = std::filesystem::exists (cur, ec);
    if (ec) return {};
    const bool hasPrev = std::filesystem::exists (prev, ec);
    if (ec) return {};
    const bool hasOlder = std::filesystem::exists (older, ec);
    if (ec) return {};
    const bool hasNext = std::filesystem::exists (next, ec);
    if (ec) return {};
    const bool nextIsReady = hasNext && generationIsReady (next);

    if (! serializedState.empty())
    {
        std::filesystem::path withoutFiles;
        const auto isTheOne = [&] (const std::filesystem::path& generation)
        {
            if (! generationMatches (generation, serializedState)) return false;
            if (holdsFiles (generation)) return true;
            if (withoutFiles.empty()) withoutFiles = generation;
            return false;
        };
        if (hasCur && isTheOne (cur)) return cur;
        if (hasPrev && isTheOne (prev)) return prev;
        if (nextIsReady && isTheOne (next)) return next;

        const auto generations = generationsIn (stateDir, ec);
        if (ec) return {};
        const auto match = std::find_if (generations.begin(), generations.end(), [&] (const auto& generation)
        {
            return generation != next && isTheOne (generation);
        });
        if (match != generations.end()) return *match;
        if (! withoutFiles.empty()) return withoutFiles;

        // A pre-generation, blob-only session has no directories and remains
        // compatible with the string parser. Once generations exist, however,
        // resolving a non-matching blob against arbitrary cur/ files can hand
        // a restored plugin the wrong sample bank. Refuse that ambiguous
        // restore, and say when the one asked for may be there, unreadable.
        if (nextIsReady || hasOlder
            || std::any_of (generations.begin(), generations.end(), [&] (const auto& generation)
               {
                   return generation != next && generationUsesManagedFormat (generation);
               }))
        {
            const bool allRead = std::all_of (generations.begin(), generations.end(), [] (const auto& generation)
            {
                std::vector<std::uint8_t> state;
                return readStateFile (generation / kStateFileName, state) != StateFileRead::failed;
            });
            ec = std::make_error_code (allRead ? std::errc::state_not_recoverable : std::errc::io_error);
            return {};
        }
    }
    if (hasCur) return cur;
    if (hasPrev) return prev;
    if (nextIsReady) return next;
    return hasOlder ? older : std::filesystem::path {};
}

// Reconcile interrupted rotations before either restore or the next save, and
// put the generation generationFor names in cur/. Its errors are generationFor's,
// or that the folder could not be arranged.
inline bool recoverGeneration (const std::filesystem::path& stateDir,
                               std::string_view serializedState,
                               std::error_code& ec)
{
    ec.clear();
    if (stateDir.empty()) return true;
    std::filesystem::create_directories (stateDir, ec);
    if (ec) return false;
    const auto chosen = generationFor (stateDir, serializedState, ec);
    if (ec) return false;

    const auto cur = stateDir / "cur";
    const auto prev = stateDir / "prev";
    const auto older = stateDir / "prev.old";
    const auto next = stateDir / "next";
    const auto rejected = stateDir / "rejected";

    const bool hasCur = std::filesystem::exists (cur, ec);
    if (ec) return false;
    const bool hasPrev = std::filesystem::exists (prev, ec);
    if (ec) return false;
    const bool hasOlder = std::filesystem::exists (older, ec);
    if (ec) return false;

    // Counts the generations this reconcile deletes, which is the only way it
    // can leave a shared-store entry without a referring symlink.
    std::uintmax_t dropped = 0;
    if (chosen == prev)
    {
        dropped += retireGeneration (stateDir, rejected, ec);
        if (ec) return false;
        if (hasCur)
        {
            std::filesystem::rename (cur, rejected, ec);
            if (ec) return false;
        }
        std::filesystem::rename (prev, cur, ec);
        if (ec)
        {
            const auto recoveryError = ec;
            if (hasCur)
            {
                std::error_code ignored;
                std::filesystem::rename (rejected, cur, ignored);
            }
            ec = recoveryError;
            return false;
        }
        if (hasCur)
        {
            std::filesystem::rename (rejected, prev, ec);
            if (ec) return false;
        }
        else if (hasOlder)
        {
            std::filesystem::rename (older, prev, ec);
            if (ec) return false;
        }
    }
    else if (chosen == next)
    {
        if (! publishReadyNext (stateDir, ec)) return false;
    }
    else if (chosen == cur)
    {
        if (hasOlder && ! hasPrev)
            std::filesystem::rename (older, prev, ec);
        else if (hasOlder)
            dropped += retireGeneration (stateDir, older, ec);
        if (ec) return false;
    }
    else if (! chosen.empty())
    {
        if (! makeRoomForGeneration (stateDir, ec)) return false;
        std::filesystem::rename (chosen, cur, ec);
        if (ec) return false;
    }

    // Any staging generation not selected above was never committed by the
    // persisted session. It must not later overwrite the matching cur/.
    std::error_code ignored;
    if (chosen != next)
        dropped += std::filesystem::remove_all (next, ignored);
    dropped += retireGeneration (stateDir, rejected, ignored);
    std::filesystem::remove (cur / kReadyMarkerName, ignored);
    // Settling on the generation already in cur/ without deleting another one
    // removes no referrer, which is the case the per-save call hits. Anything
    // that discarded or promoted a generation gets the sweep.
    if (dropped > 0 || chosen != cur)
        pruneUnreferencedSharedFiles (stateDir);
    return true;
}

// Copies a generation with the files it shares with others. One of the user's own
// stays a link to where it is, or was. One that the slots have lost is left out.
inline bool copyGeneration (const std::filesystem::path& generation, const std::filesystem::path& target,
                            std::error_code& ec)
{
    ec.clear();
    std::filesystem::create_directories (target, ec);
    if (ec) return false;
    // The slots the generation was found in, and the ones it is in by a link: another
    // session's save can be in this one's slot that way.
    const auto found = slotsFolder (generation.parent_path());
    const auto actual = slotsFolder (normalizeStateDirectory (generation).parent_path());
    const auto isStored = [&] (const std::filesystem::path& file)
    { return isWithin (found, file) || isWithin (actual, file); };
    std::filesystem::recursive_directory_iterator it (generation, ec);
    const std::filesystem::recursive_directory_iterator end;
    while (! ec && it != end)
    {
        const auto copy = target / it->path().lexically_relative (generation);
        const auto status = it->symlink_status (ec);
        if (ec) break;
        if (std::filesystem::is_symlink (status))
        {
            const auto file = linkedFile (it->path());
            // One in a store that is such a link is in the other session's folder, but
            // the way to it shows that it is a store's, not the user's own.
            const auto way = linkTargets (it->path());
            std::error_code unknown;
            if (! isStored (file) && (way.empty() || ! isStored (way.back())))
                std::filesystem::create_symlink (file, copy, ec);
            else if (std::filesystem::exists (file, unknown))
                std::filesystem::copy (file, copy, std::filesystem::copy_options::recursive, ec);
        }
        else if (std::filesystem::is_directory (status))
            std::filesystem::create_directory (copy, ec);
        else
            std::filesystem::copy_file (it->path(), copy, ec);
        if (! ec) it.increment (ec);
    }
    return ! ec;
}

// Puts a copy of the generation a state was saved with in <copyDir>/cur and
// changes nothing in stateDir, which another session holds. Without one there is
// no cur/, and ec is generationFor's. That session can be saving, which renames and
// removes generations, so the copy counts once its generation is still in place
// behind it.
inline bool borrowGeneration (const std::filesystem::path& stateDir, std::string_view serializedState,
                              const std::filesystem::path& copyDir, std::error_code& ec)
{
    const auto cur = copyDir / "cur";
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        const auto generation = generationFor (stateDir, serializedState, ec);
        if (ec || generation.empty()) return ! ec;
        const bool copied = copyGeneration (generation, cur, ec);
        std::error_code changed;
        if (copied && generationFor (stateDir, serializedState, changed) == generation) return true;
        std::error_code ignored;
        std::filesystem::remove_all (cur, ignored);
    }
    if (! ec) ec = std::make_error_code (std::errc::io_error);
    return false;
}

// Puts a copy of a generation made elsewhere among the kept ones, for a slot that has
// nothing loaded to save it. The rest stays as the slot's last save left it. It is made
// in next/, which without the ready marker is never taken for a complete one.
inline bool addKeptGeneration (const std::filesystem::path& stateDir, const std::filesystem::path& generation,
                               std::error_code& ec)
{
    const auto next = stateDir / "next";
    std::vector<std::uint8_t> state;
    if (readStateFile (generation / kStateFileName, state) != StateFileRead::read)
    {
        ec = std::make_error_code (std::errc::io_error);
        return false;
    }
    std::filesystem::create_directories (stateDir, ec);
    if (ec) return false;
    const auto present = generationsIn (stateDir, ec);
    if (ec) return false;
    const std::string_view text { reinterpret_cast<const char*> (state.data()), state.size() };
    if (std::any_of (present.begin(), present.end(), [&] (const auto& other)
                     { return other != next && matchesWithFiles (other, text); }))
        return true;

    if (generationIsReady (next)) retireGeneration (stateDir, next, ec);
    else std::filesystem::remove_all (next, ec);
    if (ec) return false;
    if (copyGeneration (generation, next, ec))
    {
        syncTreeBestEffort (next);
        retireGeneration (stateDir, next, ec);
    }
    if (ec)
    {
        std::error_code ignored;
        std::filesystem::remove_all (next, ignored);
        return false;
    }
    syncPathBestEffort (stateDir);
    return true;
}

// Build a save in <dir>/next while <dir>/cur remains untouched. A restored
// file-backed plugin can keep absolute paths into cur while lilv copies those
// files into the fresh generation; rotating cur before asking the plugin for
// its state makes those paths stale during serialization.
inline GenerationTransaction prepareNextGeneration (
    const std::filesystem::path& stateDir, std::error_code& ec)
{
    GenerationTransaction transaction;
    ec.clear();
    if (stateDir.empty()) return {};
    if (! recoverGeneration (stateDir, {}, ec)) return {};
    transaction.stateDir = stateDir;
    transaction.copyBefore = snapshotSharedStore (stateDir / "copy");
    transaction.linkBefore = snapshotSharedStore (stateDir / "link");
    const auto next = stateDir / "next";

    std::filesystem::remove_all (next, ec);
    if (ec) return {};
    std::filesystem::create_directories (next, ec);
    if (ec) return {};
    transaction.next = next;
    return transaction;
}

inline void discardNextGeneration (const std::filesystem::path& stateDir) noexcept
{
    if (stateDir.empty()) return;
    std::error_code ignored;
    std::filesystem::remove_all (stateDir / "next", ignored);
}

// Publish a successfully serialized next/ generation. cur remains the active
// generation until this commit point. If publishing next fails after cur was
// moved aside, restore cur before returning so the carried state stays usable.
inline bool commitNextGeneration (const GenerationTransaction& transaction,
                                  std::error_code& ec)
{
    ec.clear();
    const auto& stateDir = transaction.stateDir;
    if (stateDir.empty()) return false;

    const auto next = stateDir / "next";
    if (transaction.next != next)
    {
        ec = std::make_error_code (std::errc::invalid_argument);
        return false;
    }
    if (! std::filesystem::is_directory (next, ec) || ec)
        return false;

    // Mark the generation only after the caller has successfully serialized
    // it. Recovery can then distinguish publish interruption from an incomplete
    // staging write.
    syncTreeBestEffort (next);
    const auto copyPlan = planSharedStoreSync (stateDir / "copy", transaction.copyBefore);
    const auto linkPlan = planSharedStoreSync (stateDir / "link", transaction.linkBefore);
    applySharedStoreSyncPlan (copyPlan);
    applySharedStoreSyncPlan (linkPlan);
    {
        std::ofstream marker (next / kReadyMarkerName,
                              std::ios::binary | std::ios::trunc);
        marker << "ready\n";
        marker.close();
        if (! marker)
        {
            ec = std::make_error_code (std::errc::io_error);
            return false;
        }
    }
    syncPathBestEffort (next / kReadyMarkerName);
    syncPathBestEffort (next);

    if (! publishReadyNext (stateDir, ec)) return false;

    // Sweeping unconditionally is what made every save cost time proportional to
    // the store's file count. A save that added nothing to either store can at
    // worst defer an orphan to the next save that does add something, or to the
    // sweep on session load; an orphan costs disk space, not correctness.
    if (! copyPlan.empty() || ! linkPlan.empty())
        pruneUnreferencedSharedFiles (stateDir);
    return true;
}

// How far down the resolved path canonical containment may be enforced. A
// generation's entries are symlinks into <dir>/copy for files the plugin wrote
// and into <dir>/link for files it only referenced, and a link-store entry
// points straight at the user's original file outside the session - resolving
// the leaf would reject an ordinary external sample. Only real directories sit
// above it, so a symlink there is never something lilv wrote.
inline bool parentsResolveInsideStateDirectory (
    const std::filesystem::path& stateDir, const std::filesystem::path& resolved)
{
    std::error_code ec;
    const auto canonicalRoot = std::filesystem::weakly_canonical (stateDir, ec);
    const auto root = ec ? stateDir.lexically_normal() : canonicalRoot;
    ec.clear();
    const auto parents = std::filesystem::weakly_canonical (resolved.parent_path(), ec);
    return ! ec && isWithin (root, parents);
}

// Restore side: an abstract path from a state blob resolves against <dir>/cur.
// Already-absolute abstract paths (and an empty stateDir) pass through. A blob
// value that escapes the state directory - lexically through "../" segments, or
// through a symlinked directory planted in its prefix - yields an empty string.
// Handing the unresolved value back instead would leave the plugin resolving it
// against the process working directory, which is both outside the session and
// dependent on where the application was launched from.
inline std::string toAbsolute (const std::filesystem::path& stateDir,
                               const std::string& abstractPath)
{
    const auto abstract = std::filesystem::u8path (abstractPath);
    if (stateDir.empty() || abstract.is_absolute()) return abstractPath;
    if (abstract.empty() || abstract == std::filesystem::path (".")) return {};

    const auto cur      = (stateDir / "cur").lexically_normal();
    const auto resolved = (cur / abstract).lexically_normal();
    if (! isWithin (cur, resolved)) return {};
    if (! parentsResolveInsideStateDirectory (stateDir, resolved)) return {};
    return resolved.u8string();
}

// The user's own file goes by its full path. A session file keeps its path
// within the generation, so a render can tell two banks' sample.wav apart
// even after Save As. A plug-in may itself use subfolders called cur.
template <typename IsState>
std::string missingFileName (const std::filesystem::path& file, IsState&& isState)
{
    std::error_code ec;
    if (std::filesystem::status (file, ec).type() != std::filesystem::file_type::not_found)
        return {};

    const auto target = linkedFile (file);
    if (! isState (target)) return target.u8string();
    auto name = target;
    for (auto parent = file.parent_path(); parent.has_relative_path() && isState (parent); parent = parent.parent_path())
        if (parent.filename() == "cur")
            name = file.lexically_relative (parent);
    return name.generic_u8string();
}

// Create the leading directories of a cur/-relative request without ever
// traversing a symlink, and refuse a leaf that already exists as one. Lexical
// containment alone is not enough: a symlink left in the state tree by a
// crafted session (or by a plugin that wrote one itself) redirects an
// in-root-looking write anywhere on the filesystem. Refusing a symlinked leaf
// costs nothing legitimate - lilv's own leaf symlinks point into the shared
// copy/link stores, and writing through one would corrupt the file every other
// generation references.
inline bool prepareContainedPath (const std::filesystem::path& cur,
                                  const std::filesystem::path& relative,
                                  std::error_code& ec)
{
    std::filesystem::create_directories (cur, ec);
    if (ec) return false;

#if defined(__linux__) || defined(__APPLE__)
    // Each level is created and reopened relative to the previous descriptor
    // with O_NOFOLLOW, so a symlink swapped in between the check and the
    // creation fails the open rather than redirecting it. Opening cur the same
    // way is what rejects a state root that is itself a link.
    const auto fail = [&ec] { ec = std::error_code (errno, std::generic_category()); };

    int dir = ::open (cur.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) { fail(); return false; }

    bool ok = true;
    for (auto part = relative.begin(); part != relative.end(); ++part)
    {
        if (std::next (part) == relative.end())
        {
            struct stat leaf {};
            if (::fstatat (dir, part->c_str(), &leaf, AT_SYMLINK_NOFOLLOW) == 0
                && S_ISLNK (leaf.st_mode))
            {
                ec = std::make_error_code (std::errc::too_many_symbolic_link_levels);
                ok = false;
            }
            break;
        }

        if (::mkdirat (dir, part->c_str(), 0777) != 0 && errno != EEXIST)
        {
            fail();
            ok = false;
            break;
        }
        const int child = ::openat (dir, part->c_str(),
                                    O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (child < 0) { fail(); ok = false; break; }
        ::close (dir);
        dir = child;
    }

    ::close (dir);
    return ok;
#else
    // No openat equivalent here, so the walk is check-then-create and only as
    // race-resistant as the platform makes it. Testing the type rather than
    // is_symlink also catches a Windows junction, which reports its own
    // file_type and would slip past a symlink-only test.
    using FileType = std::filesystem::file_type;

    // create_directories leaves an existing link alone, so cur has to be shown
    // to be a real directory before anything is built underneath it.
    if (std::filesystem::symlink_status (cur, ec).type() != FileType::directory)
    {
        ec = std::make_error_code (std::errc::too_many_symbolic_link_levels);
        return false;
    }

    auto walk = cur;
    for (auto part = relative.begin(); part != relative.end(); ++part)
    {
        walk /= *part;
        const auto type = std::filesystem::symlink_status (walk, ec).type();
        if (ec && ec != std::errc::no_such_file_or_directory) return false;
        ec.clear();

        const bool isLeaf = std::next (part) == relative.end();
        // A plugin may reuse a directory or file it made earlier; anything else
        // that already occupies the name is a reparse point or worse.
        if (type != FileType::not_found && type != FileType::directory
            && ! (isLeaf && type == FileType::regular))
        {
            ec = std::make_error_code (std::errc::too_many_symbolic_link_levels);
            return false;
        }
        if (isLeaf) break;

        std::filesystem::create_directory (walk, ec);
        if (ec && ! std::filesystem::is_directory (walk)) return false;
        ec.clear();
    }
    return true;
#endif
}

// Restore-side state:makePath. The plugin may create the returned file, so
// create its leading directories while keeping every request inside cur/.
inline std::filesystem::path makeRestorePath (
    const std::filesystem::path& stateDir, const std::string& requestedPath,
    std::error_code& ec)
{
    ec.clear();
    const auto requested = std::filesystem::u8path (requestedPath);
    if (stateDir.empty() || requested.empty()
        || requested == std::filesystem::path (".") || requested.is_absolute())
    {
        ec = std::make_error_code (std::errc::invalid_argument);
        return {};
    }

    const auto cur = (stateDir / "cur").lexically_normal();
    const auto resolved = (cur / requested).lexically_normal();
    if (! isWithin (cur, resolved))
    {
        ec = std::make_error_code (std::errc::invalid_argument);
        return {};
    }

    if (! prepareContainedPath (cur, resolved.lexically_relative (cur), ec))
        return {};
    return resolved;
}

// Save side: an absolute path lilv hands us becomes a cur/-relative abstract
// path when the file lives under <dir>/cur; otherwise it passes through.
inline std::string toAbstract (const std::filesystem::path& stateDir,
                               const std::string& absolutePath)
{
    if (stateDir.empty()) return absolutePath;
    const auto cur = stateDir / "cur";
    const auto rel = std::filesystem::u8path (absolutePath).lexically_relative (cur);
    // lexically_relative yields "" for unrelated roots, "." for the dir itself,
    // and a "../"-leading path for siblings - none of which are children.
    if (! rel.empty() && rel != std::filesystem::path (".")
        && *rel.begin() != std::filesystem::path (".."))
        return rel.generic_u8string();
    return absolutePath;
}
} // namespace duskstudio::lv2::statepaths
