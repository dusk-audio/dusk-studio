#include <catch2/catch_test_macros.hpp>

#include "TestFolderLink.h"
#include "TestTempDirectory.h"
#include "foundation/Fs.h"
#include "session/SessionBackups.h"
#include "support/PublicationFaults.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace backups = duskstudio::sessionbackups;
namespace stdfs = std::filesystem;

namespace
{
using Clock = std::chrono::system_clock;
using Days = std::chrono::duration<std::int64_t, std::ratio<86400>>;

constexpr std::int64_t kNovember8th143005 = 1794148205;   // 2026-11-08 14:30:05 UTC

Clock::time_point utc (std::int64_t secondsSinceEpoch)
{
    return Clock::time_point (std::chrono::seconds (secondsSinceEpoch));
}

std::vector<std::string> namesIn (const stdfs::path& folder)
{
    std::vector<std::string> names;
    std::error_code error;
    for (stdfs::directory_iterator it (folder, error), end; ! error && it != end; it.increment (error))
        names.push_back (it->path().filename().u8string());
    std::sort (names.begin(), names.end());
    return names;
}

void write (const stdfs::path& file, const std::string& text)
{
    std::ofstream (file, std::ios::binary) << text;
}

std::string read (const stdfs::path& file)
{
    return dusk::fs::loadFileAsString (file);
}

// A backup name for each of count seconds from start.
std::vector<std::string> namesFrom (Clock::time_point start, int count, std::chrono::seconds step)
{
    std::vector<std::string> names;
    for (int i = 0; i < count; ++i)
        names.push_back (backups::fileName (start + i * step));
    return names;
}
} // namespace

TEST_CASE ("A session backup is named by the UTC second it was saved in, with copies after it",
           "[session][backups]")
{
    const auto at = utc (kNovember8th143005);
    CHECK (backups::fileName (at) == "20261108-143005Z_session.json");
    CHECK (backups::fileName (at, 2) == "20261108-143005Z_session_002.json");
    CHECK (backups::fileName (at, 999) == "20261108-143005Z_session_999.json");

    std::vector<std::string> names { backups::fileName (at, 10), backups::fileName (at + std::chrono::seconds (1)),
                                     backups::fileName (at, 2), backups::fileName (at) };
    std::sort (names.begin(), names.end());
    CHECK (names == std::vector<std::string> { "20261108-143005Z_session.json", "20261108-143005Z_session_002.json",
                                               "20261108-143005Z_session_010.json", "20261108-143006Z_session.json" });

    for (const auto& name : names)
        CHECK (backups::isBackupName (name));
    for (const char* name : { "session.json", "20261108-143005Z_session.json.tmp", "20261108-143005Z_session_001.json",
                              "20261108-143005Z_session_1000.json", "20261108-143005Z_session_02.json",
                              "20261108-143005Z_track01_Keys.mid", "20261108_143005Z_session.json",
                              "20261108-143005Z_sessions.json" })
    {
        CAPTURE (name);
        CHECK_FALSE (backups::isBackupName (name));
    }
}

TEST_CASE ("The backups of a session are listed oldest first, and nothing else in their folder", "[session][backups]")
{
    const duskstudio::test::TempDirectory temp ("dusk-session-backups-all-");
    const auto folder = temp.path() / "backups";
    std::error_code error = std::make_error_code (std::errc::io_error);
    CHECK (backups::all (temp.path(), error).empty());
    CHECK_FALSE (error);

    stdfs::create_directory (folder);
    for (const char* name : { "20261109-000000Z_session.json", "20261108-143005Z_session_002.json",
                              "20261108-143005Z_session.json", "session.json", "20261108-143005Z_notes.txt" })
        write (folder / name, "{}");
    CHECK (backups::all (temp.path(), error)
           == std::vector<stdfs::path> { folder / "20261108-143005Z_session.json",
                                         folder / "20261108-143005Z_session_002.json",
                                         folder / "20261109-000000Z_session.json" });
    CHECK_FALSE (error);
}

