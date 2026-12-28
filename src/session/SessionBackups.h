#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

// Copies of session.json under <session>/backups, so a session.json that is
// damaged, or replaced by a save the user regrets, still has its earlier
// states beside it. Every save leaves a copy of what it wrote, so the newest
// backup is the last save, and a session.json changed since by anything but a
// save is kept before the next save replaces it.
//
// "20261108-143005Z_session.json" names a backup by the UTC second it was
// saved in; further backups of that second end "_002" to "_999" before
// ".json". After a clock rollback or copy 999, names advance past the newest
// existing backup, so a plain name sort still gives their creation order.
//
// A backup is never replaced. Retention, after each write, is the only thing
// that removes files there, and only files with backup names: it keeps the 20
// newest and the newest of each of the last 30 days (UTC), today included, and
// any backup a Pin holds. It removes nothing when backups/ is a link to another
// folder, and when that is another session's backups/ nothing is kept in it or
// offered from it: that session's own saves would thin out this one's backups, and
// take one of them for its last save.
//
// Nothing here throws. The session folder must exist; backups/ is made in it
// when needed, and a session folder that has gone is never made again.
namespace duskstudio::sessionbackups
{
inline constexpr int kKeepNewest = 20;
inline constexpr int kKeepDays   = 30;

// Keeps a backup out of retention for as long as it lives, so one that is
// about to be opened is still there when its open reads it.
class Pin
{
public:
    explicit Pin (std::filesystem::path backup) noexcept;
    ~Pin();

    Pin (const Pin&)            = delete;
    Pin& operator= (const Pin&) = delete;

private:
    std::filesystem::path backup;
    bool held = false;
};

struct Failure
{
    std::filesystem::path path;   // the file or folder the step was on
    std::error_code       error;
};

struct Result
{
    bool unkept = false;   // could not establish that a backup holds the bytes to keep
    std::vector<std::filesystem::path> written;
    std::vector<std::filesystem::path> removed;
    std::vector<Failure>               failures;
};

std::string fileName (std::chrono::system_clock::time_point savedAt, int copy = 1);
bool isBackupName (std::string_view name) noexcept;

// Before a save replaces session.json: keeps a copy of it named keptAt, the
// save's own time, unless the newest backup already holds its bytes. A missing
// session.json needs no copy. A failed inspection or read sets unkept.
Result keepCurrent (const std::filesystem::path& sessionDir, std::chrono::system_clock::time_point keptAt) noexcept;

// Whether keepCurrent would find a session.json it can read, or none, and a backups folder
// of this session's to keep it in. Writes nothing, so a full disk shows only once the copy is made.
bool canKeepCurrent (const std::filesystem::path& sessionDir) noexcept;

// After a save wrote bytes to session.json: keeps a copy named savedAt, unless
// the newest backup already holds exactly these bytes.
Result keepSaved (const std::filesystem::path& sessionDir, std::chrono::system_clock::time_point savedAt,
                  std::string_view bytes) noexcept;

// Which of names retention removes at now: of the backup names only, every
// one that is neither among the kKeepNewest newest nor the newest of its UTC
// date, for the kKeepDays dates up to now's and any date after it.
std::vector<std::string> namesToRemove (std::vector<std::string> names,
                                        std::chrono::system_clock::time_point now);

// Every backup of the session, oldest first. An error means the folder could
// not be read to its end, so some may be missing from the list.
std::vector<std::filesystem::path> all (const std::filesystem::path& sessionDir, std::error_code& error);

// The same, but none when a link makes the folder another session's backups.
std::vector<std::filesystem::path> own (const std::filesystem::path& sessionDir, std::error_code& error);

// Everything the session can be opened from that is there: its backups, its session.json
// and its autosave, readable or not. An error means what it does for all.
std::vector<std::filesystem::path> savedCopies (const std::filesystem::path& sessionDir, std::error_code& error);

// Whether a folder has something another session than this one can be opened from. One
// that cannot be read counts as having it. This session can keep its own backups there,
// with a link to them in its folder. A session.json or autosave there is another's even
// when this session's is a link to it, as a save puts a file of its own in the link's place.
bool holdsAnotherSession (const std::filesystem::path& folder, const std::filesystem::path& sessionDir);

// The newest backup of the session, or, when before is a backup in its
// backups folder, the newest one older than that. None when the folder is
// another session's.
std::optional<std::filesystem::path> newest (const std::filesystem::path& sessionDir,
                                             const std::filesystem::path& before = {});

// The session folder a backup belongs to: for a file with a backup name in a
// folder named backups, the folder above it.
std::optional<std::filesystem::path> sessionFolderOf (const std::filesystem::path& file);

// When a backup was saved, from its name.
std::optional<std::chrono::system_clock::time_point> savedAtOf (const std::filesystem::path& backup);

// Whether two files hold the same bytes; false when either cannot be read.
bool sameBytes (const std::filesystem::path& a, const std::filesystem::path& b) noexcept;
} // namespace duskstudio::sessionbackups
