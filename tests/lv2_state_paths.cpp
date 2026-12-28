// LV2 state:mapPath abstract<->absolute translation. The live file-backed path
// is only exercised by a gated integration test needing a file-writing plugin,
// so the pure path logic is unit-tested here directly.

#include <catch2/catch_test_macros.hpp>

#include "TestTempDirectory.h"
#include "engine/lv2/Lv2StatePaths.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace duskstudio::lv2::statepaths;
namespace stdfs = std::filesystem;

namespace
{
using TempDirectory = duskstudio::test::TempDirectory;

void writeText (const stdfs::path& path, const char* text)
{
    stdfs::create_directories (path.parent_path());
    std::ofstream out (path, std::ios::binary | std::ios::trunc);
    out << text;
    if (! out) throw std::runtime_error ("could not write LV2 state test file");
}

std::string readText (const stdfs::path& path)
{
    std::ifstream in (path);
    return { std::istreambuf_iterator<char> (in), std::istreambuf_iterator<char>() };
}

// Establish a store the way a real session has one: written by earlier saves,
// not seconds ago. Timestamps that recent are deliberately treated as unusable
// for change detection.
void backdate (const stdfs::path& path)
{
    stdfs::last_write_time (
        path, stdfs::file_time_type::clock::now() - std::chrono::hours (24));
}

// One committed save: its state text, and the loop it wrote when there is one.
void saveGeneration (const stdfs::path& stateDir, const std::string& state, const char* loop = nullptr)
{
    std::error_code ec;
    const auto transaction = prepareNextGeneration (stateDir, ec);
    REQUIRE_FALSE (ec);
    writeText (transaction.next / kStateFileName, state.c_str());
    if (loop != nullptr) writeText (transaction.next / "loop.wav", loop);
    REQUIRE (commitNextGeneration (transaction, ec));
}

std::vector<std::string> statesIn (const stdfs::path& stateDir)
{
    std::error_code ec;
    std::vector<std::string> states;
    for (const auto& generation : generationsIn (stateDir, ec))
        states.push_back (readText (generation / kStateFileName));
    std::sort (states.begin(), states.end());
    return states;
}
} // namespace

TEST_CASE ("LV2 state paths: empty stateDir passes through", "[lv2][state]")
{
    REQUIRE (toAbsolute ({}, "samples/kick.wav") == "samples/kick.wav");
    REQUIRE (toAbstract ({}, "/anywhere/kick.wav") == "/anywhere/kick.wav");
}

TEST_CASE ("LV2 state paths: abstract resolves under cur/", "[lv2][state]")
{
    const stdfs::path dir = "/session/state/lv2/track01";

    // Compare as paths so the separator is platform-agnostic (toAbsolute
    // returns a native-separator string).
    REQUIRE (stdfs::path (toAbsolute (dir, "samples/kick.wav"))
             == (dir / "cur" / "samples" / "kick.wav").lexically_normal());

    // An already-absolute abstract path is left untouched.
    const auto abs = (stdfs::current_path() / "shared" / "ir.wav").u8string();
    REQUIRE (toAbsolute (dir, abs) == abs);
    // Anything that does not name a file under cur/ is refused outright rather
    // than handed back for the plugin to resolve against its own directory.
    REQUIRE (toAbsolute (dir, "").empty());
    REQUIRE (toAbsolute (dir, ".").empty());
    REQUIRE (toAbsolute (dir, "./").empty());
    REQUIRE (toAbsolute (dir, "samples/..").empty());
}

TEST_CASE ("LV2 state paths: absolute under cur/ becomes relative", "[lv2][state]")
{
    const stdfs::path dir = "/session/state/lv2/track01";

    const auto under = (dir / "cur" / "samples" / "kick.wav").u8string();
    REQUIRE (toAbstract (dir, under) == "samples/kick.wav");
    const auto unicode = (dir / "cur" / stdfs::u8path (u8"сэмплы")
                          / stdfs::u8path (u8"キック.wav")).u8string();
    REQUIRE (toAbstract (dir, unicode) == u8"сэмплы/キック.wav");

    // Files outside cur/ (and cur/ itself) pass through unchanged.
    REQUIRE (toAbstract (dir, "/etc/passwd") == "/etc/passwd");
    const auto curStr = (dir / "cur").u8string();
    REQUIRE (toAbstract (dir, curStr) == curStr);
}

#if defined(__linux__) || defined(__APPLE__)
TEST_CASE ("LV2 state paths: canonical state root handles a symlink alias",
           "[lv2][state][regression][issue-357]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto realRoot = temp.path() / "real";
    const auto aliasRoot = temp.path() / "alias";
    stdfs::create_directories (realRoot);
    stdfs::create_directory_symlink (realRoot, aliasRoot);

    const auto canonicalRoot = stdfs::weakly_canonical (realRoot);
    const auto stateDir = normalizeStateDirectory (aliasRoot / "state");
    REQUIRE (stateDir == canonicalRoot / "state");

    const auto payload = canonicalRoot / "state" / "cur" / "payload.txt";
    REQUIRE (toAbstract (stateDir, payload.u8string()) == "payload.txt");
}
#endif

TEST_CASE ("LV2 state paths: refuse escaping abstract paths",
           "[lv2][state][regression][issue-392]")
{
    const stdfs::path dir = "/session/state/lv2/track01";
    const auto cur = (dir / "cur").lexically_normal();

    // A blob that climbs out of cur/ resolves to nothing. Returning the input
    // would leave the plugin resolving it against the working directory.
    for (const auto* traversal : { "../../secret.wav", "..", "../",
                                   "samples/../../secret.wav", "a/b/../../../etc/passwd" })
        REQUIRE (toAbsolute (dir, traversal).empty());

    // A valid in-root path still maps, and an absolute one still passes through.
    // Build the absolute case from current_path: a leading separator alone is
    // not an absolute path on Windows, where the root name carries the drive.
    REQUIRE (stdfs::path (toAbsolute (dir, "samples/kick.wav"))
             == cur / "samples" / "kick.wav");
    const auto external = (stdfs::current_path() / "shared" / "ir.wav").u8string();
    REQUIRE (toAbsolute (dir, external) == external);

#if defined(_WIN32)
    REQUIRE (toAbsolute (dir, "..\\..\\secret.wav").empty());
    REQUIRE (toAbsolute (dir, "samples\\..\\..\\secret.wav").empty());
    REQUIRE (stdfs::path (toAbsolute (dir, "samples\\kick.wav"))
             == cur / "samples" / "kick.wav");
#else
    // Backslashes are ordinary filename characters on POSIX.
    for (const auto* mixed : { "..\\..\\secret.wav", "samples\\..\\..\\secret.wav",
                               "samples\\kick.wav" })
        REQUIRE (isWithin (cur, stdfs::path (toAbsolute (dir, mixed))));
#endif
}

#if defined(__linux__) || defined(__APPLE__)
TEST_CASE ("LV2 state paths: refuse abstract paths that escape through a directory symlink",
           "[lv2][state][regression][issue-392]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto stateDir = temp.path() / "state";
    const auto outside = temp.path() / "outside";
    stdfs::create_directories (stateDir / "cur");
    stdfs::create_directories (outside / "deeper");
    writeText (outside / "secret.txt", "secret");
    stdfs::create_directory_symlink (outside, stateDir / "cur" / "escape");

    REQUIRE (toAbsolute (stateDir, "escape/secret.txt").empty());
    REQUIRE (toAbsolute (stateDir, "escape/deeper/secret.txt").empty());
}