TEST_CASE ("A session backup's name gives back when it was saved", "[session][backups]")
{
    CHECK (backups::savedAtOf ("/x/backups/20261108-143005Z_session.json") == utc (kNovember8th143005));
    CHECK (backups::savedAtOf ("20261108-143005Z_session_002.json") == utc (kNovember8th143005));
    CHECK (backups::savedAtOf ("20240229-000000Z_session.json") == utc (1709164800));
    CHECK_FALSE (backups::savedAtOf ("20261332-143005Z_session.json"));
    CHECK_FALSE (backups::savedAtOf ("20230229-000000Z_session.json"));
    CHECK_FALSE (backups::savedAtOf ("20261108-246005Z_session.json"));
    CHECK_FALSE (backups::savedAtOf ("20261108-143005Z_track01_Keys.mid"));
    const auto future = backups::savedAtOf ("25000101-000000Z_session.json");
    const auto seconds = std::chrono::seconds (16725225600LL);
    const bool representable = seconds <= std::chrono::floor<std::chrono::seconds> (Clock::duration::max());
    CHECK (future.has_value() == representable);
    if (future)
        CHECK (std::chrono::floor<std::chrono::seconds> (future->time_since_epoch()) == seconds);
}

TEST_CASE ("A saved session.json is kept in backups, once for the same bytes, never over another file",
           "[session][backups]")
{
    const duskstudio::test::TempDirectory temp ("dusk-session-backups-saved-");
    const auto dir = temp.path();
    const auto folder = dir / "backups";
    const auto at = utc (kNovember8th143005);

    auto result = backups::keepSaved (dir, at, "{\"version\":11}");
    CHECK (result.failures.empty());
    REQUIRE (result.written == std::vector<stdfs::path> { folder / "20261108-143005Z_session.json" });
    CHECK (read (folder / "20261108-143005Z_session.json") == "{\"version\":11}");

    result = backups::keepSaved (dir, at + std::chrono::seconds (5), "{\"version\":11}");
    CHECK (result.failures.empty());
    CHECK (result.written.empty());

    result = backups::keepSaved (dir, at, "{\"version\":11,\"tracks\":[]}");
    CHECK (result.written == std::vector<stdfs::path> { folder / "20261108-143005Z_session_002.json" });

    SECTION ("a file already under the name stays as it is")
    {
        write (folder / "20261108-143010Z_session.json", "kept by hand");
        result = backups::keepSaved (dir, at + std::chrono::seconds (5), "{}");
        CHECK (result.written == std::vector<stdfs::path> { folder / "20261108-143010Z_session_002.json" });
        CHECK (read (folder / "20261108-143010Z_session.json") == "kept by hand");
        CHECK (read (folder / "20261108-143010Z_session_002.json") == "{}");
    }

    SECTION ("a session folder that has gone is not made again")
    {
        const auto gone = dir / "gone";
        result = backups::keepSaved (gone, at, "{}");
        CHECK (result.written.empty());
        CHECK (result.failures.size() == 1);
        CHECK_FALSE (stdfs::exists (gone));
    }
}

#if defined(__linux__)
TEST_CASE ("A session backup is reported kept only once the backups folder's name is on the disk",
           "[session][backups]")
{
    const duskstudio::test::TempDirectory temp ("dusk-session-backups-folder-sync-");
    const auto dir = temp.path();
    const auto at = utc (kNovember8th143005);

    duskstudio::test::PublicationFaults faults;
    faults.syncError = EIO;
    faults.syncFailures = 1;
    const auto failed = backups::keepSaved (dir, at, "{\"version\":11}");
    REQUIRE (failed.written.empty());
    REQUIRE (failed.failures.size() == 1);
    REQUIRE (stdfs::is_directory (dir / "backups"));

    faults.syncedFolders.clear();
    const auto kept = backups::keepSaved (dir, at + std::chrono::seconds (1), "{\"version\":12}");
    REQUIRE (kept.failures.empty());
    REQUIRE (kept.written.size() == 1);
    CHECK (std::count (faults.syncedFolders.begin(), faults.syncedFolders.end(), stdfs::canonical (dir).string()) > 0);
}
#endif

