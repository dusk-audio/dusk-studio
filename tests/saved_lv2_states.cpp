#include <catch2/catch_test_macros.hpp>

#include "TestFolderLink.h"
#include "TestTempDirectory.h"
#include "engine/lv2/Lv2StatePaths.h"
#include "foundation/Base64.h"
#include "session/SavedLv2States.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{
namespace stdfs = std::filesystem;

void write (const stdfs::path& file, const std::string& text)
{
    stdfs::create_directories (file.parent_path());
    std::ofstream (file, std::ios::binary) << text;
}

// A session file that names one LV2 state, laid out as a save writes it.
void writeSession (const stdfs::path& file, const std::string& state)
{
    write (file, "{\n  \"tracks\": [\n    {\n      \"native_lv2_state\": \""
                 + dusk::base64::encode (reinterpret_cast<const std::uint8_t*> (state.data()), state.size())
                 + "\"\n    }\n  ]\n}\n");
}

void writeGeneration (const stdfs::path& generation, const std::string& state)
{
    write (generation / "state.ttl", state);
    write (generation / "loop.wav", "audio of " + state);
}

// The other session that a link gives this one's slot to, as a path without links.
stdfs::path otherSessionHolding (const stdfs::path& session, const char* slotTag)
{
    const auto other = duskstudio::lv2::statepaths::otherSessionHolding (session / "state" / "lv2" / slotTag);
    return other.empty() ? other : stdfs::canonical (other);
}

std::vector<std::string> generationsOf (const stdfs::path& slot)
{
    std::vector<std::string> names;
    for (const auto& entry : stdfs::directory_iterator (slot))
        names.push_back (entry.path().filename().u8string());
    std::sort (names.begin(), names.end());
    return names;
}
} // namespace

TEST_CASE ("An older LV2 state stays for as long as a saved copy of the session names it",
           "[session][backups][lv2][issue-1102]")
{
    const duskstudio::test::TempDirectory temp ("dusk-saved-lv2-states-");
    const auto session = temp.path();
    const auto track = session / "state" / "lv2" / "track01";
    const auto aux = session / "state" / "lv2" / "aux01-slot01";
    const auto backup = session / "backups" / "20261108-143005Z_session.json";

    writeGeneration (track / "cur", "the latest");
    writeGeneration (track / "kept-2", "named by nothing");
    writeGeneration (track / "kept-3", "named by session.json");
    writeGeneration (aux / "kept-1", "named by the autosave");
    writeGeneration (aux / "kept-2", "named by nothing");
    writeSession (session / "session.json", "named by session.json");
    writeSession (session / "session.json.autosave", "named by the autosave");

    SECTION ("JSON escapes in both the key and the state are decoded before pruning")
    {
        writeGeneration (track / "kept-1", "abc");
        write (backup, R"({"tracks":[{"native_lv\u0032_state":"\u0059WJj"}]})");
    }
    SECTION ("a plain key can have an escaped value")
    {
        writeGeneration (track / "kept-1", "abc");
        write (backup, R"({"tracks":[{"native_lv2_state":"\u0059WJj"}]})");
    }
    SECTION ("a canonical backup is readable")
    {
        writeGeneration (track / "kept-1", "named by the backup");
        writeSession (backup, "named by the backup");
    }

    duskstudio::savedlv2states::dropUnnamed (session);
    CHECK (generationsOf (track) == std::vector<std::string> { "cur", "kept-1", "kept-3" });
    CHECK (generationsOf (aux) == std::vector<std::string> { "kept-1" });

    stdfs::remove (backup);
    writeSession (session / "session.json", "the latest");
    duskstudio::savedlv2states::dropUnnamed (session);
    CHECK (generationsOf (track) == std::vector<std::string> { "cur" });
    CHECK (generationsOf (aux) == std::vector<std::string> { "kept-1" });
}