TEST_CASE ("LV2 state paths: abstract paths follow lilv's copy and link stores",
           "[lv2][state][regression][issue-392]")
{
    // lilv keeps one copy of a file the plugin wrote under <dir>/copy and
    // symlinks each generation at it. A file the plugin only referenced is
    // linked from <dir>/link straight at the user's original, which lives
    // outside the session on purpose. Both must still map.
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto stateDir = temp.path() / "state";
    const auto userSamples = temp.path() / "Music";
    stdfs::create_directories (stateDir / "cur");
    stdfs::create_directories (stateDir / "link");
    writeText (stateDir / "copy" / "bank.sfz", "<region>");
    writeText (userSamples / "kick.wav", "RIFF");
    stdfs::create_symlink (stdfs::path ("..") / "copy" / "bank.sfz",
                           stateDir / "cur" / "bank.sfz");
    stdfs::create_symlink (userSamples / "kick.wav", stateDir / "link" / "kick.wav");
    stdfs::create_symlink (stdfs::path ("..") / "link" / "kick.wav",
                           stateDir / "cur" / "kick.wav");

    REQUIRE (stdfs::path (toAbsolute (stateDir, "bank.sfz"))
             == stateDir / "cur" / "bank.sfz");
    REQUIRE (stdfs::path (toAbsolute (stateDir, "kick.wav"))
             == stateDir / "cur" / "kick.wav");
    REQUIRE (readText (toAbsolute (stateDir, "kick.wav")) == "RIFF");
}
#endif

TEST_CASE ("LV2 state paths: restore makePath stays under cur/", "[lv2][state]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    std::error_code ec;

    const auto nested = makeRestorePath (temp.path(), "restore/payload.txt", ec);
    REQUIRE_FALSE (ec);
    REQUIRE (nested == temp.path() / "cur" / "restore" / "payload.txt");
    REQUIRE (stdfs::is_directory (nested.parent_path()));

    for (const auto* unsafe : { "", ".", "../escape", "restore/../../escape" })
    {
        REQUIRE (makeRestorePath (temp.path(), unsafe, ec).empty());
        REQUIRE (ec == std::errc::invalid_argument);
    }

    const auto absolute = (temp.path() / "outside.txt").u8string();
    REQUIRE (makeRestorePath (temp.path(), absolute, ec).empty());
    REQUIRE (ec == std::errc::invalid_argument);
}

#if defined(__linux__) || defined(__APPLE__)
TEST_CASE ("LV2 state paths: restore makePath refuses a symlinked parent",
           "[lv2][state][regression][issue-393]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto stateDir = temp.path() / "state";
    const auto outside = temp.path() / "outside";
    stdfs::create_directories (stateDir / "cur");
    stdfs::create_directories (outside);
    stdfs::create_directory_symlink (outside, stateDir / "cur" / "escape");

    std::error_code ec;
    REQUIRE (makeRestorePath (stateDir, "escape/payload.txt", ec).empty());
    REQUIRE (ec);
    REQUIRE_FALSE (stdfs::exists (outside / "payload.txt"));

    // Nested under the symlink is refused on the same descriptor walk.
    REQUIRE (makeRestorePath (stateDir, "escape/deeper/payload.txt", ec).empty());
    REQUIRE (ec);
    REQUIRE_FALSE (stdfs::exists (outside / "deeper"));
}

TEST_CASE ("LV2 state paths: restore makePath refuses a symlinked cur",
           "[lv2][state][regression][issue-393]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto stateDir = temp.path() / "state";
    const auto outside = temp.path() / "outside";
    stdfs::create_directories (stateDir);
    stdfs::create_directories (outside);
    stdfs::create_directory_symlink (outside, stateDir / "cur");

    std::error_code ec;
    REQUIRE (makeRestorePath (stateDir, "payload.txt", ec).empty());
    REQUIRE (ec);
    REQUIRE_FALSE (stdfs::exists (outside / "payload.txt"));

    REQUIRE (makeRestorePath (stateDir, "nested/payload.txt", ec).empty());
    REQUIRE (ec);
    REQUIRE_FALSE (stdfs::exists (outside / "nested"));
}

TEST_CASE ("LV2 state paths: restore makePath refuses a symlinked leaf",
           "[lv2][state][regression][issue-393]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto stateDir = temp.path() / "state";
    const auto outside = temp.path() / "outside";
    stdfs::create_directories (stateDir / "cur" / "restore");
    stdfs::create_directories (outside);
    writeText (outside / "target.txt", "original");
    stdfs::create_symlink (outside / "target.txt",
                           stateDir / "cur" / "restore" / "payload.txt");

    std::error_code ec;
    REQUIRE (makeRestorePath (stateDir, "restore/payload.txt", ec).empty());
    REQUIRE (ec);
    REQUIRE (readText (outside / "target.txt") == "original");

    // A real file at the same leaf is a normal rewrite and stays allowed.
    stdfs::remove (stateDir / "cur" / "restore" / "payload.txt");
    writeText (stateDir / "cur" / "restore" / "payload.txt", "kept");
    REQUIRE (makeRestorePath (stateDir, "restore/payload.txt", ec)
             == stateDir / "cur" / "restore" / "payload.txt");
    REQUIRE_FALSE (ec);
}
#endif

TEST_CASE ("LV2 state paths: abstract<->absolute round-trips under cur/", "[lv2][state]")
{
    const stdfs::path dir = "/session/state/lv2/track01";
    const std::string abstractPath = "banks/piano/A0.flac";

    const auto absolute = toAbsolute (dir, abstractPath);
    REQUIRE (toAbstract (dir, absolute) == abstractPath);
}

TEST_CASE ("LV2 file-backed save stages before rotating cur",
           "[lv2][state][regression][issue-357]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto curSample = temp.path() / "cur" / "samples" / "voice.wav";
    writeText (curSample, "generation one");

    std::error_code ec;
    const auto transaction = prepareNextGeneration (temp.path(), ec);
    const auto& next = transaction.next;
    REQUIRE_FALSE (ec);
    REQUIRE (next == temp.path() / "next");

    // The plugin may retain this exact absolute path after restore. Preparing
    // the next save must not move it before lilv asks the plugin for state.
    REQUIRE (stdfs::exists (curSample));
    REQUIRE (readText (curSample) == "generation one");

    writeText (next / "samples" / "voice.wav", "generation two");
    REQUIRE (commitNextGeneration (transaction, ec));
    REQUIRE_FALSE (ec);
    REQUIRE (readText (temp.path() / "cur" / "samples" / "voice.wav")
             == "generation two");
    REQUIRE (readText (temp.path() / "prev" / "samples" / "voice.wav")
             == "generation one");
    REQUIRE_FALSE (stdfs::exists (temp.path() / "prev.old"));
    REQUIRE_FALSE (stdfs::exists (temp.path() / "cur" / kReadyMarkerName));

    // Lilv serializes paths relative to save_dir. After next/ becomes cur/ the
    // restore mapping must resolve that same abstract path to readable bytes.
    const auto restored = stdfs::path (toAbsolute (temp.path(), "samples/voice.wav"));
    REQUIRE (stdfs::is_regular_file (restored));
    REQUIRE (readText (restored) == "generation two");

    // A second successful save retains exactly one fallback generation.
    const auto thirdTransaction = prepareNextGeneration (temp.path(), ec);
    const auto& third = thirdTransaction.next;
    REQUIRE_FALSE (ec);
    writeText (third / "samples" / "voice.wav", "generation three");
    REQUIRE (commitNextGeneration (thirdTransaction, ec));
    REQUIRE (readText (temp.path() / "cur" / "samples" / "voice.wav")
             == "generation three");
    REQUIRE (readText (temp.path() / "prev" / "samples" / "voice.wav")
             == "generation two");
}