TEST_CASE ("A session.json about to be replaced is kept when no backup holds it", "[session][backups]")
{
    const duskstudio::test::TempDirectory temp ("dusk-session-backups-current-");
    const auto dir = temp.path();
    const auto folder = dir / "backups";
    const auto current = dir / "session.json";

    SECTION ("no session.json keeps nothing")
    {
        CHECK (backups::canKeepCurrent (dir));
        const auto result = backups::keepCurrent (dir, utc (kNovember8th143005));
        CHECK (result.written.empty());
        CHECK (result.failures.empty());
        CHECK_FALSE (result.unkept);
        CHECK_FALSE (stdfs::exists (folder));
    }

    SECTION ("a folder at session.json is not a missing file")
    {
        REQUIRE (stdfs::create_directory (current));
        CHECK_FALSE (backups::canKeepCurrent (dir));
        const auto result = backups::keepCurrent (dir, utc (kNovember8th143005));
        CHECK (result.unkept);
        REQUIRE (result.failures.size() == 1);
        CHECK (result.failures.front().path == current);
        CHECK_FALSE (stdfs::exists (folder));
    }

   #if ! defined(_WIN32)
    SECTION ("an unreadable file cannot be replaced during recovery")
    {
        write (current, "the only copy");
        stdfs::permissions (current, stdfs::perms::none);
        const bool readable = std::ifstream (current).is_open();
        const bool canKeep = backups::canKeepCurrent (dir);
        const auto result = backups::keepCurrent (dir, utc (kNovember8th143005));
        stdfs::permissions (current, stdfs::perms::owner_read | stdfs::perms::owner_write);
        if (readable) SKIP ("file permissions do not stop this process reading");
        CHECK_FALSE (canKeep);
        CHECK (result.unkept);
        REQUIRE (result.failures.size() == 1);
        CHECK (result.failures.front().path == current);
        CHECK_FALSE (stdfs::exists (folder));
        CHECK (read (current) == "the only copy");
    }

    SECTION ("a link whose target cannot be inspected is still there")
    {
        SECTION ("a loop") { stdfs::create_symlink (current, current); }
        SECTION ("a missing target") { stdfs::create_symlink (dir / "offline", current); }
        CHECK_FALSE (backups::canKeepCurrent (dir));
        const auto result = backups::keepCurrent (dir, utc (kNovember8th143005));
        CHECK (result.unkept);
        REQUIRE (result.failures.size() == 1);
        CHECK (result.failures.front().path == current);
        CHECK_FALSE (stdfs::exists (folder));
    }

    SECTION ("a link to a readable session is backed up normally")
    {
        write (dir / "original", "the linked session");
        stdfs::create_symlink ("original", current);
        CHECK (backups::canKeepCurrent (dir));
        const auto result = backups::keepCurrent (dir, utc (kNovember8th143005));
        CHECK_FALSE (result.unkept);
        REQUIRE (result.written.size() == 1);
        CHECK (read (result.written.front()) == "the linked session");
    }
   #endif

    SECTION ("a session.json that cannot be kept is reported")
    {
        write (current, "{}");
        SECTION ("a file where the folder goes") { write (folder, "not a folder"); }
        SECTION ("a link whose folder has gone")
        {
            stdfs::create_directory (dir / "larger drive");
            duskstudio::test::linkFolder (dir / "larger drive", folder);
            stdfs::remove (dir / "larger drive");
        }
        CHECK_FALSE (backups::canKeepCurrent (dir));
        CHECK (backups::keepCurrent (dir, utc (kNovember8th143005)).unkept);
        CHECK (read (current) == "{}");
    }

    SECTION ("a session.json with no backup is kept under the save's time")
    {
        write (current, "{\"edited\":\"by hand\"}");
        CHECK (backups::canKeepCurrent (dir));
        CHECK_FALSE (stdfs::exists (folder));
        const auto result = backups::keepCurrent (dir, utc (kNovember8th143005) + std::chrono::milliseconds (500));
        CHECK (result.failures.empty());
        CHECK_FALSE (result.unkept);
        REQUIRE (result.written == std::vector<stdfs::path> { folder / "20261108-143005Z_session.json" });
        CHECK (read (result.written.front()) == "{\"edited\":\"by hand\"}");

        CHECK (backups::keepCurrent (dir, utc (kNovember8th143005 + 60)).written.empty());
    }

    SECTION ("a session.json the newest backup holds is not kept again")
    {
        write (current, "{}");
        REQUIRE (backups::keepSaved (dir, utc (kNovember8th143005), "{}").written.size() == 1);
        const auto result = backups::keepCurrent (dir, utc (kNovember8th143005 + 60));
        CHECK (result.written.empty());
        CHECK_FALSE (result.unkept);
        CHECK (namesIn (folder) == std::vector<std::string> { "20261108-143005Z_session.json" });
    }

    SECTION ("a session.json that differs from the newest backup is kept beside it")
    {
        REQUIRE (backups::keepSaved (dir, utc (kNovember8th143005), "{}").written.size() == 1);
        write (current, "{\"damaged\"");
        const auto result = backups::keepCurrent (dir, utc (kNovember8th143005 + 3600) + std::chrono::milliseconds (500));
        CHECK (result.written == std::vector<stdfs::path> { folder / "20261108-153005Z_session.json" });
        CHECK (read (folder / "20261108-153005Z_session.json") == "{\"damaged\"");
        CHECK (read (folder / "20261108-143005Z_session.json") == "{}");
    }

    SECTION ("a session.json kept behind twenty newer backups is not taken by retention")
    {
        const auto now = Clock::now();
        stdfs::create_directories (folder);
        for (const auto& name : namesFrom (now - std::chrono::hours (1), 25, std::chrono::seconds (60)))
            write (folder / name, name);
        write (current, "{\"restored\":\"from an old copy\"}");
        const auto kept = backups::keepCurrent (dir, now);
        REQUIRE (kept.written.size() == 1);
        CHECK (read (kept.written.front()) == "{\"restored\":\"from an old copy\"}");
        CHECK (std::find (kept.removed.begin(), kept.removed.end(), kept.written.front()) == kept.removed.end());

        const auto saved = backups::keepSaved (dir, now, "{\"saved\":true}");
        REQUIRE (saved.written.size() == 1);
        CHECK (stdfs::exists (kept.written.front()));
        CHECK (namesIn (folder).back() == saved.written.front().filename().u8string());
    }
}