TEST_CASE ("No older LV2 state goes while a saved copy of the session cannot be read",
           "[session][backups][lv2][issue-1102]")
{
    const duskstudio::test::TempDirectory temp ("dusk-saved-lv2-states-");
    const auto session = temp.path();
    const auto track = session / "state" / "lv2" / "track01";
    writeGeneration (track / "kept-1", "named by nothing that can be read");
    writeSession (session / "session.json", "the latest");
    const auto autosave = session / "session.json.autosave";
    SECTION ("unreadable file") { stdfs::create_directories (autosave); }
    SECTION ("incomplete JSON") { write (autosave, R"({"tracks":[)"); }
    SECTION ("undecodable state") { write (autosave, R"({"native_lv2_state":"!"})"); }
    SECTION ("wrong state type") { write (autosave, R"({"native_lv2_state":42})"); }

    duskstudio::savedlv2states::dropUnnamed (session);
    CHECK (generationsOf (track) == std::vector<std::string> { "kept-1" });

    stdfs::remove (session / "session.json.autosave");
    duskstudio::savedlv2states::dropUnnamed (session);
    CHECK (generationsOf (track).empty());
}

TEST_CASE ("A save leaves the LV2 states behind a linked folder to the session they belong to",
           "[session][backups][lv2]")
{
    const duskstudio::test::TempDirectory temp ("dusk-saved-lv2-states-");
    const auto original = temp.path() / "original";
    const auto second = temp.path() / "second";
    const auto slot = original / "state" / "lv2" / "track01";
    const auto backup = original / "backups" / "20261108-143005Z_session.json";
    writeGeneration (slot / "cur", "the latest");
    writeGeneration (slot / "kept-1", "named by the original's backup");
    write (slot / "copy" / "loop.wav", "shared audio");
    writeSession (original / "session.json", "the latest");
    writeSession (backup, "named by the original's backup");
    writeSession (second / "session.json", "the second session's own");

    const auto secondSlot = second / "state" / "lv2" / "track01";
    SECTION ("the slot is a link")
    {
        stdfs::create_directories (secondSlot.parent_path());
        duskstudio::test::linkFolder (slot, secondSlot);
    }
    SECTION ("the folder of all slots is a link")
    {
        stdfs::create_directories (second / "state");
        duskstudio::test::linkFolder (original / "state" / "lv2", second / "state" / "lv2");
    }
    SECTION ("the state folder is a link")
    {
        duskstudio::test::linkFolder (original / "state", second / "state");
    }
    SECTION ("only the store of shared files is a link")
    {
        writeGeneration (secondSlot / "kept-1", "named by nothing");
        duskstudio::test::linkFolder (slot / "copy", secondSlot / "copy");
    }

    duskstudio::savedlv2states::dropUnnamed (second);
    CHECK (generationsOf (slot) == std::vector<std::string> { "copy", "cur", "kept-1" });
    CHECK (stdfs::exists (slot / "kept-1" / "loop.wav"));
    CHECK (stdfs::exists (slot / "copy" / "loop.wav"));

    duskstudio::savedlv2states::dropUnnamed (original);
    CHECK (stdfs::exists (slot / "kept-1" / "loop.wav"));
    stdfs::remove (backup);
    duskstudio::savedlv2states::dropUnnamed (original);
    CHECK_FALSE (stdfs::exists (slot / "kept-1"));
}