TEST_CASE ("LV2 shared-store durability ignores pre-existing immutable files",
           "[lv2][state][regression][issue-395]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto copy = temp.path() / "copy";
    const auto old = copy / "banks";
    stdfs::create_directories (old);

    // Model a sampler's established shared store with enough entries that
    // opening and fsyncing each one would dominate an autosave. File contents
    // stay tiny so the regression itself remains fast and deterministic.
    constexpr int oldFileCount = 2048;
    for (int i = 0; i < oldFileCount; ++i)
    {
        const auto sample = old / ("sample-" + std::to_string (i) + ".bin");
        writeText (sample, "old");
        backdate (sample);
    }

    const auto before = snapshotSharedStore (copy);
    REQUIRE (before.rootExisted);
    REQUIRE (before.entries.size() == (size_t) oldFileCount + 1);

    const auto fresh = copy / "new-bank" / "manifest.bin";
    const auto modified = old / "sample-17.bin";
    writeText (fresh, "new");
    writeText (modified, "modified-payload");
    const auto plan = planSharedStoreSync (copy, before);

    // The durability work is proportional to this transaction, not the size
    // of the shared store. No older sample path may be opened by the sync pass.
    REQUIRE (plan.files.size() == 2);
    REQUIRE (std::find (plan.files.begin(), plan.files.end(), fresh) != plan.files.end());
    REQUIRE (std::find (plan.files.begin(), plan.files.end(), modified) != plan.files.end());
    REQUIRE (plan.directories.size() == 3);
    REQUIRE (std::find (plan.directories.begin(), plan.directories.end(),
                        fresh.parent_path()) != plan.directories.end());
    REQUIRE (std::find (plan.directories.begin(), plan.directories.end(), old)
             != plan.directories.end());
    REQUIRE (plan.directories.back() == copy);
}

TEST_CASE ("LV2 staging recovers only a complete next generation",
           "[lv2][state][regression][issue-357]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    writeText (temp.path() / "next" / "state.bin", "incomplete");

    std::error_code ec;
    const auto freshTransaction = prepareNextGeneration (temp.path(), ec);
    const auto& fresh = freshTransaction.next;
    REQUIRE_FALSE (ec);
    REQUIRE (fresh == temp.path() / "next");
    REQUIRE_FALSE (stdfs::exists (fresh / "state.bin"));

    // Simulate a crash after commit marked serialization complete but before it
    // could rename next/ to cur/. The next save promotes the complete state.
    writeText (fresh / "state.bin", "recoverable");
    writeText (fresh / kReadyMarkerName, "ready\n");
    const auto recoveryTransaction = prepareNextGeneration (temp.path(), ec);
    const auto& afterRecovery = recoveryTransaction.next;
    REQUIRE_FALSE (ec);
    REQUIRE (afterRecovery == temp.path() / "next");
    REQUIRE (readText (temp.path() / "cur" / "state.bin") == "recoverable");
    REQUIRE_FALSE (stdfs::exists (afterRecovery / "state.bin"));

    TempDirectory fallback ("dusk-lv2-state-generation-");
    writeText (fallback.path() / "prev" / "state.bin", "previous");
    writeText (fallback.path() / "next" / "state.bin", "incomplete");
    const auto fallbackTransaction = prepareNextGeneration (fallback.path(), ec);
    const auto& afterFallback = fallbackTransaction.next;
    REQUIRE_FALSE (ec);
    REQUIRE (readText (fallback.path() / "cur" / "state.bin") == "previous");
    REQUIRE_FALSE (stdfs::exists (afterFallback / "state.bin"));

    // Restore must follow the persisted blob, not whichever rename happened
    // last before a crash. This is the state after next/ became cur/ but before
    // the enclosing session save committed.
    TempDirectory restore ("dusk-lv2-state-generation-");
    writeText (restore.path() / "cur" / kStateFileName, "uncommitted");
    writeText (restore.path() / "prev" / kStateFileName, "persisted");
    writeText (restore.path() / "prev.old" / kStateFileName, "older");
    REQUIRE (recoverGeneration (restore.path(), "persisted", ec));
    REQUIRE_FALSE (ec);
    REQUIRE (readText (restore.path() / "cur" / kStateFileName) == "persisted");
    REQUIRE (readText (restore.path() / "prev" / kStateFileName) == "uncommitted");
    REQUIRE (readText (restore.path() / "prev.old" / kStateFileName) == "older");
    REQUIRE_FALSE (stdfs::exists (restore.path() / "rejected"));
}

TEST_CASE ("LV2 failed file-backed save leaves cur and prev untouched",
           "[lv2][state][regression][issue-357]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    writeText (temp.path() / "cur"  / "state.bin", "current");
    writeText (temp.path() / "prev" / "state.bin", "previous");

    std::error_code ec;
    const auto transaction = prepareNextGeneration (temp.path(), ec);
    const auto& next = transaction.next;
    REQUIRE_FALSE (ec);
    writeText (next / "state.bin", "incomplete");

    // Mirrors a null lilv state or failed Turtle serialization.
    discardNextGeneration (temp.path());
    REQUIRE_FALSE (stdfs::exists (next));
    REQUIRE (readText (temp.path() / "cur"  / "state.bin") == "current");
    REQUIRE (readText (temp.path() / "prev" / "state.bin") == "previous");
}

TEST_CASE ("LV2 state file read reports a file it cannot read instead of throwing",
           "[lv2][state][regression]")
{
    TempDirectory temp ("dusk-lv2-state-read-");
    const auto stateFile = temp.path() / "cur" / kStateFileName;
    std::vector<std::uint8_t> bytes { 1, 2, 3 };

    SECTION ("absent")
    {
        REQUIRE (readStateFile (stateFile, bytes) == StateFileRead::missing);
        REQUIRE (bytes.empty());
    }

    SECTION ("readable")
    {
        writeText (stateFile, "saved state");
        REQUIRE (readStateFile (stateFile, bytes) == StateFileRead::read);
        REQUIRE (std::string (bytes.begin(), bytes.end()) == "saved state");
    }

    SECTION ("a directory in its place")
    {
        stdfs::create_directories (stateFile);
        auto result = StateFileRead::read;
        REQUIRE_NOTHROW (result = readStateFile (stateFile, bytes));
        REQUIRE (result == StateFileRead::failed);
        REQUIRE (bytes.empty());
    }

   #if defined(__linux__)
    // A regular file that opens, then fails its first read with EIO.
    SECTION ("a read that fails after a good open")
    {
        auto result = StateFileRead::read;
        REQUIRE_NOTHROW (result = readStateFile ("/proc/self/mem", bytes));
        REQUIRE (result == StateFileRead::failed);
        REQUIRE (bytes.empty());
    }
   #endif
}