TEST_CASE ("Session backup retention keeps everything under the newest twenty", "[session][backups]")
{
    const auto now = utc (kNovember8th143005);
    CHECK (backups::namesToRemove (namesFrom (now - std::chrono::hours (2), 20, std::chrono::seconds (60)), now).empty());
    CHECK (backups::namesToRemove (namesFrom (now - Days (400), 20, Days (1)), now).empty());
}

TEST_CASE ("Session backup retention keeps the newest twenty of one day", "[session][backups]")
{
    const auto now = utc (kNovember8th143005);
    const auto names = namesFrom (now - std::chrono::hours (2), 25, std::chrono::seconds (60));
    CHECK (backups::namesToRemove (names, now) == std::vector<std::string> (names.begin(), names.begin() + 5));
}

TEST_CASE ("Session backup retention keeps one a day for thirty days", "[session][backups]")
{
    const auto now = utc (kNovember8th143005);
    // One a day for 40 days, the last today, and a second one on each day.
    std::vector<std::string> names;
    for (int day = 39; day >= 0; --day)
    {
        names.push_back (backups::fileName (now - Days (day) - std::chrono::hours (1)));
        names.push_back (backups::fileName (now - Days (day) - std::chrono::hours (2)));
    }
    const auto removed = backups::namesToRemove (names, now);

    std::vector<std::string> expected;
    for (int day = 39; day >= 0; --day)
    {
        // The 20 newest are the two of each of the last 10 days.
        if (day >= 10) expected.push_back (backups::fileName (now - Days (day) - std::chrono::hours (2)));
        if (day >= 30) expected.push_back (backups::fileName (now - Days (day) - std::chrono::hours (1)));
    }
    std::sort (expected.begin(), expected.end());
    CHECK (removed == expected);
}

TEST_CASE ("Session backup retention counts thirty dates up to today's, UTC", "[session][backups]")
{
    const auto now = utc (kNovember8th143005);
    auto names = namesFrom (now - std::chrono::hours (2), 20, std::chrono::seconds (60));
    names.push_back ("20261010-000000Z_session.json");   // 29 days before
    names.push_back ("20261010-235959Z_session.json");
    names.push_back ("20261009-235959Z_session.json");   // 30 days before
    const auto removed = backups::namesToRemove (names, now);
    CHECK (removed == std::vector<std::string> { "20261009-235959Z_session.json", "20261010-000000Z_session.json" });
}