TEST_CASE ("A linked LV2 state folder is another session's only when that session is there", "[session][lv2]")
{
    const duskstudio::test::TempDirectory temp ("dusk-saved-lv2-states-");
    const auto root = stdfs::canonical (temp.path());
    const auto original = root / "original";
    const auto second = root / "second";
    const auto slot = original / "state" / "lv2" / "track01";
    writeGeneration (slot / "cur", "the latest");
    writeSession (second / "session.json", "the second session's own");
    CHECK (otherSessionHolding (second, "track01").empty());

    SECTION ("the state folder is a link")
    {
        duskstudio::test::linkFolder (original / "state", second / "state");
    }
    SECTION ("the state folder is a link to one that is a link itself")
    {
        stdfs::create_directories (root / "larger");
        stdfs::rename (original / "state", root / "larger" / "state");
        duskstudio::test::linkFolder (root / "larger" / "state", original / "state");
        duskstudio::test::linkFolder (original / "state", second / "state");
    }
    SECTION ("the state folder is a link to what the other session's own link leads to")
    {
        stdfs::rename (original / "state", original / "states of June");
        duskstudio::test::linkFolder (original / "states of June", original / "state");
        duskstudio::test::linkFolder (original / "states of June", second / "state");
    }
    SECTION ("the slot is a link to what the other session's own link leads to")
    {
        stdfs::rename (slot, original / "drums");
        duskstudio::test::linkFolder (original / "drums", slot);
        stdfs::create_directories (second / "state" / "lv2");
        duskstudio::test::linkFolder (original / "drums", second / "state" / "lv2" / "track01");
    }
   #if ! defined(_WIN32)
    SECTION ("the other slot is a link whose parent permits traversal but not listing")
    {
        stdfs::rename (slot, original / "drums");
        duskstudio::test::linkFolder (original / "drums", slot);
        stdfs::create_directories (second / "state" / "lv2");
        const auto alias = second / "state" / "lv2" / "track01";
        duskstudio::test::linkFolder (slot, alias);
        writeSession (original / "session.json", "the latest");

        const auto permissions = stdfs::status (slot.parent_path()).permissions();
        stdfs::permissions (slot.parent_path(), stdfs::perms::owner_exec);
        CHECK (stdfs::equivalent (alias, original / "drums"));
        CHECK (otherSessionHolding (second, "track01") == original);
        stdfs::permissions (slot.parent_path(), permissions);
        return;
    }
    SECTION ("the state folder is a link that goes up from where another one leads")
    {
        stdfs::create_directories (original / "takes");
        stdfs::create_directory_symlink (original / "takes", root / "into the original");
        stdfs::create_directory_symlink ("../into the original/../state", second / "state");
    }
    SECTION ("the state folder is a link that goes up from where the other session's own link leads")
    {
        stdfs::create_directories (root / "larger");
        stdfs::rename (original / "state", root / "larger" / "state");
        stdfs::create_directory_symlink ("../larger/state", original / "state");
        stdfs::create_directory_symlink ("../original/state/../state", second / "state");
    }
    SECTION ("the state folder is behind links that go up from where others lead")
    {
        stdfs::create_directories (original / "takes" / "June");
        stdfs::create_directories (root / "ways");
        stdfs::create_directory_symlink ("../original/takes/June", root / "ways" / "June");
        stdfs::create_directory_symlink ("June/../../takes", root / "ways" / "takes");
        stdfs::create_directory_symlink ("../ways/./takes/../state/", second / "state");
    }
   #endif
    SECTION ("the slot is a link to another slot")
    {
        stdfs::create_directories (second / "state" / "lv2");
        duskstudio::test::linkFolder (slot, second / "state" / "lv2" / "track02");
        // A shell completes the name of a folder with a slash behind it.
        duskstudio::test::linkFolder (slot / "", second / "state" / "lv2" / "track03");
        CHECK (otherSessionHolding (second, "track02").empty());
        writeSession (original / "session.json", "the latest");
        CHECK (otherSessionHolding (second, "track02") == original);
        CHECK (otherSessionHolding (second, "track03") == original);
        CHECK (otherSessionHolding (second, "track01").empty());
        return;
    }

    REQUIRE (stdfs::equivalent (second / "state" / "lv2" / "track01", original / "state" / "lv2" / "track01"));
    CHECK (otherSessionHolding (second, "track01").empty());
    const auto backup = original / "backups" / "20261108-143005Z_session.json";
    for (const auto& left : { original / "session.json", original / "session.json.autosave", backup })
    {
        CAPTURE (left);
        writeSession (left, "the latest");
        CHECK (otherSessionHolding (second, "track01") == original);
        CHECK (otherSessionHolding (original, "track01").empty());
        stdfs::remove (left);
    }
    CHECK (otherSessionHolding (second, "track01").empty());

    writeSession (backup, "the latest");
    duskstudio::test::linkFolder (original, root / "the original by another name");
    CHECK (otherSessionHolding (root / "the original by another name", "track01").empty());
}

