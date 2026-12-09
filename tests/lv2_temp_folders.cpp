#include <catch2/catch_test_macros.hpp>

#include "TestTempDirectory.h"
#include "engine/JuceLv2TempFolders.h"
#include "foundation/Fs.h"

#include <filesystem>
#include <string>

namespace
{
namespace fs = std::filesystem;
namespace lv2temp = duskstudio::lv2temp;

fs::path specificationFolder (const fs::path& directory, const std::string& name)
{
    const auto folder = directory / name;
    fs::create_directories (folder / "core.lv2");
    fs::create_directories (folder / "atom.lv2");
    REQUIRE (dusk::fs::writeStringToFile (folder / "core.lv2" / "manifest.ttl", "@prefix lv2: <x> ."));
    REQUIRE (dusk::fs::writeStringToFile (folder / "core.lv2" / "lv2core.ttl", "@prefix lv2: <x> ."));
    REQUIRE (dusk::fs::writeStringToFile (folder / "atom.lv2" / "atom.meta.ttl", "@prefix lv2: <x> ."));
    return folder;
}

// What a killed owner leaves: a complete record that no process holds.
fs::path abandonedRecord (const fs::path& folder)
{
    const auto record = lv2temp::recordFor (folder);
    REQUIRE (dusk::fs::writeStringToFile (record, folder.filename().string()));
    return record;
}

bool present (const fs::path& path)
{
    std::error_code error;
    return fs::symlink_status (path, error).type() != fs::file_type::not_found;
}
} // namespace

TEST_CASE ("An LV2 temp folder goes only once the process that recorded it is gone",
           "[plugins][lv2][regression][issue-1023]")
{
    duskstudio::test::TempDirectory root ("dusk-lv2-temp-");
    const auto dead = specificationFolder (root.path(), "temp_1a2b3c4d");
    const auto deadRecord = abandonedRecord (dead);
    const auto live = specificationFolder (root.path(), "temp_5e6f");
    const auto foreign = specificationFolder (root.path(), "temp_7a8b");

    {
        lv2temp::OwnedFolder owner (live);
        REQUIRE (owner.owns());
        REQUIRE (present (lv2temp::recordFor (live)));

        lv2temp::sweep (root.path());
        CHECK_FALSE (present (dead));
        CHECK_FALSE (present (deadRecord));
        CHECK (present (live));
        CHECK (present (lv2temp::recordFor (live)));
        CHECK (present (foreign));
    }
    CHECK_FALSE (present (lv2temp::recordFor (live)));
    CHECK (present (live));

    lv2temp::sweep (root.path());
    CHECK (present (live));
    CHECK (present (foreign));
}

TEST_CASE ("A sweep removes a recorded folder only when it holds nothing but LV2 specifications",
           "[plugins][lv2][regression][issue-1023]")
{
    duskstudio::test::TempDirectory root ("dusk-lv2-temp-");

    SECTION ("a folder holding something else is kept and its record dropped")
    {
        const auto folder = specificationFolder (root.path(), "temp_c0ffee");
        REQUIRE (dusk::fs::writeStringToFile (folder / "notes.txt", "mine"));
        const auto record = abandonedRecord (folder);
        lv2temp::sweep (root.path());
        CHECK (present (folder / "notes.txt"));
        CHECK_FALSE (present (record));
    }
    SECTION ("a record still being written is left alone")
    {
        const auto folder = specificationFolder (root.path(), "temp_beef");
        const auto record = lv2temp::recordFor (folder);
        REQUIRE (dusk::fs::writeStringToFile (record, ""));
        lv2temp::sweep (root.path());
        CHECK (present (folder));
        CHECK (present (record));
    }
    SECTION ("a record naming another folder is left alone")
    {
        const auto folder = specificationFolder (root.path(), "temp_abc");
        const auto record = lv2temp::recordFor (folder);
        REQUIRE (dusk::fs::writeStringToFile (record, "temp_def"));
        lv2temp::sweep (root.path());
        CHECK (present (folder));
        CHECK (present (record));
    }
    SECTION ("a record whose folder is already gone is dropped")
    {
        const auto record = abandonedRecord (root.path() / "temp_9");
        lv2temp::sweep (root.path());
        CHECK_FALSE (present (record));
    }
    SECTION ("a name JUCE does not give is never a folder of its")
    {
        CHECK (lv2temp::isFolderName ("temp_0"));
        CHECK (lv2temp::isFolderName ("temp_ffffffff"));
        CHECK (lv2temp::isFolderName ("temp_1a2b_2"));
        CHECK_FALSE (lv2temp::isFolderName ("temp_"));
        CHECK_FALSE (lv2temp::isFolderName ("temp_XYZ"));
        CHECK_FALSE (lv2temp::isFolderName ("temp_1a2b.wav"));
        CHECK_FALSE (lv2temp::isFolderName ("dusk-child-1a2b"));
        const auto folder = specificationFolder (root.path(), "tmp_1a2b");
        const auto record = root.path() / "tmp_1a2b.dusk-owner";
        REQUIRE (dusk::fs::writeStringToFile (record, "tmp_1a2b"));
        lv2temp::sweep (root.path());
        CHECK (present (folder));
        CHECK (present (record));
    }
   #if ! defined(_WIN32)
    SECTION ("a recorded link to a folder is not followed")
    {
        const auto target = specificationFolder (root.path(), "temp_aaaa");
        const auto link = root.path() / "temp_bbbb";
        fs::create_directory_symlink (target, link);
        const auto record = abandonedRecord (link);
        lv2temp::sweep (root.path());
        CHECK (present (target / "core.lv2" / "manifest.ttl"));
        CHECK (present (link));
        CHECK_FALSE (present (record));
    }
   #endif
}

TEST_CASE ("Building the LV2 format records the folder only when it alone appeared",
           "[plugins][lv2][regression][issue-1023]")
{
    duskstudio::test::TempDirectory root ("dusk-lv2-temp-");

    SECTION ("one folder appeared")
    {
        auto owned = lv2temp::buildOwned (root.path(), [&] { specificationFolder (root.path(), "temp_11"); });
        CHECK (owned.owns());
        CHECK (present (lv2temp::recordFor (root.path() / "temp_11")));
    }
    SECTION ("two folders appeared")
    {
        auto owned = lv2temp::buildOwned (root.path(), [&]
        {
            specificationFolder (root.path(), "temp_22");
            specificationFolder (root.path(), "temp_33");
        });
        CHECK_FALSE (owned.owns());
        CHECK_FALSE (present (lv2temp::recordFor (root.path() / "temp_22")));
        CHECK_FALSE (present (lv2temp::recordFor (root.path() / "temp_33")));
    }
    SECTION ("none appeared")
    {
        specificationFolder (root.path(), "temp_44");
        auto owned = lv2temp::buildOwned (root.path(), [] {});
        CHECK_FALSE (owned.owns());
        CHECK_FALSE (present (lv2temp::recordFor (root.path() / "temp_44")));
    }
    SECTION ("a dead owner's folder goes before the build")
    {
        const auto dead = specificationFolder (root.path(), "temp_55");
        abandonedRecord (dead);
        auto owned = lv2temp::buildOwned (root.path(), [&] { specificationFolder (root.path(), "temp_66"); });
        CHECK (owned.owns());
        CHECK_FALSE (present (dead));
    }
}