TEST_CASE ("LV2 restore refuses generations that do not match the persisted blob",
           "[lv2][state][regression][issue-357]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    writeText (temp.path() / "cur" / kStateFileName, "newer state");
    writeText (temp.path() / "prev" / kStateFileName, "older state");

    std::error_code ec;
    REQUIRE_FALSE (recoverGeneration (temp.path(), "session backup state", ec));
    REQUIRE (ec == std::errc::state_not_recoverable);
    REQUIRE (readText (temp.path() / "cur" / kStateFileName) == "newer state");
    REQUIRE (readText (temp.path() / "prev" / kStateFileName) == "older state");

    // The presence of a managed-format marker is enough to make a generation
    // strict. A corrupt ready marker must not be mistaken for markerless legacy
    // cur/ and allowed through the blob parser.
    TempDirectory corruptMarker ("dusk-lv2-state-generation-");
    writeText (corruptMarker.path() / "cur" / kReadyMarkerName, "corrupt\n");
    REQUIRE_FALSE (recoverGeneration (
        corruptMarker.path(), "portable blob-only state", ec));
    REQUIRE (ec == std::errc::state_not_recoverable);

    // Old blob-only sessions have no generations and remain parseable.
    TempDirectory legacy ("dusk-lv2-state-generation-");
    REQUIRE (recoverGeneration (legacy.path(), "portable blob-only state", ec));
    REQUIRE_FALSE (ec);

    // An interrupted save that never acquired its ready marker is not a
    // generation. It must not make that same legacy blob ambiguous.
    TempDirectory stagedLegacy ("dusk-lv2-state-generation-");
    writeText (stagedLegacy.path() / "next" / kStateFileName, "incomplete");
    REQUIRE (recoverGeneration (
        stagedLegacy.path(), "portable blob-only state", ec));
    REQUIRE_FALSE (ec);
    REQUIRE_FALSE (stdfs::exists (stagedLegacy.path() / "next"));
}

TEST_CASE ("LV2 restore finds the files of any earlier save",
           "[lv2][state][regression][issue-1102]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto& dir = temp.path();
    for (const auto* save : { "save 1", "save 2", "save 3", "save 4", "save 5" })
        saveGeneration (dir, save, save);

    // Backups open in any order, and the save after each one still names the
    // state that was current before it.
    std::error_code ec;
    for (const auto* state : { "save 1", "save 5", "save 3", "save 2", "save 4", "save 1" })
    {
        INFO (state);
        REQUIRE (recoverGeneration (dir, state, ec));
        CHECK_FALSE (ec);
        CHECK (readText (dir / "cur" / kStateFileName) == state);
        CHECK (readText (dir / "cur" / "loop.wav") == state);
        CHECK (generationsIn (dir, ec).size() == 5);
    }
}

TEST_CASE ("LV2 rotation keeps no more generations than there are files for",
           "[lv2][state][regression][issue-1102]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto withoutFiles = temp.path() / "without-files";
    for (const auto* save : { "save 1", "save 2", "save 3", "save 4" })
        saveGeneration (withoutFiles, save);
    CHECK (statesIn (withoutFiles) == std::vector<std::string> { "save 3", "save 4" });

    const auto unchanged = temp.path() / "unchanged";
    saveGeneration (unchanged, "first", "first loop");
    for (int save = 0; save < 4; ++save) saveGeneration (unchanged, "same", "same loop");
    CHECK (statesIn (unchanged) == std::vector<std::string> { "first", "same", "same" });
}

TEST_CASE ("LV2 restore finds a generation that an interrupted rotation set aside",
           "[lv2][state][regression][issue-1102]")
{
    for (const auto* name : { "prev.old", "rejected" })
    {
        DYNAMIC_SECTION (name)
        {
            TempDirectory temp ("dusk-lv2-state-generation-");
            const auto& dir = temp.path();
            for (const auto* generation : { "cur", "prev", name })
            {
                writeText (dir / generation / kStateFileName, generation);
                writeText (dir / generation / "loop.wav", generation);
            }

            std::error_code ec;
            for (const auto* state : { name, "prev", "cur" })
            {
                INFO (state);
                REQUIRE (recoverGeneration (dir, state, ec));
                CHECK (readText (dir / "cur" / kStateFileName) == state);
                CHECK (readText (dir / "cur" / "loop.wav") == state);
            }
        }
    }
}

TEST_CASE ("LV2 restore tells a state that is gone from one it could not read",
           "[lv2][state][regression][issue-1102]")
{
    for (const auto* name : { "cur", "prev", "prev.old", "kept-1" })
    {
        DYNAMIC_SECTION (name)
        {
            TempDirectory temp ("dusk-lv2-state-generation-");
            writeText (temp.path() / "cur" / "loop.wav", "loop");
            stdfs::create_directories (temp.path() / name / kStateFileName);

            std::error_code ec;
            CHECK_FALSE (recoverGeneration (temp.path(), "session backup state", ec));
            CHECK (ec);
            CHECK (ec != std::errc::state_not_recoverable);
            CHECK (readText (temp.path() / "cur" / "loop.wav") == "loop");
        }
    }
}

TEST_CASE ("LV2 state whose files are gone gets a cur of its own and loses no other",
           "[lv2][state][regression][issue-1102]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto& dir = temp.path();
    for (const auto* save : { "save 1", "save 2", "save 3" }) saveGeneration (dir, save, save);

    std::error_code ec;
    REQUIRE_FALSE (recoverGeneration (dir, "lost", ec));
    REQUIRE (ec == std::errc::state_not_recoverable);
    REQUIRE (makeRoomForGeneration (dir, ec));
    CHECK_FALSE (stdfs::exists (dir / "cur"));
    CHECK (statesIn (dir) == std::vector<std::string> { "save 1", "save 2", "save 3" });

    // With cur/ free already there is nothing to move.
    REQUIRE (makeRoomForGeneration (dir, ec));
    CHECK_FALSE (ec);
    CHECK (statesIn (dir).size() == 3);
}

TEST_CASE ("LV2 kept generations go once nothing names them",
           "[lv2][state][regression][issue-1102]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto& dir = temp.path();
    for (const auto* save : { "save 1", "save 2", "save 3", "save 4", "save 5" })
        saveGeneration (dir, save, save);
    REQUIRE (statesIn (dir).size() == 5);

    std::vector<std::string> named { "save 2" };
    const auto isNamed = [&named] (const std::vector<std::uint8_t>& state)
    {
        return std::find (named.begin(), named.end(), std::string (state.begin(), state.end())) != named.end();
    };
    dropKeptGenerations (dir, isNamed);
    CHECK (statesIn (dir) == std::vector<std::string> { "save 2", "save 4", "save 5" });

    // One that cannot be read might be named.
    stdfs::create_directories (dir / "kept-9" / kStateFileName);
    named.clear();
    dropKeptGenerations (dir, isNamed);
    CHECK (stdfs::exists (dir / "kept-9"));
    std::error_code ec;
    CHECK (generationsIn (dir, ec).size() == 3);
}