TEST_CASE ("Session backup retention leaves every other file alone", "[session][backups]")
{
    const auto now = utc (kNovember8th143005);
    auto names = namesFrom (now - Days (100), 30, std::chrono::seconds (1));
    for (const char* foreign : { "notes.txt", "20200101-000000Z_session.json.tmp", "20200101-000000Z_track01_Keys.mid",
                                 "session.json", ".dusk-1-2.tmp" })
        names.push_back (foreign);
    const auto removed = backups::namesToRemove (names, now);
    CHECK (removed.size() == 10);
    for (const auto& name : removed)
        CHECK (backups::isBackupName (name));
}

TEST_CASE ("Session backup retention keeps the newest of each date after today", "[session][backups]")
{
    const auto now = utc (kNovember8th143005);
    auto names = namesFrom (now + Days (1), 2, std::chrono::seconds (1));
    const auto later = namesFrom (now + Days (2), 20, std::chrono::seconds (1));
    names.insert (names.end(), later.begin(), later.end());
    CHECK (backups::namesToRemove (names, now) == std::vector<std::string> { names.front() });
}

TEST_CASE ("Keeping a session backup applies retention to the backups folder", "[session][backups]")
{
    const duskstudio::test::TempDirectory temp ("dusk-session-backups-retain-");
    const auto dir = temp.path();
    const auto folder = dir / "backups";
    stdfs::create_directory (folder);
    const auto old = namesFrom (Clock::now() - Days (100), 25, std::chrono::seconds (1));
    for (const auto& name : old)
        write (folder / name, name);
    write (folder / "notes.txt", "mine");

    const auto result = backups::keepSaved (dir, Clock::now(), "{}");
    CHECK (result.failures.empty());
    REQUIRE (result.written.size() == 1);
    std::vector<stdfs::path> expected;
    for (int i = 0; i < 6; ++i)
        expected.push_back (folder / old[(std::size_t) i]);
    CHECK (result.removed == expected);
    CHECK (namesIn (folder).size() == 21);
    CHECK (read (folder / "notes.txt") == "mine");
}

TEST_CASE ("Retention removes nothing through a backups folder that is a link", "[session][backups]")
{
    const duskstudio::test::TempDirectory temp ("dusk-session-backups-linked-");
    const auto theirs = temp.path() / "original" / "backups";
    const auto dir = temp.path() / "second";
    stdfs::create_directories (theirs);
    stdfs::create_directory (dir);
    const auto old = namesFrom (Clock::now() - Days (100), 25, std::chrono::seconds (1));
    for (const auto& name : old)
        write (theirs / name, name);
    duskstudio::test::linkFolder (theirs, dir / "backups");

    const auto result = backups::keepSaved (dir, Clock::now(), "{}");
    CHECK (result.failures.empty());
    CHECK (result.removed.empty());
    for (const auto& name : old)
        CHECK (read (theirs / name) == name);
}

TEST_CASE ("A session keeps no backups in another session's folder and is offered none from it", "[session][backups]")
{
    const duskstudio::test::TempDirectory temp ("dusk-session-backups-other-");
    const auto original = temp.path() / "original";
    const auto theirs = original / "backups";
    const auto dir = temp.path() / "second";
    stdfs::create_directories (theirs);
    stdfs::create_directory (dir);
    const auto old = namesFrom (Clock::now() - Days (100), 25, std::chrono::seconds (1));
    for (const auto& name : old)
        write (theirs / name, name);

    SECTION ("by a link to it")
    {
        duskstudio::test::linkFolder (theirs, dir / "backups");
    }
    SECTION ("by a link to one that is a link itself")
    {
        stdfs::create_directory (temp.path() / "larger");
        stdfs::rename (theirs, temp.path() / "larger" / "backups");
        duskstudio::test::linkFolder (temp.path() / "larger" / "backups", theirs);
        duskstudio::test::linkFolder (theirs, dir / "backups");
    }
    SECTION ("by a link to what the other session's own link leads to")
    {
        stdfs::rename (theirs, original / "backups of June");
        duskstudio::test::linkFolder (original / "backups of June", theirs);
        duskstudio::test::linkFolder (original / "backups of June", dir / "backups");
    }

    write (dir / "session.json", "this session's");
    for (const char* name : { "session.json", "session.json.autosave" })
    {
        CAPTURE (name);
        write (original / name, "the other session's");
        CHECK_FALSE (backups::canKeepCurrent (dir));
        for (const auto& result : { backups::keepCurrent (dir, Clock::now()),
                                    backups::keepSaved (dir, Clock::now(), "this session's") })
        {
            CHECK (result.unkept);
            CHECK (result.written.empty());
            CHECK (result.removed.empty());
            REQUIRE (result.failures.size() == 1);
            CHECK (result.failures.front().path == dir / "backups");
        }
        CHECK (namesIn (theirs) == old);
        CHECK_FALSE (backups::newest (dir));
        CHECK (backups::newest (original) == theirs / old.back());
        stdfs::remove (original / name);
    }

    // With no session beside them they are this one's own, on a larger drive for example.
    CHECK (backups::newest (dir) == dir / "backups" / old.back());
    CHECK (backups::canKeepCurrent (dir));
    const auto result = backups::keepCurrent (dir, Clock::now());
    CHECK (result.failures.empty());
    CHECK_FALSE (result.unkept);
    CHECK (result.written.size() == 1);
    CHECK (result.removed.empty());
    CHECK (namesIn (theirs).size() == old.size() + 1);
}