TEST_CASE ("A linked LV2 state folder is another session's before that one uses the slot", "[session][lv2]")
{
    const duskstudio::test::TempDirectory temp ("dusk-saved-lv2-states-");
    const auto root = stdfs::canonical (temp.path());
    const auto original = root / "original";
    const auto second = root / "second";
    writeSession (original / "session.json", "the latest");
    writeSession (second / "session.json", "the second session's own");
    stdfs::create_directories (original / "state");

    SECTION ("the state folder is a link")
    {
        duskstudio::test::linkFolder (original / "state", second / "state");
    }
    SECTION ("the folder of all slots is a link to the other session's state folder")
    {
        stdfs::create_directories (second / "state");
        duskstudio::test::linkFolder (original / "state", second / "state" / "lv2");
    }
    SECTION ("the folder of all slots is a link to what the other session's own link leads to")
    {
        stdfs::create_directories (original / "slots of June");
        duskstudio::test::linkFolder (original / "slots of June", original / "state" / "lv2");
        stdfs::create_directories (second / "state");
        duskstudio::test::linkFolder (original / "slots of June", second / "state" / "lv2");
    }
    SECTION ("the state folder is a link to the other session's own link, which leads to nothing")
    {
        stdfs::rename (original / "state", original / "states of June");
        duskstudio::test::linkFolder (original / "states of June", original / "state");
        duskstudio::test::linkFolder (original / "state", second / "state");
        stdfs::remove (original / "states of June");
    }
    CHECK (otherSessionHolding (second, "track01") == original);
    CHECK (otherSessionHolding (original, "track01").empty());
}

TEST_CASE ("A link in an LV2 slot's folder makes the slot another session's", "[session][lv2]")
{
    const duskstudio::test::TempDirectory temp ("dusk-saved-lv2-states-");
    const auto root = stdfs::canonical (temp.path());
    const auto original = root / "original";
    const auto second = root / "second";
    const auto slot = original / "state" / "lv2" / "track01";
    const auto secondSlot = second / "state" / "lv2" / "track01";
    writeSession (second / "session.json", "the second session's own");
    stdfs::create_directories (secondSlot);
    for (const auto* name : { "cur", "copy", "link" })
    {
        CAPTURE (name);
        stdfs::create_directories (slot / name);
        duskstudio::test::linkFolder (slot / name, secondSlot / name);
        CHECK (otherSessionHolding (second, "track01").empty());
        writeSession (original / "session.json", "the latest");
        CHECK (otherSessionHolding (second, "track01") == original);
        CHECK (otherSessionHolding (original, "track01").empty());

       #if ! defined(_WIN32)
        const auto permissions = stdfs::status (secondSlot).permissions();
        stdfs::permissions (secondSlot, stdfs::perms::owner_exec | stdfs::perms::owner_write);
        CHECK (stdfs::equivalent (secondSlot / name, slot / name));
        CHECK (otherSessionHolding (second, "track01") == original);
        stdfs::permissions (secondSlot, permissions);
       #endif

        // The other session can keep it on a larger drive, with a link of its own.
        stdfs::create_directories (root / "drive");
        stdfs::rename (slot / name, root / "drive" / name);
        duskstudio::test::linkFolder (root / "drive" / name, slot / name);
        CHECK (otherSessionHolding (second, "track01") == original);
        CHECK (otherSessionHolding (original, "track01").empty());

        // One that this session keeps there is still its own.
        stdfs::remove (secondSlot / name);
        stdfs::create_directories (root / "larger" / name);
        duskstudio::test::linkFolder (root / "larger" / name, secondSlot / name);
        CHECK (otherSessionHolding (second, "track01").empty());
        stdfs::remove (original / "session.json");
    }
}