TEST_CASE ("LV2 state copied to a slot with nothing loaded joins the kept generations",
           "[lv2][state][regression]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto slot = temp.path() / "slot";
    const auto copy = temp.path() / "copy-of-another" / "cur";
    writeText (copy / kStateFileName, "copied");
    writeText (copy / "loop.wav", "its loop");
    std::error_code ec;

    SECTION ("into a folder that is not there yet") {}
    SECTION ("beside what the slot saved")
    {
        for (const auto* save : { "save 1", "save 2", "save 3" }) saveGeneration (slot, save, save);
    }
    SECTION ("beside the same state without its files")
    {
        saveGeneration (slot, "save 1", "save 1");
        writeText (slot / "prev" / kStateFileName, "copied");
    }
    SECTION ("over the same state without its files")
    {
        writeText (slot / "cur" / kStateFileName, "copied");
    }
    SECTION ("beside a save that was not finished")
    {
        saveGeneration (slot, "save 1", "save 1");
        writeText (slot / "next" / kStateFileName, "half");
        writeText (slot / "next" / "loop.wav", "half");
    }
    SECTION ("beside a finished save that is still to be put in place")
    {
        saveGeneration (slot, "save 1", "save 1");
        writeText (slot / "next" / kStateFileName, "save 2");
        writeText (slot / "next" / "loop.wav", "save 2");
        writeText (slot / "next" / kReadyMarkerName, "ready\n");
    }
    auto expected = stdfs::exists (slot) ? statesIn (slot) : std::vector<std::string> {};
    expected.erase (std::remove (expected.begin(), expected.end(), "half"), expected.end());
    const auto current = readText (slot / "cur" / "loop.wav");

    // Twice, as Clone Track and its Redo do it.
    for (int time = 0; time < 2; ++time) REQUIRE (addKeptGeneration (slot, copy, ec));
    expected.insert (expected.begin(), "copied");
    CHECK (statesIn (slot) == expected);
    CHECK_FALSE (stdfs::exists (slot / "next"));
    CHECK (readText (slot / "cur" / "loop.wav") == current);

    REQUIRE (recoverGeneration (slot, "copied", ec));
    CHECK (readText (slot / "cur" / "loop.wav") == "its loop");
}

TEST_CASE ("LV2 state that cannot be copied to a slot changes nothing there",
           "[lv2][state][regression]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto slot = temp.path() / "slot";
    saveGeneration (slot, "save 1", "save 1");
    std::error_code ec;
    CHECK_FALSE (addKeptGeneration (slot, temp.path() / "nothing", ec));
    CHECK (ec);
    CHECK (statesIn (slot) == std::vector<std::string> { "save 1" });
}

TEST_CASE ("LV2 file put in the store takes no name that an older save links to",
           "[lv2][state][regression]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto slot = duskstudio::lv2::statepaths::normalizeStateDirectory (temp.path()) / "slot";
    const auto given = slot / "cur" / "loop.wav", older = slot / "kept-1" / "loop.wav";
    writeText (given, "new");
    stdfs::create_directories (slot / "copy");
    stdfs::create_directories (older.parent_path());
    stdfs::create_symlink ("../copy/loop.wav", older);
    std::optional<std::set<stdfs::path>> linked;
    const auto others = { slot / "cur" / ".dusk-link", slot / "cur" / "loop.wav.dusk-link" };
    for (const auto& file : others) writeText (file, "the plug-in's");

    SECTION ("whose file has gone")
    {
        CHECK (pathInStore (slot, given, linked) == slot / "copy" / "loop-2.wav");
        CHECK_FALSE (stdfs::exists (older));
    }
    SECTION ("whose file is another one")
    {
        writeText (slot / "copy" / "loop.wav", "old");
        CHECK (pathInStore (slot, given, linked) == slot / "copy" / "loop-2.wav");
        CHECK (readText (older) == "old");
    }
    SECTION ("unless it is the same file")
    {
        writeText (slot / "copy" / "loop.wav", "new");
        CHECK (pathInStore (slot, given, linked) == slot / "copy" / "loop.wav");
    }
    CHECK (stdfs::is_symlink (given));
    CHECK (readText (given) == "new");
    for (const auto& file : others) CHECK (readText (file) == "the plug-in's");
}

#if defined(__linux__) || defined(__APPLE__)
TEST_CASE ("LV2 shared files stay for as long as any generation links to them",
           "[lv2][state][regression][issue-1102]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto& dir = temp.path();
    std::error_code ec;
    for (const auto* save : { "1", "2", "3", "4" })
    {
        const auto shared = stdfs::path ("copy") / (std::string ("loop.") + save + ".wav");
        const auto transaction = prepareNextGeneration (dir, ec);
        writeText (dir / shared, save);
        stdfs::create_symlink (".." / shared, transaction.next / "loop.wav");
        writeText (transaction.next / kStateFileName, save);
        REQUIRE (commitNextGeneration (transaction, ec));
    }
    for (const auto* save : { "1", "2", "3", "4" })
    {
        INFO (save);
        REQUIRE (recoverGeneration (dir, save, ec));
        CHECK (readText (dir / "cur" / "loop.wav") == save);
    }

    // cur/ holds 4 and prev/ 3 again, so only what 1 and 2 linked to goes.
    dropKeptGenerations (dir, [] (const auto&) { return false; });
    CHECK_FALSE (stdfs::exists (dir / "copy" / "loop.1.wav"));
    CHECK_FALSE (stdfs::exists (dir / "copy" / "loop.2.wav"));
    CHECK (stdfs::exists (dir / "copy" / "loop.3.wav"));
    CHECK (stdfs::exists (dir / "copy" / "loop.4.wav"));
}
#endif

TEST_CASE ("LV2 state text tells saves apart that name the same files",
           "[lv2][state][regression][issue-1102]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    std::error_code ec;
    const auto textWith = [&] (const char* folder, const char* loop)
    {
        const auto generation = temp.path() / folder;
        writeText (generation / kStateFileName, "<loop.wav>");
        if (loop != nullptr) writeText (generation / "takes" / "loop.wav", loop);
        REQUIRE (stampFiles (generation, ec));
        CHECK_FALSE (ec);
        return readText (generation / kStateFileName);
    };

    const auto first = textWith ("a", "first loop");
    CHECK (first.rfind ("<loop.wav>\n# ", 0) == 0);
    CHECK (stampedWithFiles (first));
    CHECK (textWith ("b", "second loop") != first);
    CHECK (textWith ("c", "first loop") == first);

    CHECK (textWith ("d", nullptr) == "<loop.wav>");
    CHECK_FALSE (stampedWithFiles ("<loop.wav>"));
    CHECK_FALSE (stampedWithFiles (first + "more"));

   #if defined(__linux__) || defined(__APPLE__)
    // A shared file is told by its name in the store, whose files never change.
    const auto linked = [&] (const char* folder, const char* target)
    {
        stdfs::create_directories (temp.path() / folder);
        stdfs::create_symlink (target, temp.path() / folder / "loop.wav");
        return textWith (folder, nullptr);
    };
    const auto one = linked ("e", "../copy/loop.wav");
    CHECK (stampedWithFiles (one));
    CHECK (linked ("f", "../copy/loop.2.wav") != one);
    CHECK (linked ("g", "../copy/loop.wav") == one);

    // Two snapshots can reach different banks through the same relative name.
    const auto snapshot = [&] (const char* slot, const char* bank)
    {
        const auto folder = temp.path() / slot;
        const auto sample = temp.path() / bank / "loop.wav";
        writeText (sample, "same bytes");
        writeText (folder / "cur" / kStateFileName, "<loop.wav>");
        stdfs::create_directories (folder / "link");
        stdfs::create_symlink (sample, folder / "link/loop.wav");
        stdfs::create_symlink ("../link/loop.wav", folder / "cur/loop.wav");
        REQUIRE (stampFiles (folder / "cur", ec, true));
        return readText (folder / "cur" / kStateFileName);
    };
    const auto bankA = snapshot ("track01", "bankA");
    CHECK (snapshot ("track02", "bankB") != bankA);
    CHECK (snapshot ("track03", "bankA") == bankA);
   #endif
}

