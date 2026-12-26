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
    writeGeneration (track / "kept-1", "named by the backup");
    writeGeneration (track / "kept-2", "named by nothing");
    writeGeneration (track / "kept-3", "named by session.json");
    writeGeneration (aux / "kept-1", "named by the autosave");
    writeGeneration (aux / "kept-2", "named by nothing");
    writeSession (backup, "named by the backup");
    writeSession (session / "session.json", "named by session.json");
    writeSession (session / "session.json.autosave", "named by the autosave");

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
    stdfs::create_directories (session / "session.json.autosave");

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
    const auto otherSessionHolding = [] (const stdfs::path& session, const char* slotTag)
    {
        return duskstudio::lv2::statepaths::otherSessionHolding (session / "state" / "lv2" / slotTag);
    };
    const duskstudio::test::TempDirectory temp ("dusk-saved-lv2-states-");
    const auto original = temp.path() / "original";
    const auto second = temp.path() / "second";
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
        stdfs::create_directories (temp.path() / "larger");
        stdfs::rename (original / "state", temp.path() / "larger" / "state");
        duskstudio::test::linkFolder (temp.path() / "larger" / "state", original / "state");
        duskstudio::test::linkFolder (original / "state", second / "state");
    }
    SECTION ("the slot is a link to another slot")
    {
        stdfs::create_directories (second / "state" / "lv2");
        duskstudio::test::linkFolder (slot, second / "state" / "lv2" / "track02");
        // A shell completes the name of a folder with a slash behind it.
        duskstudio::test::linkFolder (slot / "", second / "state" / "lv2" / "track03");
        CHECK (otherSessionHolding (second, "track02").empty());
        writeSession (original / "session.json", "the latest");
        CHECK (stdfs::equivalent (otherSessionHolding (second, "track02"), original));
        CHECK (stdfs::equivalent (otherSessionHolding (second, "track03"), original));
        CHECK (otherSessionHolding (second, "track01").empty());
        return;
    }

    CHECK (otherSessionHolding (second, "track01").empty());
    writeSession (original / "session.json.autosave", "the latest");
    CHECK (stdfs::equivalent (otherSessionHolding (second, "track01"), original));

    CHECK (otherSessionHolding (original, "track01").empty());
    duskstudio::test::linkFolder (original, temp.path() / "the original by another name");
    CHECK (otherSessionHolding (temp.path() / "the original by another name", "track01").empty());
}