// The first save puts a session.json of its own in the place of the link, and the two part.
TEST_CASE ("A session made of links to all there is of another does not own its LV2 state", "[session][lv2]")
{
    const duskstudio::test::TempDirectory temp ("dusk-saved-lv2-states-");
    const auto root = stdfs::canonical (temp.path());
    const auto original = root / "original";
    const auto second = root / "second";
    writeGeneration (original / "state" / "lv2" / "track01" / "cur", "the latest");
    writeSession (original / "backups" / "20261108-143005Z_session.json", "the latest");
    stdfs::create_directory (second);
    for (const char* folder : { "state", "backups" })
        duskstudio::test::linkFolder (original / folder, second / folder);
    CHECK (otherSessionHolding (second, "track01").empty());

    for (const char* name : { "session.json", "session.json.autosave" })
    {
        CAPTURE (name);
        writeSession (original / name, "the latest");
        stdfs::create_hard_link (original / name, second / name);
        CHECK (otherSessionHolding (second, "track01") == original);
        CHECK (otherSessionHolding (original, "track01").empty());
        stdfs::remove (original / name);
    }
}

TEST_CASE ("A linked LV2 state folder stays the session's own beside or below another session", "[session][lv2]")
{
    const duskstudio::test::TempDirectory temp ("dusk-saved-lv2-states-");
    const auto root = stdfs::canonical (temp.path());
    const auto session = root / "session";
    const auto drive = root / "drive";
    writeSession (session / "session.json", "the session's own");
    writeGeneration (drive / "state" / "lv2" / "track01" / "cur", "the session's own");

    SECTION ("with its backups kept there too")
    {
        writeSession (drive / "backups" / "20261108-143005Z_session.json", "the session's own");
        duskstudio::test::linkFolder (drive / "state", session / "state");
        CHECK (otherSessionHolding (session, "track01") == drive);
        duskstudio::test::linkFolder (drive / "backups", session / "backups");
        CHECK (otherSessionHolding (session, "track01").empty());
        writeSession (drive / "session.json", "another session's");
        CHECK (otherSessionHolding (session, "track01") == drive);
    }
    SECTION ("with a backups folder that cannot be read")
    {
        write (session / "backups", "not a folder");
        duskstudio::test::linkFolder (drive / "state", session / "state");
        CHECK (otherSessionHolding (session, "track01").empty());
        // What cannot be read can be another session's backups.
        write (drive / "backups", "not a folder");
        CHECK (otherSessionHolding (session, "track01") == drive);
    }
    SECTION ("in the state folder of another session, with no link of its own")
    {
        writeSession (drive / "session.json", "another session's");
        const auto inside = drive / "state" / "lv2" / "session";
        writeSession (inside / "session.json", "the session's own");
        CHECK (otherSessionHolding (inside, "track01").empty());
        duskstudio::test::linkFolder (inside, root / "the session by another name");
        CHECK (otherSessionHolding (root / "the session by another name", "track01").empty());
    }
    SECTION ("in a folder of its own at the top of a drive that has a session")
    {
        stdfs::rename (drive / "state", drive / "the session's state");
        duskstudio::test::linkFolder (drive / "the session's state", session / "state");
        writeSession (drive / "session.json", "another session's");
        writeGeneration (drive / "state" / "lv2" / "track01" / "cur", "another session's");
        CHECK (otherSessionHolding (session, "track01").empty());
    }
   #if ! defined(_WIN32)
    SECTION ("by a link that only passes another session's folder")
    {
        writeSession (root / "other" / "session.json", "another session's");
        writeGeneration (root / "other" / "state" / "lv2" / "track01" / "cur", "another session's");
        stdfs::create_directory_symlink ("../other/state/../../drive/state", session / "state");
        CHECK (otherSessionHolding (session, "track01").empty());
    }
    SECTION ("by links that lead round in a circle")
    {
        stdfs::create_directory_symlink ("../session/state/../state", session / "state");
        CHECK (otherSessionHolding (session, "track01").empty());
    }
   #endif
}