TEST_CASE ("LV2 state text without files never needs the state folder",
           "[lv2][state][regression][issue-1102]")
{
    CHECK_FALSE (mayNameFiles (
        "@prefix atom: <http://lv2plug.in/ns/ext/atom#> .\n"
        "<urn:duskstudio:lv2state> lv2:appliesTo <urn:test:plugin> ;\n"
        "  lv2:port [ lv2:symbol \"gain\" ; pset:value 0.5 ] ;\n"
        "  state:state [ <urn:test:plugin#chunk> \"QUJD\"^^xsd:base64Binary ] .\n"));

    CHECK (mayNameFiles ("<urn:test:plugin#path> \"loop.wav\"^^atom:Path"));
    CHECK (mayNameFiles ("<urn:test:plugin#path> \"loop.wav\"^^<http://lv2plug.in/ns/ext/atom#Path>"));
    CHECK (mayNameFiles ("<urn:test:plugin#path> <my%20loop.wav>"));
    CHECK (mayNameFiles ("<urn:test:plugin#path> <file:///samples/loop.wav>"));
    CHECK (mayNameFiles ("<urn:test:plugin#kick:01> 1 .\n# files 0123456789abcdef\n"));
}

TEST_CASE ("LV2 missing files are named the way the user knows them",
           "[lv2][state][regression][issue-1102]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto root = stdfs::canonical (temp.path());
    const auto dir = root / "track01";
    const auto before = root / "the session before Save As" / "track01";
    const auto missingName = [&] (const stdfs::path& file)
    {
        return missingFileName (file, [&] (const auto& named) { return isWithin (dir, named) || isWithin (before, named); });
    };
    writeText (dir / "cur" / "present.wav", "present");
    CHECK (missingName (dir / "cur" / "present.wav").empty());
    CHECK (missingName (dir / "cur" / "takes" / "loop.wav") == "takes/loop.wav");
    CHECK (missingName (before / "cur" / "takes" / "loop.wav") == "takes/loop.wav");
    CHECK (missingName (dir / "cur" / "loops" / "loop.wav") == "loops/loop.wav");
    CHECK (missingName (dir / "cur" / "takes" / "cur" / "loop.wav") == "takes/cur/loop.wav");
    CHECK (missingName (dir / "copy" / "A" / "loop.wav") != missingName (dir / "copy" / "B" / "loop.wav"));

    const auto external = root / "samples" / "hall.wav";
    CHECK (stdfs::path (missingName (external)) == external);

   #if defined(__linux__) || defined(__APPLE__)
    stdfs::create_directories (dir / "link");
    stdfs::create_symlink (external, dir / "link" / "hall.wav");
    stdfs::create_symlink ("../link/hall.wav", dir / "cur" / "hall.wav");
    stdfs::create_symlink ("../copy/kick.wav", dir / "cur" / "kick.wav");
    CHECK (missingName (dir / "cur" / "hall.wav") == external.u8string());
    CHECK (missingName (dir / "cur" / "kick.wav") == "kick.wav");
    writeText (external, "back");
    CHECK (missingName (dir / "cur" / "hall.wav").empty());

    // A drive that is not there leaves the links to it, and one can be followed by "..".
    const auto drive = root / "drive";
    stdfs::create_directory_symlink (drive / "kits" / "snares", root / "snares");
    stdfs::create_symlink (root / "snares" / ".." / "kicks" / "low.wav", dir / "cur" / "low.wav");
    stdfs::create_symlink (root / "snares" / "rim.wav", dir / "cur" / "rim.wav");
    CHECK (missingName (dir / "cur" / "low.wav") == (drive / "kits" / "kicks" / "low.wav").u8string());
    CHECK (missingName (dir / "cur" / "rim.wav") == (root / "snares" / "rim.wav").u8string());
    stdfs::create_directory_symlink (drive / "kits", root / "my kits");
    stdfs::create_symlink (root / "my kits" / "snares" / ".." / "tom.wav", dir / "cur" / "tom.wav");
    CHECK (missingName (dir / "cur" / "tom.wav") == (root / "my kits" / "tom.wav").u8string());
   #endif
}

#if defined(__linux__) || defined(__APPLE__)
// next/ holds the links lilv makes: for a file out of cur/ that is missing, to a
// copy it could not make, and for another file of the user's under a name that
// cur/ has too, to a new link of its own.
TEST_CASE ("LV2 save keeps the link to a missing file and leaves another file's link alone",
           "[lv2][state][regression][issue-1102]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto dir = temp.path() / "track01";
    const auto samples = temp.path() / "samples";
    for (const char* folder : { "cur", "next", "link" }) stdfs::create_directories (dir / folder);
    for (const char* name : { "hall.wav", "bank.wav" })
    {
        stdfs::create_symlink (samples / name, dir / "link" / name);
        stdfs::create_symlink (stdfs::path ("../link") / name, dir / "cur" / name);
    }
    writeText (samples / "bank.wav", "the bank before");
    stdfs::create_symlink ("../copy/hall.wav", dir / "next" / "hall.wav");
    stdfs::create_symlink (samples / "unplugged" / "bank.wav", dir / "link" / "bank.wav.2");
    stdfs::create_symlink ("../link/bank.wav.2", dir / "next" / "bank.wav");

    keepLinksToMissingFiles (dir / "cur", dir / "next");
    CHECK (stdfs::read_symlink (dir / "next" / "hall.wav") == "../link/hall.wav");
    CHECK (stdfs::read_symlink (dir / "next" / "bank.wav") == "../link/bank.wav.2");
}

namespace
{
// Every entry below a folder, a link with its target and a file with its text.
std::vector<std::string> contentsOf (const stdfs::path& folder)
{
    std::vector<std::string> contents;
    for (const auto& entry : stdfs::recursive_directory_iterator (folder))
    {
        auto line = entry.path().lexically_relative (folder).generic_u8string();
        if (entry.is_symlink()) line += " -> " + stdfs::read_symlink (entry.path()).u8string();
        else if (! entry.is_directory()) line += " = " + readText (entry.path());
        contents.push_back (std::move (line));
    }
    std::sort (contents.begin(), contents.end());
    return contents;
}
} // namespace