TEST_CASE ("A session keeps its backups in a folder of its own that lies in another session's", "[session][backups]")
{
    const duskstudio::test::TempDirectory temp ("dusk-session-backups-inside-");
    const auto other = temp.path() / "other";
    const auto store = other / "backups of the song";
    const auto dir = temp.path() / "song";
    stdfs::create_directories (store);
    stdfs::create_directories (other / "backups");
    stdfs::create_directory (dir);
    write (other / "session.json", "the other session's");
    write (other / "backups" / "20261108-143005Z_session.json", "the other session's");
    duskstudio::test::linkFolder (store, dir / "backups");

    const auto result = backups::keepSaved (dir, utc (kNovember8th143005), "the song's");
    CHECK (result.failures.empty());
    CHECK_FALSE (result.unkept);
    CHECK (namesIn (store) == std::vector<std::string> { "20261108-143005Z_session.json" });
    CHECK (backups::newest (dir) == dir / "backups" / "20261108-143005Z_session.json");
    CHECK (read (other / "backups" / "20261108-143005Z_session.json") == "the other session's");
}

TEST_CASE ("Retention keeps a pinned backup until its pin goes", "[session][backups]")
{
    const duskstudio::test::TempDirectory temp ("dusk-session-backups-pin-");
    const auto dir = temp.path();
    const auto folder = dir / "backups";
    stdfs::create_directory (folder);
    const auto old = namesFrom (Clock::now() - Days (100), 25, std::chrono::seconds (1));
    for (const auto& name : old)
        write (folder / name, name);
    const auto opening = folder / old[2];

    {
        const backups::Pin pin (dir / "." / "backups" / old[2]);
        const auto result = backups::keepSaved (dir, Clock::now(), "{\"first\":true}");
        CHECK (result.failures.empty());
        REQUIRE (result.written.size() == 1);
        std::vector<stdfs::path> expected;
        for (const int i : { 0, 1, 3, 4, 5 })
            expected.push_back (folder / old[(std::size_t) i]);
        CHECK (result.removed == expected);
        CHECK (read (opening) == old[2]);
    }

    const auto result = backups::keepSaved (dir, Clock::now(), "{\"second\":true}");
    CHECK (result.failures.empty());
    REQUIRE (result.written.size() == 1);
    CHECK (result.removed == std::vector<stdfs::path> { opening, folder / old[6] });
    CHECK_FALSE (stdfs::exists (opening));
}

