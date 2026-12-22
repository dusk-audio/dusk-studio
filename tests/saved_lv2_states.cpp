#include <catch2/catch_test_macros.hpp>

#include "TestTempDirectory.h"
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