TEST_CASE ("LV2 state in another session's folder is copied and nothing there changes",
           "[lv2][state][regression]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto root = normalizeStateDirectory (temp.path());
    const auto slot = root / "other" / "state" / "lv2" / "track01";
    const auto samples = root / "samples";
    const auto copy = root / "copy";
    for (const auto* save : { "save 1", "save 2", "save 3" }) saveGeneration (slot, save, save);
    writeText (slot / "next" / "loop.wav", "being saved");

    const auto oldest = slot / "kept-1";
    writeText (slot / "copy" / "bank.wav", "shared");
    writeText (slot.parent_path() / "track02" / "copy" / "voice.wav", "of track 2");
    writeText (samples / "hall.wav", "the user's");
    stdfs::create_directories (slot / "link");
    for (const char* name : { "hall.wav", "unplugged.wav" })
    {
        stdfs::create_symlink (samples / name, slot / "link" / name);
        stdfs::create_symlink (stdfs::path ("../link") / name, oldest / name);
    }
    stdfs::create_symlink ("../copy/bank.wav", oldest / "bank.wav");
    stdfs::create_symlink ("../copy/lost.wav", oldest / "lost.wav");
    stdfs::create_directories (oldest / "takes");
    stdfs::create_symlink ("../../../track02/copy/voice.wav", oldest / "takes" / "voice.wav");
    const auto before = contentsOf (root / "other");

    std::error_code ec;
    const auto requireCopied = [&] (const stdfs::path& from)
    {
        REQUIRE (borrowGeneration (from, "save 1", copy, ec));
        const auto cur = copy / "cur";
        CHECK (readText (cur / kStateFileName) == "save 1");
        CHECK (readText (cur / "loop.wav") == "save 1");
        CHECK (readText (cur / "bank.wav") == "shared");
        CHECK (readText (cur / "takes" / "voice.wav") == "of track 2");
        CHECK_FALSE (stdfs::is_symlink (cur / "bank.wav"));
        CHECK_FALSE (stdfs::is_symlink (cur / "takes" / "voice.wav"));
        CHECK (stdfs::read_symlink (cur / "hall.wav") == samples / "hall.wav");
        CHECK (stdfs::read_symlink (cur / "unplugged.wav") == samples / "unplugged.wav");
        CHECK_FALSE (stdfs::is_symlink (cur / "lost.wav"));
        const auto isState = [&copy] (const auto& file) { return isWithin (copy, file); };
        CHECK (missingFileName (cur / "lost.wav", isState) == "lost.wav");
        CHECK (missingFileName (cur / "unplugged.wav", isState) == (samples / "unplugged.wav").u8string());
    };
    const auto own = root / "session" / "state" / "lv2" / "track01";
    SECTION ("an older save, with the files it shares")
    {
        requireCopied (slot);
    }
    SECTION ("that save, as a link in the session's own folder")
    {
        stdfs::create_directories (own);
        stdfs::create_directory_symlink (oldest, own / "cur");
        requireCopied (own);
    }
    SECTION ("a save in the session's own folder, with links to the stores")
    {
        stdfs::create_directories (own);
        stdfs::copy (oldest, own / "cur", stdfs::copy_options::recursive | stdfs::copy_options::copy_symlinks);
        for (const char* store : { "copy", "link" })
            stdfs::create_directory_symlink (slot / store, own / store);
        stdfs::create_directory_symlink (slot.parent_path() / "track02", own.parent_path() / "track02");
        requireCopied (own);
    }
    SECTION ("a save moved out of its slot, with a link to it there and one back to the store")
    {
        const auto moved = root / "archive" / "save";
        writeText (moved / kStateFileName, "save 1");
        writeText (own / "copy" / "bank.wav", "shared");
        stdfs::create_symlink (own / "copy" / "bank.wav", moved / "bank.wav");
        stdfs::create_directory_symlink (moved, own / "cur");
        REQUIRE (borrowGeneration (own, "save 1", copy, ec));
        const auto bank = copy / "cur" / "bank.wav";
        CHECK_FALSE (stdfs::is_symlink (bank));
        CHECK (readText (bank) == "shared");
    }
    SECTION ("a state none of its saves has")
    {
        CHECK_FALSE (borrowGeneration (slot, "save 9", copy, ec));
        CHECK (ec == std::errc::state_not_recoverable);
        CHECK_FALSE (stdfs::exists (copy / "cur"));
    }
    SECTION ("a slot it has no folder for")
    {
        CHECK (borrowGeneration (slot.parent_path() / "track09", "save 1", copy, ec));
        CHECK_FALSE (stdfs::exists (copy / "cur"));
    }
    CHECK (contentsOf (root / "other") == before);

    const auto legacy = root / "legacy";
    writeText (legacy / "cur" / "voice.wav", "from before generations");
    CHECK (borrowGeneration (legacy, "a legacy state", root / "legacy copy", ec));
    CHECK (readText (root / "legacy copy" / "cur" / "voice.wav") == "from before generations");
}

// next/ holds the links lilv makes for a file outside the slot's folder.
TEST_CASE ("LV2 save copies the files that are in another state folder", "[lv2][state][regression]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto root = normalizeStateDirectory (temp.path());
    const auto before = root / "before" / "state" / "lv2" / "track01";
    const auto slots = root / "session" / "state" / "lv2";
    const auto slot = slots / "track02";
    for (const char* folder : { "cur", "next", "copy", "link" }) stdfs::create_directories (slot / folder);
    const auto linkFrom = [&slot] (const char* generation, const stdfs::path& file)
    {
        const auto name = file.filename();
        stdfs::remove (slot / "link" / name);
        stdfs::create_symlink (file, slot / "link" / name);
        stdfs::create_symlink (stdfs::path ("../link") / name, slot / generation / name);
    };
    const auto next = slot / "next" / "ir.wav";
    std::error_code ec;
    const auto save = [&]
    {
        return copyFilesOfOtherFolders (slot, [&] (const stdfs::path& file)
        {
            return isWithin (before.parent_path(), file) || isWithin (slots, file);
        }, ec);
    };

    SECTION ("one copy, however many saves")
    {
        writeText (before / "copy" / "ir.wav", "impulse");
        for (int count = 0; count < 3; ++count)
        {
            stdfs::remove (next);
            linkFrom ("next", before / "copy" / "ir.wav");
            REQUIRE (save());
            CHECK (stdfs::read_symlink (next) == "../copy/ir.wav");
            CHECK (readText (next) == "impulse");
        }
        CHECK (contentsOf (slot / "copy") == std::vector<std::string> { "ir.wav = impulse" });
    }
    SECTION ("a second file of the name keeps its extension")
    {
        writeText (before / "copy" / "ir.wav", "impulse");
        writeText (slot / "copy" / "ir.wav", "another");
        linkFrom ("next", before / "copy" / "ir.wav");
        REQUIRE (save());
        CHECK (stdfs::read_symlink (next) == "../copy/ir-2.wav");
        CHECK (readText (next) == "impulse");
        CHECK (readText (slot / "copy" / "ir.wav") == "another");
    }
    SECTION ("gone since the last save, which has it")
    {
        writeText (slot / "copy" / "ir.wav", "impulse");
        stdfs::create_symlink ("../copy/ir.wav", slot / "cur" / "ir.wav");
        linkFrom ("next", before / "cur" / "ir.wav");
        REQUIRE (save());
        CHECK (stdfs::read_symlink (next) == "../copy/ir.wav");
    }
    SECTION ("gone because the slot it is in has just saved without it")
    {
        const auto original = slots / "track01";
        writeText (original / "copy" / "ir.wav", "impulse");
        writeText (root / "samples" / "hall.wav", "the user's");
        stdfs::create_directories (original / "prev");
        stdfs::create_symlink ("../copy/ir.wav", original / "prev" / "ir.wav");
        stdfs::create_symlink (root / "samples" / "hall.wav", original / "prev" / "hall.wav");
        linkFrom ("next", original / "cur" / "ir.wav");
        linkFrom ("next", original / "cur" / "hall.wav");
        REQUIRE (save());
        CHECK (stdfs::read_symlink (next) == "../copy/ir.wav");
        CHECK (readText (next) == "impulse");
        CHECK (stdfs::read_symlink (slot / "next" / "hall.wav") == root / "samples" / "hall.wav");
    }
    SECTION ("the user's own file, or one gone everywhere, stays as it was linked")
    {
        writeText (root / "samples" / "ir.wav", "the user's");
        linkFrom ("next", root / "samples" / "ir.wav");
        linkFrom ("next", root / "unplugged" / "kick.wav");
        linkFrom ("next", before / "cur" / "lost.wav");
        linkFrom ("next", before / "copy" / "pruned.wav");
        REQUIRE (save());
        for (const char* name : { "ir.wav", "kick.wav", "lost.wav", "pruned.wav" })
            CHECK (stdfs::read_symlink (slot / "next" / name) == stdfs::path ("../link") / name);
        CHECK (stdfs::is_empty (slot / "copy"));
    }
    SECTION ("the user's own file, missing, that the link finds through that folder")
    {
        const auto hall = root / "unplugged" / "hall.wav";
        stdfs::create_directories (before / "cur");
        stdfs::create_symlink (hall, before / "cur" / "hall.wav");
        linkFrom ("next", before / "cur" / "hall.wav");
        REQUIRE (save());
        CHECK (stdfs::read_symlink (slot / "next" / "hall.wav") == hall);
    }
}
#endif

