#include "SessionBackups.h"

#include "RecoveryStamp.h"
#include "../foundation/AtomicFile.h"
#include "../foundation/FolderRoute.h"
#include "../foundation/Fs.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <mutex>
#include <new>
#include <set>

namespace duskstudio::sessionbackups
{
namespace
{
namespace stdfs = std::filesystem;
using recoverystamp::kStampLength;
using recoverystamp::utcStamp;

constexpr int  kMaxCopies = 999;
constexpr char kFolder[]  = "backups";
constexpr std::string_view kBase { "_session" };
constexpr std::string_view kExtension { ".json" };

std::string nameFor (const std::string& stamp, int copy)
{
    auto name = stamp + std::string (kBase);
    if (copy > 1)
    {
        char suffix[16] {};
        std::snprintf (suffix, sizeof (suffix), "_%03d", copy);
        name += suffix;
    }
    return name + std::string (kExtension);
}

bool readAll (const stdfs::path& file, std::string& content, std::error_code& error)
{
    const auto path = dusk::fs::nativeIOPath (file);
    const auto size = stdfs::file_size (path, error);
    if (error) return false;
    std::ifstream in (path, std::ios::binary);
    if (! in)
    {
        error = std::make_error_code (std::errc::permission_denied);
        return false;
    }
    try
    {
        content.assign (std::istreambuf_iterator<char> (in), std::istreambuf_iterator<char>());
    }
    catch (const std::ios_base::failure&)
    {
        error = std::make_error_code (std::errc::io_error);
        return false;
    }
    // A stream buffer can report an I/O error as an early end of file.
    if (in.bad() || content.size() != size)
    {
        error = std::make_error_code (std::errc::io_error);
        return false;
    }
    return true;
}

bool holds (const stdfs::path& file, std::string_view bytes)
{
    if (dusk::fs::fileSize (file) != (std::int64_t) bytes.size()) return false;
    std::string content;
    std::error_code error;
    return readAll (file, content, error) && content == bytes;
}

// The backups there, oldest first. Only regular files with backup names count.
std::vector<std::string> backupsIn (const stdfs::path& folder, Result* result)
{
    std::vector<std::string> names;
    std::error_code error;
    stdfs::directory_iterator it (dusk::fs::nativeIOPath (folder), error);
    if (error == std::errc::no_such_file_or_directory) return names;
    for (; ! error && it != stdfs::directory_iterator(); it.increment (error))
    {
        auto name = it->path().filename().u8string();
        std::error_code typeError;
        if (isBackupName (name) && it->symlink_status (typeError).type() == stdfs::file_type::regular)
            names.push_back (std::move (name));
    }
    if (error && result != nullptr) result->failures.push_back ({ folder, error });
    std::sort (names.begin(), names.end());
    return names;
}

bool makeFolder (const stdfs::path& sessionDir, const stdfs::path& folder, Result& result)
{
    std::error_code error;
    if (! stdfs::is_directory (dusk::fs::nativeIOPath (sessionDir), error))
    {
        result.failures.push_back ({ sessionDir, error ? error : std::make_error_code (std::errc::not_a_directory) });
        return false;
    }
    // Only the one level: a session folder removed meanwhile must not come
    // back as the parent of its backups. Its entry is synced even when it was
    // there already, as the backup that made it may have failed to.
    stdfs::create_directory (dusk::fs::nativeIOPath (folder), error);
    if (! error) dusk::fs::syncFolder (sessionDir, error);
    if (! error) return true;
    result.failures.push_back ({ folder, error });
    return false;
}

struct Pins
{
    std::mutex lock;
    std::multiset<stdfs::path> backups;
};

Pins& pins()
{
    static Pins all;
    return all;
}

bool pinned (const stdfs::path& file)
{
    auto& all = pins();
    const std::lock_guard<std::mutex> hold (all.lock);
    for (const auto& backup : all.backups)
    {
        if (backup.filename() != file.filename()) continue;
        std::error_code error;
        if (backup.lexically_normal() == file.lexically_normal()
            || stdfs::equivalent (dusk::fs::nativeIOPath (backup), dusk::fs::nativeIOPath (file), error))
            return true;
    }
    return false;
}

void retain (const stdfs::path& sessionDir, const stdfs::path& folder, Result& result)
{
    // Another session's backups are not this one's to thin out.
    std::error_code linkError;
    if (! dusk::fs::linkedFolderBelow (sessionDir, folder, linkError).empty()) return;
    for (const auto& name : namesToRemove (backupsIn (folder, &result), std::chrono::system_clock::now()))
    {
        const auto file = folder / stdfs::u8path (name);
        if (pinned (file)) continue;
        std::error_code error;
        if (stdfs::remove (dusk::fs::nativeIOPath (file), error))
            result.removed.push_back (file);
        else if (error)
            result.failures.push_back ({ file, error });
    }
}

// The session whose backups folder a link makes this one's too. Empty when there is none.
stdfs::path otherSessionKeeping (const stdfs::path& sessionDir)
{
    std::error_code error;
    const auto session = stdfs::canonical (dusk::fs::nativeIOPath (sessionDir), error);
    if (error) return {};
    const auto route = dusk::fs::routeOf (session / kFolder);
    if (! route.linked) return {};
    for (const auto& folder : route.passed)
        if (holdsAnotherSession (folder, session)
            && dusk::fs::isSamePlace (dusk::fs::routeOf (folder / kFolder).end, route.end))
            return folder;
    return {};
}

// Keep filename order monotonic even if the wall clock moved backwards.
bool writeNew (Result& result, const stdfs::path& sessionDir, std::chrono::system_clock::time_point savedAt,
               std::string_view bytes, std::string_view newest)
{
    const auto folder = sessionDir / kFolder;
    if (! makeFolder (sessionDir, folder, result)) return false;

    auto filenameTime = std::chrono::floor<std::chrono::seconds> (savedAt);
    int firstCopy = 1;
    if (const auto newestTime = recoverystamp::timeOfStamp (newest);
        newestTime && *newestTime >= filenameTime)
    {
        filenameTime = *newestTime;
        const auto suffix = newest.substr (kStampLength + kBase.size(),
                                           newest.size() - kStampLength - kBase.size() - kExtension.size());
        firstCopy = suffix.empty() ? 2 : 1 + (suffix[1] - '0') * 100 + (suffix[2] - '0') * 10 + (suffix[3] - '0');
    }
    for (int attempt = 0; attempt < kMaxCopies; ++attempt)
    {
        const int position = firstCopy - 1 + attempt;
        const auto stamp = utcStamp (filenameTime + std::chrono::seconds (position / kMaxCopies));
        const auto target = folder / stdfs::u8path (nameFor (stamp, position % kMaxCopies + 1));
        std::error_code error;
        const auto status = stdfs::symlink_status (dusk::fs::nativeIOPath (target), error);
        if (status.type() != stdfs::file_type::not_found)
        {
            if (! error) continue;
            result.failures.push_back ({ target, error });
            return false;
        }
        if (! dusk::fs::writeFileAtomically (target, bytes.data(), bytes.size(), error, dusk::fs::AtomicWriteMode::CreateNew))
        {
            if (error == std::errc::file_exists) continue;
            result.failures.push_back ({ target, error });
            return false;
        }
        result.written.push_back (target);
        retain (sessionDir, folder, result);
        return true;
    }
    result.failures.push_back ({ folder, std::make_error_code (std::errc::file_exists) });
    return false;
}

// Keeps bytes in a backup of their own unless the newest one holds them.
void keep (Result& result, const stdfs::path& sessionDir, std::chrono::system_clock::time_point at,
           std::string_view bytes)
{
    result.unkept = true;
    const auto folder = sessionDir / kFolder;
    if (! otherSessionKeeping (sessionDir).empty())
    {
        result.failures.push_back ({ folder, std::make_error_code (std::errc::operation_not_permitted) });
        return;
    }
    const auto names = backupsIn (folder, &result);
    result.unkept = (names.empty() || ! holds (folder / stdfs::u8path (names.back()), bytes))
                 && ! writeNew (result, sessionDir, at, bytes, names.empty() ? std::string_view {} : names.back());
}

// Whether backups/ is there or can be made. A file of that name, or a link whose
// folder has gone, is in the way.
bool canHaveFolder (const stdfs::path& folder)
{
    const auto path = dusk::fs::nativeIOPath (folder);
    std::error_code error;
    return stdfs::is_directory (path, error)
        || stdfs::symlink_status (path, error).type() == stdfs::file_type::not_found;
}

enum class Reading { NoFile, Read, Failed };

Reading readCurrent (const stdfs::path& sessionDir, std::string& content, Result& result)
{
    const auto current = sessionDir / "session.json";
    const auto path = dusk::fs::nativeIOPath (current);
    std::error_code error;
    auto status = stdfs::symlink_status (path, error);
    if (status.type() == stdfs::file_type::not_found && (! error || error == std::errc::no_such_file_or_directory))
        return Reading::NoFile;
    if (stdfs::is_symlink (status)) status = stdfs::status (path, error);
    if (! error && status.type() != stdfs::file_type::regular)
        error = std::make_error_code (std::errc::invalid_argument);
    if (! error && readAll (current, content, error)) return Reading::Read;
    result.failures.push_back ({ current, error });
    return Reading::Failed;
}

template <typename Work>
Result guarded (const stdfs::path& sessionDir, Work&& work) noexcept
{
    Result result;
    try
    {
        work (result);
    }
    catch (const stdfs::filesystem_error& failure)
    {
        result.failures.push_back ({ failure.path1().empty() ? sessionDir : failure.path1(), failure.code() });
    }
    catch (const std::bad_alloc&)
    {
        result.failures.push_back ({ sessionDir, std::make_error_code (std::errc::not_enough_memory) });
    }
    catch (...)
    {
        result.failures.push_back ({ sessionDir, std::make_error_code (std::errc::io_error) });
    }
    return result;
}

bool isBackupFolderOf (const stdfs::path& folder, const stdfs::path& sessionDir)
{
    const auto expected = sessionDir / kFolder;
    if (folder.lexically_normal() == expected.lexically_normal()) return true;
    std::error_code error;
    return stdfs::equivalent (dusk::fs::nativeIOPath (folder), dusk::fs::nativeIOPath (expected), error);
}
} // namespace

Pin::Pin (std::filesystem::path pinnedBackup) noexcept
{
    try
    {
        backup = std::move (pinnedBackup);
        auto& all = pins();
        const std::lock_guard<std::mutex> hold (all.lock);
        all.backups.insert (backup);
        held = true;
    }
    catch (...)
    {
    }
}

Pin::~Pin()
{
    if (! held) return;
    auto& all = pins();
    const std::lock_guard<std::mutex> hold (all.lock);
    if (const auto it = all.backups.find (backup); it != all.backups.end()) all.backups.erase (it);
}

std::string fileName (std::chrono::system_clock::time_point savedAt, int copy)
{
    return nameFor (utcStamp (savedAt), copy);
}

bool isBackupName (std::string_view name) noexcept
{
    if (! recoverystamp::isStamp (name)) return false;
    auto rest = name.substr (kStampLength);
    if (rest.size() < kBase.size() + kExtension.size() || rest.substr (0, kBase.size()) != kBase
        || rest.substr (rest.size() - kExtension.size()) != kExtension)
        return false;
    rest = rest.substr (kBase.size(), rest.size() - kBase.size() - kExtension.size());
    if (rest.empty()) return true;
    if (rest.size() != 4 || rest[0] != '_') return false;
    int copy = 0;
    for (const char c : rest.substr (1))
    {
        if (c < '0' || c > '9') return false;
        copy = copy * 10 + (c - '0');
    }
    return copy >= 2;
}

Result keepCurrent (const std::filesystem::path& sessionDir, std::chrono::system_clock::time_point keptAt) noexcept
{
    return guarded (sessionDir, [&] (Result& result)
    {
        // A recovery save may still rename over a file it cannot read.
        result.unkept = true;
        std::string content;
        const auto current = readCurrent (sessionDir, content, result);
        // Named by the save, not by the file's own time: a copy that sorted
        // among old backups could fall to retention before the save lands.
        if (current == Reading::Read) keep (result, sessionDir, keptAt, content);
        else result.unkept = current == Reading::Failed;
    });
}

bool canKeepCurrent (const std::filesystem::path& sessionDir) noexcept
{
    bool can = false;
    guarded (sessionDir, [&] (Result& result)
    {
        std::string content;
        const auto current = readCurrent (sessionDir, content, result);
        can = current == Reading::NoFile
           || (current == Reading::Read && otherSessionKeeping (sessionDir).empty()
               && canHaveFolder (sessionDir / kFolder));
    });
    return can;
}

Result keepSaved (const std::filesystem::path& sessionDir, std::chrono::system_clock::time_point savedAt,
                  std::string_view bytes) noexcept
{
    return guarded (sessionDir, [&] (Result& result) { keep (result, sessionDir, savedAt, bytes); });
}

std::vector<std::string> namesToRemove (std::vector<std::string> names, std::chrono::system_clock::time_point now)
{
    names.erase (std::remove_if (names.begin(), names.end(), [] (const std::string& name) { return ! isBackupName (name); }),
                 names.end());
    std::sort (names.begin(), names.end());
    names.erase (std::unique (names.begin(), names.end()), names.end());

    std::vector<bool> keep (names.size(), false);
    const auto newestCount = std::min (names.size(), (std::size_t) kKeepNewest);
    std::fill (keep.end() - (std::ptrdiff_t) newestCount, keep.end(), true);

    // Dates compare as text: "YYYYMMDD" sorts as the dates do.
    const auto firstDate = utcStamp (now - std::chrono::hours (24 * (kKeepDays - 1))).substr (0, 8);
    std::set<std::string> dated;
    for (std::size_t i = names.size(); i-- > 0;)
    {
        auto date = names[i].substr (0, 8);
        if (date >= firstDate && dated.insert (std::move (date)).second) keep[i] = true;
    }

    std::vector<std::string> removed;
    for (std::size_t i = 0; i < names.size(); ++i)
        if (! keep[i]) removed.push_back (names[i]);
    return removed;
}

std::vector<std::filesystem::path> all (const std::filesystem::path& sessionDir, std::error_code& error)
{
    error.clear();
    std::vector<stdfs::path> backups;
    const auto listing = guarded (sessionDir, [&] (Result& result)
    {
        const auto folder = sessionDir / kFolder;
        for (const auto& name : backupsIn (folder, &result))
            backups.push_back (folder / stdfs::u8path (name));
    });
    if (! listing.failures.empty()) error = listing.failures.front().error;
    return backups;
}

std::vector<std::filesystem::path> own (const std::filesystem::path& sessionDir, std::error_code& error)
{
    error.clear();
    if (! otherSessionKeeping (sessionDir).empty()) return {};
    return all (sessionDir, error);
}

std::vector<std::filesystem::path> savedCopies (const std::filesystem::path& sessionDir, std::error_code& error)
{
    auto copies = all (sessionDir, error);
    for (const auto* name : { "session.json", "session.json.autosave" })
    {
        const auto copy = sessionDir / name;
        std::error_code unknown;
        if (stdfs::symlink_status (dusk::fs::nativeIOPath (copy), unknown).type() != stdfs::file_type::not_found)
            copies.push_back (copy);
    }
    return copies;
}

bool holdsAnotherSession (const std::filesystem::path& folder, const std::filesystem::path& sessionDir)
{
    if (dusk::fs::isSamePlace (folder, sessionDir)) return false;
    std::error_code unread;
    const auto copies = savedCopies (folder, unread);
    return unread || std::any_of (copies.begin(), copies.end(), [&] (const auto& copy)
    {
        const auto name = copy.lexically_relative (folder);
        return ! name.has_parent_path() || ! dusk::fs::isSamePlace (copy, sessionDir / name);
    });
}

std::optional<std::filesystem::path> newest (const std::filesystem::path& sessionDir,
                                             const std::filesystem::path& before)
{
    try
    {
        const auto folder = sessionDir / kFolder;
        if (! otherSessionKeeping (sessionDir).empty()) return std::nullopt;
        auto names = backupsIn (folder, nullptr);
        const auto beforeName = before.filename().u8string();
        if (! before.empty() && isBackupName (beforeName) && isBackupFolderOf (before.parent_path(), sessionDir))
            names.erase (std::lower_bound (names.begin(), names.end(), beforeName), names.end());
        if (names.empty()) return std::nullopt;
        return folder / stdfs::u8path (names.back());
    }
    catch (...)
    {
        return std::nullopt;
    }
}

std::optional<std::filesystem::path> sessionFolderOf (const std::filesystem::path& file)
{
    const auto folder = file.parent_path();
    if (! isBackupName (file.filename().u8string()) || folder.filename() != kFolder) return std::nullopt;
    return folder.parent_path();
}

std::optional<std::chrono::system_clock::time_point> savedAtOf (const std::filesystem::path& backup)
{
    const auto name = backup.filename().u8string();
    if (! isBackupName (name)) return std::nullopt;
    const auto parsed = recoverystamp::timeOfStamp (name);
    using Clock = std::chrono::system_clock;
    if (! parsed || *parsed < std::chrono::ceil<std::chrono::seconds> (Clock::time_point::min())
        || *parsed > std::chrono::floor<std::chrono::seconds> (Clock::time_point::max()))
        return std::nullopt;
    return Clock::time_point (std::chrono::duration_cast<Clock::duration> (parsed->time_since_epoch()));
}

bool sameBytes (const std::filesystem::path& a, const std::filesystem::path& b) noexcept
{
    try
    {
        std::string content;
        std::error_code error;
        return readAll (a, content, error) && holds (b, content);
    }
    catch (...)
    {
        return false;
    }
}
} // namespace duskstudio::sessionbackups
