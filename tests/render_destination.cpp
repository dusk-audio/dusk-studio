#include <catch2/catch_test_macros.hpp>

#include "TestFolderLink.h"
#include "TestTempDirectory.h"
#include "engine/RenderDestination.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <system_error>

using duskstudio::RenderDestination;

namespace
{
void write (const std::filesystem::path& file, const char* text)
{
    std::ofstream (file, std::ios::binary) << text;
}
} // namespace

TEST_CASE ("A render destination knows the file it was chosen over", "[bounce]")
{
    const duskstudio::test::TempDirectory folder ("dusk-render-destination-");
    const auto file = folder.path() / "master.wav";
    CHECK_FALSE (RenderDestination (file).replaces);

    write (file, "earlier");
    const RenderDestination chosen (file);
    REQUIRE (chosen.replaces);
    CHECK (chosen.file == file);
    CHECK (RenderDestination::existingAt (file) == chosen.replaces);

    SECTION ("another file put in its place is not that one")
    {
        write (file, "a longer one");
        CHECK (RenderDestination::existingAt (file) != chosen.replaces);
    }

    SECTION ("nor is it once it has been written again")
    {
        std::filesystem::last_write_time (file, chosen.replaces->modified + std::chrono::seconds (2));
        CHECK (RenderDestination::existingAt (file) != chosen.replaces);
    }

    SECTION ("nor is another as long and as old")
    {
        const auto other = folder.path() / "other.wav";
        write (other, "another");
        std::filesystem::last_write_time (other, chosen.replaces->modified);

        SECTION ("moved over it") {}
        SECTION ("moved to its name once it was deleted") { std::filesystem::remove (file); }
        std::filesystem::rename (other, file);

        const auto now = RenderDestination::existingAt (file);
        REQUIRE (now);
        CHECK (now->size == chosen.replaces->size);
        CHECK ((now->modified == chosen.replaces->modified));   // libc++ cannot print a file time
        CHECK (now != chosen.replaces);
    }

    SECTION ("nor is one made there once it was deleted, which can be given its number")
    {
        for (int attempt = 0; attempt < 20; ++attempt)
        {
            std::filesystem::remove (file);
            write (file, "another");
            std::filesystem::last_write_time (file, chosen.replaces->modified);
            const auto now = RenderDestination::existingAt (file);
            REQUIRE (now);
            CHECK ((now->modified == chosen.replaces->modified));
            CHECK (now != chosen.replaces);
        }
    }

    SECTION ("it still is while other files come and go")
    {
        for (const char* name : { "a.wav", "b.wav", "c.wav" })
        {
            write (folder.path() / name, "another");
            CHECK (RenderDestination::existingAt (file) == chosen.replaces);
            std::filesystem::remove (folder.path() / name);
        }
        CHECK (RenderDestination (file).replaces == chosen.replaces);
    }

    SECTION ("nor is a file as long and as old that a link there leads to")
    {
        const auto mix = folder.path() / "mixdown.wav";
        write (mix, "earlier");
        std::filesystem::last_write_time (mix, chosen.replaces->modified);
        std::filesystem::remove (file);
        std::error_code error;
        std::filesystem::create_symlink (mix, file, error);
        if (error) SKIP ("this account cannot make symbolic links");

        const auto now = RenderDestination::existingAt (file);
        REQUIRE (now);
        CHECK (now->size == chosen.replaces->size);
        CHECK (now != chosen.replaces);
        CHECK (now->location == std::filesystem::canonical (mix));
    }

    SECTION ("a folder, or a link that leads nowhere, is no file to replace")
    {
        const auto taken = folder.path() / "taken.wav";
        std::filesystem::create_directory (taken);
        CHECK_FALSE (RenderDestination (taken).replaces);

        const auto dangling = folder.path() / "dangling.wav";
        std::error_code error;
        std::filesystem::create_symlink (folder.path() / "gone.wav", dangling, error);
        CHECK_FALSE (RenderDestination (dangling).replaces);
    }
}

TEST_CASE ("Two spellings of a file are one name to a render, a hard link is another", "[bounce]")
{
    const duskstudio::test::TempDirectory folder ("dusk-render-names-");
    const auto audio = folder.path() / "audio";
    std::filesystem::create_directory (audio);
    const auto file = audio / "stem.wav";
    const auto other = audio / "other.wav";
    write (file, "stem");
    write (other, "stem");
    CHECK (RenderDestination::sameName (file, file));
    CHECK_FALSE (RenderDestination::sameName (file, other));

    // Where the filesystem ignores case, the other spelling opens the same file.
    std::error_code error;
    const auto upper = audio / "STEM.wav";
    CHECK (RenderDestination::sameName (file, upper) == std::filesystem::exists (upper, error));

    duskstudio::test::linkFolder (audio, folder.path() / "link");
    const auto throughLink = folder.path() / "link" / "stem.wav";
    CHECK (RenderDestination::sameName (file, throughLink));

    const auto linked = audio / "linked.wav";
    std::filesystem::create_hard_link (file, linked, error);
    REQUIRE_FALSE (error);
    CHECK_FALSE (RenderDestination::sameName (file, linked));
    CHECK_FALSE (RenderDestination::sameName (linked, throughLink));
    CHECK (RenderDestination::sameName (file, throughLink));
}