TEST_CASE ("LV2 restore accepts the empty cur directory shipped by legacy sessions",
           "[lv2][state][regression][issue-385]")
{
    TempDirectory legacy ("dusk-lv2-state-generation-");
    stdfs::create_directories (legacy.path() / "cur");

    std::error_code ec;
    REQUIRE (recoverGeneration (legacy.path(), "legacy serialized state", ec));
    REQUIRE_FALSE (ec);
    REQUIRE (stdfs::is_directory (legacy.path() / "cur"));
}

TEST_CASE ("LV2 restore accepts legacy cur and prev file-backed generations",
           "[lv2][state][regression][issue-385]")
{
    TempDirectory legacy ("dusk-lv2-state-generation-");
    const auto currentSample = legacy.path() / "cur" / "samples" / "voice.wav";
    const auto previousSample = legacy.path() / "prev" / "samples" / "voice.wav";
    writeText (currentSample, "current legacy sample bytes");
    writeText (previousSample, "previous legacy sample bytes");

    std::error_code ec;
    REQUIRE (recoverGeneration (legacy.path(), "legacy serialized state", ec));
    REQUIRE_FALSE (ec);
    REQUIRE (stdfs::path (toAbsolute (legacy.path(), "samples/voice.wav"))
             == currentSample);
    REQUIRE (readText (currentSample) == "current legacy sample bytes");
    REQUIRE (readText (previousSample) == "previous legacy sample bytes");

    // A legacy save interrupted after cur/ rotated to prev/ must promote that
    // markerless fallback before resolving the blob's relative file paths.
    TempDirectory interrupted ("dusk-lv2-state-generation-");
    const auto interruptedSample =
        interrupted.path() / "prev" / "samples" / "voice.wav";
    writeText (interruptedSample, "interrupted legacy sample bytes");
    REQUIRE (recoverGeneration (
        interrupted.path(), "legacy serialized state", ec));
    REQUIRE_FALSE (ec);
    const auto promotedSample = interrupted.path() / "cur" / "samples" / "voice.wav";
    REQUIRE (readText (promotedSample) == "interrupted legacy sample bytes");
    REQUIRE_FALSE (stdfs::exists (interrupted.path() / "prev"));
}

TEST_CASE ("LV2 restore makePath does not poison a blob-only session on reopen",
           "[lv2][state][regression][issue-385]")
{
    TempDirectory session ("dusk-lv2-state-generation-");
    constexpr const char* state = "portable blob-only state";
    std::error_code ec;

    // First open has no generated state, so the serialized-state parser is the
    // source of truth. A plugin may call state:makePath while restoring it.
    REQUIRE (recoverGeneration (session.path(), state, ec));
    const auto derived = makeRestorePath (session.path(), "cache/derived.bin", ec);
    REQUIRE_FALSE (ec);
    writeText (derived, "derived on first open");

    // Reopening the unchanged session must still reach that same blob parser;
    // makePath's legacy cur/ is not an incomplete new-format generation.
    REQUIRE (recoverGeneration (session.path(), state, ec));
    REQUIRE_FALSE (ec);
    REQUIRE (readText (derived) == "derived on first open");
}

TEST_CASE ("LV2 shared-store durability syncs entries stamped inside one timestamp tick",
           "[lv2][state][regression][issue-458]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    const auto copy = temp.path() / "copy";
    const auto settled = copy / "settled.bin";
    const auto rewritten = copy / "rewritten.bin";
    writeText (settled, "aaaa");
    writeText (rewritten, "aaaa");
    backdate (settled);

    const auto before = snapshotSharedStore (copy);
    REQUIRE (before.rootExisted);
    const auto stamp = stdfs::last_write_time (rewritten);

    // Same size, same mtime: the pair the plan compares cannot tell this apart
    // from the bytes it replaced, so its recency has to be what forces the sync.
    writeText (rewritten, "bbbb");
    stdfs::last_write_time (rewritten, stamp);

    const auto plan = planSharedStoreSync (copy, before);
    REQUIRE (plan.files.size() == 1);
    REQUIRE (plan.files.front() == rewritten);
    REQUIRE (plan.directories.empty());
}

TEST_CASE ("LV2 save sweeps the shared store only when it wrote a new revision",
           "[lv2][state][regression][issue-458]")
{
    TempDirectory temp ("dusk-lv2-state-generation-");
    std::error_code ec;

    const auto commitGeneration = [&] (const char* contents)
    {
        const auto transaction = prepareNextGeneration (temp.path(), ec);
        REQUIRE_FALSE (ec);
        REQUIRE_FALSE (transaction.next.empty());
        writeText (transaction.next / "state.bin", contents);
        return transaction;
    };

    REQUIRE (commitNextGeneration (commitGeneration ("generation zero"), ec));

    const auto orphan = temp.path() / "copy" / "orphan.bin";
    writeText (orphan, "left by an older revision");
    backdate (orphan);

    // Nothing in copy/ or link/ moved, so no generation can have lost its last
    // reference and the store must not be walked.
    REQUIRE (commitNextGeneration (commitGeneration ("generation one"), ec));
    REQUIRE (stdfs::exists (orphan));

    const auto transaction = commitGeneration ("generation two");
    const auto revision = temp.path() / "copy" / "bank-1.bin";
    writeText (revision, "new revision");
    stdfs::create_symlink (revision, transaction.next / "bank.bin");
    REQUIRE (commitNextGeneration (transaction, ec));
    REQUIRE (stdfs::exists (revision));
    REQUIRE_FALSE (stdfs::exists (orphan));
}