TEST_CASE ("The newest session backup, and the newest before another one", "[session][backups]")
{
    const duskstudio::test::TempDirectory temp ("dusk-session-backups-newest-");
    const auto dir = temp.path();
    const auto folder = dir / "backups";
    CHECK_FALSE (backups::newest (dir));

    stdfs::create_directory (folder);
    for (const char* name : { "20261107-091500Z_session.json", "20261108-143005Z_session.json",
                              "20261108-143005Z_session_002.json", "notes.json" })
        write (folder / name, name);
    stdfs::create_directory (folder / "20261109-000000Z_session.json");

    CHECK (backups::newest (dir) == folder / "20261108-143005Z_session_002.json");
    CHECK (backups::newest (dir, folder / "20261108-143005Z_session_002.json")
           == folder / "20261108-143005Z_session.json");
    CHECK (backups::newest (dir, folder / "20261108-143005Z_session.json")
           == folder / "20261107-091500Z_session.json");
    CHECK_FALSE (backups::newest (dir, folder / "20261107-091500Z_session.json"));
    CHECK (backups::newest (dir, dir / "session.json") == folder / "20261108-143005Z_session_002.json");
    CHECK (backups::newest (dir, dir / "other" / "backups" / "20261108-143005Z_session.json")
           == folder / "20261108-143005Z_session_002.json");
}

TEST_CASE ("A backup belongs to the session folder its backups folder is in", "[session][backups]")
{
    const stdfs::path song = stdfs::path ("/music") / "Song";
    CHECK (backups::sessionFolderOf (song / "backups" / "20261108-143005Z_session.json") == song);
    CHECK (backups::sessionFolderOf (song / "backups" / "20261108-143005Z_session_002.json") == song);
    CHECK_FALSE (backups::sessionFolderOf (song / "session.json"));
    CHECK_FALSE (backups::sessionFolderOf (song / "20261108-143005Z_session.json"));
    CHECK_FALSE (backups::sessionFolderOf (song / "old" / "20261108-143005Z_session.json"));
    CHECK_FALSE (backups::sessionFolderOf (song / "backups" / "session.json"));
    CHECK_FALSE (backups::sessionFolderOf (song / "backups" / "20261108-143005Z_session.json.autosave"));
}

TEST_CASE ("Two files hold the same bytes only when both read and match", "[session][backups]")
{
    const duskstudio::test::TempDirectory temp ("dusk-session-backups-same-");
    const auto a = temp.path() / "a.json", b = temp.path() / "b.json", c = temp.path() / "c.json";
    write (a, "{}");
    write (b, "{}");
    write (c, "{ }");
    CHECK (backups::sameBytes (a, b));
    CHECK_FALSE (backups::sameBytes (a, c));
    CHECK_FALSE (backups::sameBytes (a, temp.path() / "missing.json"));
    CHECK_FALSE (backups::sameBytes (temp.path() / "missing.json", temp.path() / "missing.json"));
}

TEST_CASE ("Session backup ordering survives a clock rollback and a full copy suffix", "[session][backups]")
{
    const duskstudio::test::TempDirectory temp ("dusk-backups-clock-rollback-");
    const auto dir = temp.path();
    const auto folder = dir / "backups";
    const auto now = Clock::now();
    const auto future = now + std::chrono::hours (24);
    stdfs::create_directory (folder);
    stdfs::path original;
    SECTION ("ordinary future backup") { original = folder / backups::fileName (future); }
    SECTION ("imported stamp beyond a nanosecond clock") { original = folder / "25000101-000000Z_session.json"; }
    SECTION ("copy 999 with holes before it") { original = folder / backups::fileName (future, 999); }
    write (original, "first");

    auto result = backups::keepSaved (dir, now, "second");
    REQUIRE (result.failures.empty());
    REQUIRE (result.written.size() == 1);
    CHECK (backups::newest (dir) == result.written.front());
    CHECK (backups::newest (dir, result.written.front()) == original);
    CHECK (result.written.front().filename() > original.filename());
    CHECK (read (original) == "first");
    result = backups::keepSaved (dir, now, "second");
    CHECK (result.failures.empty());
    CHECK (result.written.empty());
    result = backups::keepSaved (dir, now, "first");
    REQUIRE (result.failures.empty());
    REQUIRE (result.written.size() == 1);
    CHECK (backups::newest (dir) == result.written.front());

    for (int i = 0; i < backups::kKeepNewest + 5; ++i)
    {
        const auto bytes = "edit " + std::to_string (i);
        result = backups::keepSaved (dir, now, bytes);
        REQUIRE (result.failures.empty());
        REQUIRE (result.written.size() == 1);
        CHECK (backups::newest (dir) == result.written.front());
        CHECK (read (result.written.front()) == bytes);
    }
    CHECK (namesIn (folder).size() == backups::kKeepNewest);
}
