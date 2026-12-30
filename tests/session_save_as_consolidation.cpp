#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "TestFolderLink.h"
#include "engine/audiofile/FileReader.h"
#include "engine/audiofile/FileWriter.h"
#if DUSKSTUDIO_HAS_NATIVE_LV2
 #include "engine/hosting/InsertAdapter.h"
 #include "engine/lv2/Lv2Bundle.h"
 #include "engine/lv2/Lv2Instance.h"
#endif
#include "foundation/Fs.h"
#include "foundation/Text.h"
#include "session/Session.h"
#include "session/SessionSerializer.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#if defined (__linux__)
 #include <csignal>
 #include <sys/resource.h>
#endif

using namespace duskstudio;

namespace
{
juce::File makeTempDir (const char* tag)
{
    auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                  .getChildFile (juce::String (tag)
                                   + juce::String (juce::Random::getSystemRandom().nextInt()));
    dir.createDirectory();
    return dir;
}

juce::File makeFakeWav (const juce::File& at)
{
    at.getParentDirectory().createDirectory();
    at.replaceWithText ("fake-wav");
    return at;
}

std::filesystem::path pathOf (const juce::File& file)
{
    return std::filesystem::u8path (file.getFullPathName().toStdString());
}
} // namespace

// Save As must take the session's audio along: consolidateInto copies every
// session-owned file into the new directory and repoints the model, so the
// subsequent serialize emits relative paths. Before this existed, Save As
// wrote absolute paths into the OLD folder — deleting it lost all audio.
TEST_CASE ("consolidateInto copies session audio and repoints the model",
           "[session][serializer][consolidate]")
{
    const auto dirA = makeTempDir ("dusk-consolidate-a-");
    const auto dirB = makeTempDir ("dusk-consolidate-b-");
    const struct Cleanup
    {
        juce::File a, b;
        ~Cleanup() { a.deleteRecursively(); b.deleteRecursively(); }
    } cleanup { dirA, dirB };

    Session s;
    s.setSessionDirectory (dirA);

    const auto take1   = makeFakeWav (dirA.getChildFile ("audio/take1.wav"));
    const auto take0   = makeFakeWav (dirA.getChildFile ("audio/take0.wav"));
    const auto passB   = makeFakeWav (dirA.getChildFile ("audio/pass_b.wav"));
    const auto freeze  = makeFakeWav (dirA.getChildFile ("audio/freeze/freeze_track02.wav"));
    const auto mixdown = makeFakeWav (dirA.getChildFile ("mixdown.wav"));

    {
        AudioRegion r;
        r.file            = take1;
        r.lengthInSamples = 1000;
        AudioTake live;
        live.id              = s.allocateTakeId();
        live.file            = take1;
        live.lengthInSamples = 1000;
        r.takeId = live.id;
        AudioTake unplayed;
        unplayed.id              = s.allocateTakeId();
        unplayed.file            = passB;
        unplayed.lengthInSamples = 800;
        AudioTake older;
        older.id              = s.allocateTakeId();
        older.file            = take0;
        older.lengthInSamples = 500;
        s.track (0).takes = { live, unplayed, older };
        s.track (0).regions.push_back (r);

        s.track (1).frozen.store (true);
        s.track (1).frozenAudioPath        = freeze.getFullPathName();
        s.track (1).frozenRegion.file      = freeze;
        s.track (1).frozenRegion.lengthInSamples = 1000;

        s.mastering().sourceFile = mixdown;
    }

    const auto res = SessionSerializer::consolidateInto (s, dirB);
    REQUIRE (res.ok);
    REQUIRE (res.filesCopied == 5);
    REQUIRE (res.missingSources.empty());

    // Relative subpaths preserved, including audio/freeze/ and the root mixdown.
    REQUIRE (dirB.getChildFile ("audio/take1.wav").existsAsFile());
    REQUIRE (dirB.getChildFile ("audio/take0.wav").existsAsFile());
    REQUIRE (dirB.getChildFile ("audio/pass_b.wav").existsAsFile());
    REQUIRE (dirB.getChildFile ("audio/freeze/freeze_track02.wav").existsAsFile());
    REQUIRE (dirB.getChildFile ("mixdown.wav").existsAsFile());

    // Model repointed into dirB.
    REQUIRE (s.track (0).regions[0].file == dirB.getChildFile ("audio/take1.wav"));
    REQUIRE (s.track (0).takes[0].file == dirB.getChildFile ("audio/take1.wav"));
    REQUIRE (s.track (0).takes[1].file == dirB.getChildFile ("audio/pass_b.wav"));
    REQUIRE (s.track (0).takes[2].file == dirB.getChildFile ("audio/take0.wav"));
    REQUIRE (s.track (1).frozenAudioPath
                 == dirB.getChildFile ("audio/freeze/freeze_track02.wav").getFullPathName());
    REQUIRE (s.track (1).frozenRegion.file
                 == dirB.getChildFile ("audio/freeze/freeze_track02.wav"));
    REQUIRE (s.mastering().sourceFile == dirB.getChildFile ("mixdown.wav"));

    // The serialized session must not reference dirA anywhere, and a fresh
    // load from dirB must resolve every file.
    s.setSessionDirectory (dirB);
    const auto json = SessionSerializer::serialize (s);
    REQUIRE (! json.contains (dirA.getFullPathName()));

    const auto target = dirB.getChildFile ("session.json");
    REQUIRE (SessionSerializer::writeAtomic (target, json));
    Session loaded;
    loaded.setSessionDirectory (dirB);
    REQUIRE (SessionSerializer::load (loaded, target));
    REQUIRE (loaded.missingAudioFilesAfterLoad.empty());
    REQUIRE (loaded.track (0).regions[0].file == dirB.getChildFile ("audio/take1.wav"));
    REQUIRE (loaded.track (0).takes.size() == 3);
    REQUIRE (loaded.track (0).takes[1].file == dirB.getChildFile ("audio/pass_b.wav"));
    REQUIRE (loaded.track (0).takes[2].file == dirB.getChildFile ("audio/take0.wav"));
}

TEST_CASE ("consolidateInto pulls external files into audio/ with collision suffixes",
           "[session][serializer][consolidate]")
{
    const auto dirA = makeTempDir ("dusk-consolidate-a-");
    const auto dirB = makeTempDir ("dusk-consolidate-b-");
    const auto ext1Dir = makeTempDir ("dusk-consolidate-x1-");
    const auto ext2Dir = makeTempDir ("dusk-consolidate-x2-");
    const struct Cleanup
    {
        juce::File a, b, x1, x2;
        ~Cleanup()
        {
            a.deleteRecursively(); b.deleteRecursively();
            x1.deleteRecursively(); x2.deleteRecursively();
        }
    } cleanup { dirA, dirB, ext1Dir, ext2Dir };

    Session s;
    s.setSessionDirectory (dirA);

    const auto ext1  = makeFakeWav (ext1Dir.getChildFile ("loop.wav"));
    const auto ext2  = makeFakeWav (ext2Dir.getChildFile ("loop.wav"));
    // Session-local file with the same basename, planned AFTER the externals:
    // the flattened externals claim audio/loop.wav first, so the relative-path
    // branch must suffix too instead of double-mapping the name.
    const auto local = makeFakeWav (dirA.getChildFile ("audio/loop.wav"));
    {
        AudioRegion r1; r1.file = ext1;  r1.lengthInSamples = 100;
        AudioRegion r2; r2.file = ext2;  r2.lengthInSamples = 100;
        AudioRegion r3; r3.file = local; r3.lengthInSamples = 100;
        s.track (0).regions.push_back (r1);
        s.track (0).regions.push_back (r2);
        s.track (0).regions.push_back (r3);
    }

    const auto res = SessionSerializer::consolidateInto (s, dirB);
    REQUIRE (res.ok);
    REQUIRE (res.filesCopied == 3);

    REQUIRE (dirB.getChildFile ("audio/loop.wav").existsAsFile());
    REQUIRE (dirB.getChildFile ("audio/loop_2.wav").existsAsFile());
    REQUIRE (dirB.getChildFile ("audio/loop_3.wav").existsAsFile());
    auto& regs = s.track (0).regions;
    for (auto& r : regs)
        REQUIRE (r.file.isAChildOf (dirB));
    REQUIRE (regs[0].file != regs[1].file);
    REQUIRE (regs[0].file != regs[2].file);
    REQUIRE (regs[1].file != regs[2].file);
}

TEST_CASE ("consolidateInto edge cases", "[session][serializer][consolidate]")
{
    const auto dirA = makeTempDir ("dusk-consolidate-a-");
    const auto dirB = makeTempDir ("dusk-consolidate-b-");
    const auto extDir = makeTempDir ("dusk-consolidate-x-");
    const struct Cleanup
    {
        juce::File a, b, x;
        ~Cleanup()
        {
            a.deleteRecursively(); b.deleteRecursively(); x.deleteRecursively();
        }
    } cleanup { dirA, dirB, extDir };

    Session s;
    s.setSessionDirectory (dirA);
    const auto take = makeFakeWav (dirA.getChildFile ("audio/take.wav"));
    {
        AudioRegion r;
        r.file            = take;
        r.lengthInSamples = 100;
        s.track (0).regions.push_back (r);
    }

    SECTION ("same directory is a no-op")
    {
        const auto res = SessionSerializer::consolidateInto (s, dirA);
        REQUIRE (res.ok);
        REQUIRE (res.filesCopied == 0);
        REQUIRE (s.track (0).regions[0].file == take);
    }

    SECTION ("the same directory through a link is a no-op and deletes nothing")
    {
        std::error_code ec;
        const auto link = std::filesystem::u8path (dirB.getFullPathName().toStdString()) / "link-to-a";
        std::filesystem::create_directory_symlink (
            std::filesystem::u8path (dirA.getFullPathName().toStdString()), link, ec);
        if (ec)
            SKIP ("this filesystem cannot make a directory link");

        const auto res = SessionSerializer::consolidateInto (s, juce::File (link.u8string()));
        REQUIRE (res.ok);
        REQUIRE (res.filesCopied == 0);
        REQUIRE (take.existsAsFile());
        REQUIRE (take.loadFileAsString() == "fake-wav");
        REQUIRE (s.track (0).regions[0].file == take);
    }

    SECTION ("a file already in the destination is kept and the copy takes a suffix")
    {
        const auto theirs = dirB.getChildFile ("audio/take.wav");
        theirs.getParentDirectory().createDirectory();
        theirs.replaceWithText ("theirs");

        const auto res = SessionSerializer::consolidateInto (s, dirB);
        REQUIRE (res.ok);
        REQUIRE (theirs.loadFileAsString() == "theirs");
        REQUIRE (s.track (0).regions[0].file == dirB.getChildFile ("audio/take_2.wav"));
        REQUIRE (s.track (0).regions[0].file.loadFileAsString() == "fake-wav");
    }

    SECTION ("an existing plugin state folder in the destination refuses and is left alone")
    {
        makeFakeWav (dirA.getChildFile ("state/lv2/slot/blob.ttl"));
        const auto theirs = dirB.getChildFile ("state/lv2/other/blob.ttl");
        theirs.getParentDirectory().createDirectory();
        theirs.replaceWithText ("theirs");

        const auto res = SessionSerializer::consolidateInto (s, dirB);
        REQUIRE_FALSE (res.ok);
        REQUIRE (theirs.loadFileAsString() == "theirs");
        REQUIRE_FALSE (dirB.getChildFile ("state/lv2/slot/blob.ttl").exists());
        REQUIRE_FALSE (dirB.getChildFile ("audio/take.wav").exists());
        REQUIRE (s.track (0).regions[0].file == take);
    }

    SECTION ("a plugin state folder and MIDI files the session does not own stay behind")
    {
        makeFakeWav (dirA.getChildFile ("state/lv2/slot/blob.ttl"));

        makeFakeWav (dirA.getChildFile ("midi/takes/20261108-143005Z_track01_Keys.mid"));

        const auto res = SessionSerializer::consolidateInto (s, dirB, /*ownsOldFolder*/ false);
        REQUIRE (res.ok);
        REQUIRE_FALSE (dirB.getChildFile ("state").exists());
        REQUIRE (dirA.getChildFile ("state/lv2/slot/blob.ttl").existsAsFile());
        REQUIRE_FALSE (dirB.getChildFile ("midi").exists());
        REQUIRE (res.copiedMidiFiles.empty());
        REQUIRE (dirA.getChildFile ("midi/takes/20261108-143005Z_track01_Keys.mid").existsAsFile());
        REQUIRE (s.track (0).regions[0].file == dirB.getChildFile ("audio/take.wav"));
    }

    SECTION ("linked state payloads and empty state directories survive the copy")
    {
        namespace fs = std::filesystem;
        const auto slot = fs::path ("state/lv2/track01");
        const auto source = pathOf (dirA) / slot;
        const auto output = pathOf (dirB) / slot;
        REQUIRE (fs::create_directories (source / "cur"));
        REQUIRE (fs::create_directory (source / "copy"));
        REQUIRE (fs::create_directory (source / "link"));
        REQUIRE (dusk::fs::writeStringToFile (source / "copy/bank.bin", "owned state"));
        std::error_code ec;
        fs::create_symlink ("../copy/bank.bin", source / "cur/bank.bin", ec);
        if (ec)
            SKIP ("this filesystem cannot make a symbolic link");

        const auto res = SessionSerializer::consolidateInto (s, dirB);
        REQUIRE (res.ok);
        REQUIRE (fs::remove_all (pathOf (dirA) / "state") > 0);
        CHECK (dusk::fs::loadFileAsString (output / "cur/bank.bin") == "owned state");
        CHECK (fs::read_symlink (output / "cur/bank.bin") == "../copy/bank.bin");
        CHECK (fs::is_empty (output / "link"));
    }

    SECTION ("state files of the user's own stay links, a folder and a file that is gone too")
    {
        namespace fs = std::filesystem;
        const auto slot = fs::path ("state/lv2/track01");
        const auto source = pathOf (dirA) / slot;
        const auto output = pathOf (dirB) / slot;
        const auto library = pathOf (extDir) / "library";
        const auto unplugged = pathOf (extDir) / "unplugged/hall.wav";
        REQUIRE (fs::create_directories (source / "prev"));
        REQUIRE (fs::create_directory (source / "link"));
        REQUIRE (fs::create_directory (library));
        REQUIRE (dusk::fs::writeStringToFile (library / "kick.wav", "kick"));
        std::error_code ec;
        fs::create_directory_symlink (library, source / "link/library", ec);
        if (ec)
            SKIP ("this filesystem cannot make a symbolic link");
        fs::create_directory_symlink ("../link/library", source / "prev/library");
        fs::create_symlink (unplugged, source / "link/hall.wav");
        fs::create_symlink ("../link/hall.wav", source / "prev/hall.wav");

        const auto res = SessionSerializer::consolidateInto (s, dirB);
        INFO (res.errorMessage);
        REQUIRE (res.ok);
        CHECK (fs::read_symlink (output / "link/library") == library);
        CHECK (fs::read_symlink (output / "link/hall.wav") == unplugged);
        CHECK (fs::read_symlink (output / "prev/hall.wav") == "../link/hall.wav");
        CHECK (dusk::fs::loadFileAsString (output / "prev/library/kick.wav") == "kick");
    }

    SECTION ("generated links to owned state survive removal of the source session state")
    {
        namespace fs = std::filesystem;
        const auto slot = fs::path ("state/lv2/track01");
        const auto sourceState = pathOf (dirA) / "state";
        const auto owned = pathOf (dirA) / slot / "copy/bank.bin";
        const auto external = pathOf (extDir) / "samples/external.bin";
        const auto bank = external.parent_path() / "bank";
        REQUIRE (fs::create_directories (owned.parent_path()));
        REQUIRE (fs::create_directories (bank));
        REQUIRE (dusk::fs::writeStringToFile (owned, "owned state"));
        REQUIRE (dusk::fs::writeStringToFile (external, "external sample"));
        auto res = SessionSerializer::consolidateInto (
            s, dirB, true, {}, {}, SessionSerializer::PluginStatePublication::Deferred);
        REQUIRE (res.ok);
        const auto stage = res.pluginStateStagingRoot();
        REQUIRE_FALSE (stage.empty());
        const auto current = stage / slot / "cur";
        REQUIRE (fs::create_directory (current));
        const auto alias = pathOf (extDir) / "session-alias";
        std::error_code ec;
        fs::create_directory_symlink (pathOf (dirA), alias, ec);
        if (ec)
            SKIP ("this filesystem cannot make a symbolic link");
        fs::create_symlink (alias / slot / "copy/bank.bin", current / "source-bank.bin", ec);
        if (ec)
            SKIP ("this filesystem cannot make a symbolic link");
        fs::create_symlink (external, current / "external.bin");
        fs::create_symlink ("../copy/bank.bin", current / "relative-bank.bin");
        const auto bankAlias = pathOf (extDir) / "bank-alias";
        fs::create_directory_symlink (bank, bankAlias);
        fs::create_symlink (bankAlias / ".." / external.filename(), current / "external-via-alias.bin");
        const bool resolvesThroughAlias = fs::equivalent (current / "external-via-alias.bin", external, ec);

        REQUIRE (SessionSerializer::publishPluginState (res));
        REQUIRE (fs::remove_all (sourceState) > 0);
        CHECK_FALSE (fs::exists (stage));
        const auto published = pathOf (dirB) / slot / "cur";
        CHECK (fs::is_regular_file (fs::symlink_status (published / "source-bank.bin")));
        CHECK (dusk::fs::loadFileAsString (published / "source-bank.bin") == "owned state");
        CHECK (dusk::fs::loadFileAsString (published / "relative-bank.bin") == "owned state");
        CHECK (fs::read_symlink (published / "external.bin") == external);
        CHECK (dusk::fs::loadFileAsString (published / "external.bin") == "external sample");
        if (resolvesThroughAlias)
            CHECK (dusk::fs::loadFileAsString (published / "external-via-alias.bin") == "external sample");
    }

    SECTION ("external mastering source stays absolute and is not copied")
    {
        const auto extMix = makeFakeWav (extDir.getChildFile ("master-source.wav"));
        s.mastering().sourceFile = extMix;

        const auto res = SessionSerializer::consolidateInto (s, dirB);
        REQUIRE (res.ok);
        REQUIRE (s.mastering().sourceFile == extMix);
        REQUIRE (! dirB.getChildFile ("audio/master-source.wav").existsAsFile());
    }

    SECTION ("missing source is skipped and reported, ref kept")
    {
        AudioRegion gone;
        gone.file            = dirA.getChildFile ("audio/deleted.wav");
        gone.lengthInSamples = 100;
        s.track (1).regions.push_back (gone);

        const auto res = SessionSerializer::consolidateInto (s, dirB);
        REQUIRE (res.ok);
        REQUIRE (res.filesCopied == 1);
        REQUIRE (res.missingSources.size() == 1);
        REQUIRE (s.track (1).regions[0].file == dirA.getChildFile ("audio/deleted.wav"));
    }

    SECTION ("copy failure leaves the model untouched")
    {
        // A plain file where the copy must create the audio/ subdir makes
        // createDirectory fail on every platform. A read-only flag on the dir
        // can't gate this portably — Windows ignores it for content creation.
        REQUIRE (dirB.getChildFile ("audio").create().wasOk());

        const auto res = SessionSerializer::consolidateInto (s, dirB);
        REQUIRE (! res.ok);
        REQUIRE_FALSE (res.errorMessage.empty());
        REQUIRE (s.track (0).regions[0].file == take);
    }
}

namespace
{
std::vector<std::string> listing (const juce::File& dir)
{
    namespace fs = std::filesystem;
    const auto root = fs::u8path (dir.getFullPathName().toStdString());
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::recursive_directory_iterator it (root, ec), end; ! ec && it != end; it.increment (ec))
        names.push_back (it->path().lexically_relative (root).generic_string());
    std::sort (names.begin(), names.end());
    return names;
}
} // namespace

// A Save As that fails after consolidation (the notepad or session.json write)
// must leave the session exactly where it was: the Save failed alert says so.
TEST_CASE ("revertConsolidation restores every path and removes what the Save As made",
           "[session][serializer][consolidate]")
{
    const auto dirA   = makeTempDir ("dusk-revert-a-");
    const auto parent = makeTempDir ("dusk-revert-b-");
    const auto extDir = makeTempDir ("dusk-revert-x-");
    const struct Cleanup
    {
        juce::File a, b, x;
        ~Cleanup() { a.deleteRecursively(); b.deleteRecursively(); x.deleteRecursively(); }
    } cleanup { dirA, parent, extDir };

    Session s;
    s.setSessionDirectory (dirA);
    const auto take1   = makeFakeWav (dirA.getChildFile ("audio/take1.wav"));
    const auto take0   = makeFakeWav (dirA.getChildFile ("audio/take0.wav"));
    const auto freeze  = makeFakeWav (dirA.getChildFile ("audio/freeze/freeze_track02.wav"));
    const auto mixdown = makeFakeWav (dirA.getChildFile ("mixdown.wav"));
    const auto ext     = makeFakeWav (extDir.getChildFile ("loop.wav"));
    const auto gone    = dirA.getChildFile ("audio/deleted.wav");
    makeFakeWav (dirA.getChildFile ("state/lv2/track01/cur/bank.bin"));
    {
        AudioRegion r;
        r.file = take1;
        r.lengthInSamples = 1000;
        AudioTake earlier;
        earlier.id = s.allocateTakeId();
        earlier.file = take0;
        earlier.lengthInSamples = 500;
        s.track (0).takes.push_back (earlier);
        s.track (0).regions.push_back (r);
        AudioRegion e;
        e.file = ext;
        e.lengthInSamples = 100;
        s.track (0).regions.push_back (e);
        AudioRegion m;
        m.file = gone;
        m.lengthInSamples = 100;
        s.track (2).regions.push_back (m);
        s.track (1).frozen.store (true);
        s.track (1).frozenAudioPath = freeze.getFullPathName();
        s.track (1).frozenRegion.file = freeze;
        s.track (1).frozenRegion.lengthInSamples = 1000;
        s.mastering().sourceFile = mixdown;
    }
    const auto listingA = listing (dirA);

    const auto failedSaveAs = [&s, dirA] (const juce::File& dirB,
                                         const std::filesystem::path& concurrentFile = {},
                                         bool blockNotes = false)
    {
        auto res = SessionSerializer::consolidateInto (
            s, dirB, true, {}, {}, SessionSerializer::PluginStatePublication::Deferred);
        REQUIRE (res.ok);
        REQUIRE (res.filesCopied == 5);
        REQUIRE (s.track (0).regions[0].file.isAChildOf (dirB));
        const auto notes = pathOf (dirB) / "notepad.md";
        const auto temporary = pathOf (dirB) / "notepad.md.tmp";
        if (concurrentFile == temporary)
            REQUIRE (dusk::fs::writeStringToFile (temporary, "other state"));
        if (blockNotes)
        {
            REQUIRE (std::filesystem::create_directory (notes));
            REQUIRE (dusk::fs::writeStringToFile (notes / "keep", "blocked"));
        }
        const bool savedNotes = SessionSerializer::saveNotepad (dirB, "notes", &res.notepadFile);
        if (blockNotes)
        {
            REQUIRE_FALSE (savedNotes);
            REQUIRE_FALSE (std::filesystem::exists (temporary));
            REQUIRE (std::filesystem::remove (notes / "keep"));
            REQUIRE (std::filesystem::remove (notes));
        }
        else if (concurrentFile == temporary)
        {
            REQUIRE_FALSE (savedNotes);
            REQUIRE_FALSE (std::filesystem::exists (notes));
        }
        else
        {
            REQUIRE (savedNotes);
            s.setSessionDirectory (dirB);
            const auto generated = res.pluginStateStagingRoot() / "state/lv2/track01/cur/state.ttl";
            REQUIRE (dusk::fs::writeStringToFile (generated, "generated state"));
            REQUIRE (SessionSerializer::publishPluginState (res));
        }
        if (! concurrentFile.empty() && concurrentFile != temporary)
        {
            const auto replacement = pathOf (dirB) / "replacement";
            REQUIRE (dusk::fs::writeStringToFile (replacement, "other state"));
            std::filesystem::rename (replacement, concurrentFile);
        }

        SessionSerializer::revertConsolidation (s, res);
        s.setSessionDirectory (dirA);
    };
    const auto restored = [&]
    {
        CHECK (s.getSessionDirectory() == dirA);
        CHECK (s.track (0).regions[0].file == take1);
        CHECK (s.track (0).takes[0].file == take0);
        CHECK (s.track (0).regions[1].file == ext);
        CHECK (s.track (2).regions[0].file == gone);
        CHECK (s.track (1).frozenAudioPath == freeze.getFullPathName());
        CHECK (s.track (1).frozenRegion.file == freeze);
        CHECK (s.mastering().sourceFile == mixdown);
        CHECK (listing (dirA) == listingA);
    };

    SECTION ("into a folder that did not exist, which is removed")
    {
        const auto dirB = parent.getChildFile ("New Session");
        SECTION ("after publishing the notes") { failedSaveAs (dirB); }
        SECTION ("after writing only the temporary notes") { failedSaveAs (dirB, {}, true); }
        restored();
        CHECK_FALSE (dirB.exists());
    }

    SECTION ("into a folder of someone else's files, which are all that is left")
    {
        const auto dirB = parent.getChildFile ("Shared");
        dirB.getChildFile ("audio").createDirectory();
        dirB.getChildFile ("audio/take1.wav").replaceWithText ("theirs");
        dirB.getChildFile ("readme.txt").replaceWithText ("theirs");
        const auto occupied = pathOf (dirB) / "notepad.md.0";
        REQUIRE (std::filesystem::create_directory (occupied));
        REQUIRE (dusk::fs::writeStringToFile (occupied / "p", "another writer"));
        const auto listingB = listing (dirB);
        failedSaveAs (dirB);
        restored();
        CHECK (listing (dirB) == listingB);
        CHECK (dusk::fs::loadFileAsString (occupied / "p") == "another writer");
        CHECK (dirB.getChildFile ("audio/take1.wav").loadFileAsString() == "theirs");
    }

    SECTION ("leaves a file claimed by another writer after publication")
    {
        const auto dirB = parent.getChildFile ("Concurrent");
        const auto output = pathOf (dirB);
        for (const char* name : { "state/concurrent.bin", "notepad.md", "notepad.md.tmp", "session.json.tmp" })
        {
            DYNAMIC_SECTION (name)
            {
                const auto concurrentFile = output / name;
                if (concurrentFile.filename() == "concurrent.bin")
                {
                    const auto actual = output.parent_path() / "Actual";
                    REQUIRE (std::filesystem::create_directory (actual));
                    duskstudio::test::linkFolder (actual, output);
                }
                failedSaveAs (dirB, concurrentFile);
                restored();
                CHECK (dusk::fs::loadFileAsString (concurrentFile) == "other state");
                CHECK_FALSE (std::filesystem::exists (output / "audio"));
                CHECK_FALSE (std::filesystem::exists (output / "state/lv2"));
            }
        }
    }

    SECTION ("rolls back only the generated state this save owns")
    {
        namespace fs = std::filesystem;
        const auto dirB = parent.getChildFile ("Generated State");
        const auto relative = fs::path ("state/lv2/track01/cur/bank.bin");
        const auto published = pathOf (dirB) / relative;
        auto res = SessionSerializer::consolidateInto (
            s, dirB, false, {}, {}, SessionSerializer::PluginStatePublication::Deferred);
        REQUIRE (res.ok);
        const auto stage = res.pluginStateStagingRoot();
        REQUIRE_FALSE (stage.empty());
        REQUIRE (fs::create_directories ((stage / relative).parent_path()));
        REQUIRE (dusk::fs::writeStringToFile (stage / relative, "generated state"));
        REQUIRE_FALSE (fs::exists (published));

        SECTION ("preserves a file added after publication")
        {
            REQUIRE (SessionSerializer::publishPluginState (res));
            REQUIRE (dusk::fs::loadFileAsString (published) == "generated state");
            const auto concurrent = published.parent_path() / "concurrent.bin";
            REQUIRE (dusk::fs::writeStringToFile (concurrent, "other state"));
            SessionSerializer::revertConsolidation (s, res);
            CHECK (dusk::fs::loadFileAsString (concurrent) == "other state");
            CHECK_FALSE (fs::exists (published));
        }

        SECTION ("preserves the name claimed before publication")
        {
            REQUIRE (fs::create_directories (published.parent_path()));
            REQUIRE (dusk::fs::writeStringToFile (published, "other state"));
            CHECK_FALSE (SessionSerializer::publishPluginState (res));
            SessionSerializer::revertConsolidation (s, res);
            CHECK (dusk::fs::loadFileAsString (published) == "other state");
        }

        SECTION ("preserves a different file published under the same name")
        {
            REQUIRE (SessionSerializer::publishPluginState (res));
            const auto replacement = published.parent_path() / "replacement.bin";
            REQUIRE (dusk::fs::writeStringToFile (replacement, "other state"));
            fs::rename (replacement, published);
            SessionSerializer::revertConsolidation (s, res);
            CHECK (dusk::fs::loadFileAsString (published) == "other state");
        }

        SECTION ("leaves another session alone if the destination parent becomes a link")
        {
            REQUIRE (SessionSerializer::publishPluginState (res));
            const auto output = pathOf (dirB);
            fs::rename (output / "state", output / "moved-state");
            std::error_code ec;
            fs::create_directory_symlink (pathOf (dirA) / "state", output / "state", ec);
            if (ec)
                SKIP ("this filesystem cannot make a symbolic link");
            SessionSerializer::revertConsolidation (s, res);
            CHECK (dusk::fs::loadFileAsString (pathOf (dirA) / relative) == "fake-wav");
        }

        CHECK_FALSE (fs::exists (stage));
        restored();
    }

    SECTION ("restores the track and aux LV2 references after a failed save")
    {
        const auto dirB = parent.getChildFile ("State References");
        auto& track = s.track (0);
        auto& aux = s.auxLane (0);
        track.nativeLv2Path = "previous-track.lv2";
        track.nativeLv2PluginId = "urn:duskstudio:test:previous-track";
        track.nativeLv2StateBase64 = "previous track state";
        aux.nativeLv2PluginId[0] = "urn:duskstudio:test:previous-aux";
        aux.nativeLv2StateBase64[0] = "previous aux state";
        auto res = SessionSerializer::consolidateInto (
            s, dirB, true, {}, {}, SessionSerializer::PluginStatePublication::Deferred);
        REQUIRE (res.ok);
        REQUIRE (SessionSerializer::publishPluginState (res));
        track.nativeLv2Path = "new-track.lv2";
        track.nativeLv2PluginId = "urn:duskstudio:test:new-track";
        track.nativeLv2StateBase64 = "new track state";
        aux.nativeLv2Path[0] = "new-aux.lv2";
        aux.nativeLv2PluginId[0] = "urn:duskstudio:test:new-aux";
        aux.nativeLv2StateBase64[0] = "new aux state";

        SessionSerializer::revertConsolidation (s, res);
        CHECK (track.nativeLv2Path == "previous-track.lv2");
        CHECK (track.nativeLv2PluginId == "urn:duskstudio:test:previous-track");
        CHECK (track.nativeLv2StateBase64 == "previous track state");
        CHECK (aux.nativeLv2Path[0].empty());
        CHECK (aux.nativeLv2PluginId[0] == "urn:duskstudio:test:previous-aux");
        CHECK (aux.nativeLv2StateBase64[0] == "previous aux state");
        restored();
        CHECK_FALSE (dirB.exists());
    }

   #if DUSKSTUDIO_HAS_NATIVE_LV2
    SECTION ("reopens a file-backed LV2 state after moving it out of staging")
    {
        const auto dirB = parent.getChildFile ("Relocated State");
        const auto slot = std::filesystem::path ("state/lv2/track01");
        auto res = SessionSerializer::consolidateInto (
            s, dirB, false, {}, {}, SessionSerializer::PluginStatePublication::Deferred);
        REQUIRE (res.ok);
        const auto stage = res.pluginStateStagingRoot();
        REQUIRE_FALSE (stage.empty());
        lv2::Lv2Bundle bundle;
        std::string error;
        REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));
        static constexpr const char* plugin = "urn:duskstudio:test:file-state";
        lv2::Lv2Instance original;
        original.setStateDirectory (stage / slot);
        REQUIRE (original.create (bundle, plugin, error));
        REQUIRE (original.activate (48000.0, 32, error));
        std::vector<std::uint8_t> state;
        REQUIRE (original.saveState (state));
        original.deactivate();
        REQUIRE (SessionSerializer::publishPluginState (res));
        CHECK_FALSE (std::filesystem::exists (stage));

        lv2::Lv2Instance relocated;
        const auto directory = pathOf (dirB) / slot;
        REQUIRE (dusk::fs::loadFileAsString (directory / "cur/state.ttl")
                 == std::string (state.begin(), state.end()));
        relocated.setStateDirectory (directory);
        REQUIRE (relocated.create (bundle, plugin, error));
        REQUIRE (relocated.activate (48000.0, 32, error));
        REQUIRE (relocated.loadState (state));
        CHECK (dusk::fs::loadFileAsString (directory / "cur/payload.txt") == "dusk-lv2-file-state-v1");

        static constexpr int frames = 32;
        hosting::InsertAdapter adapter;
        adapter.prepare (relocated.portLayout(), frames);
        std::vector<float> left (frames, 0.25f), right (frames, -0.5f);
        adapter.process (relocated, left.data(), right.data(), frames);
        CHECK_THAT (left.front(), Catch::Matchers::WithinAbs (0.25f, 1.0e-7f));
        CHECK_THAT (right.front(), Catch::Matchers::WithinAbs (-0.5f, 1.0e-7f));
    }

    SECTION ("the LV2 state of every earlier save goes along, also one that lost its file")
    {
        const auto dirB = parent.getChildFile ("Earlier States");
        const auto slot = std::filesystem::path ("state/lv2/track02");
        const auto directory = pathOf (dirA) / slot;
        lv2::Lv2Bundle bundle;
        std::string error;
        REQUIRE (bundle.load (DUSKSTUDIO_FILE_STATE_LV2_FIXTURE_PATH, error));
        const auto start = [&] (lv2::Lv2Instance& instance, const std::filesystem::path& stateDirectory)
        {
            instance.setStateDirectory (stateDirectory);
            REQUIRE (instance.create (bundle, "urn:duskstudio:test:file-state", error));
            REQUIRE (instance.activate (48000.0, 32, error));
            REQUIRE (instance.paramCount() > 0);
            REQUIRE (instance.paramInfo (0)->name == "Gain");
        };

        std::array<std::vector<std::uint8_t>, 4> saves;
        {
            lv2::Lv2Instance original;
            start (original, directory);
            for (std::size_t i = 0; i + 1 < saves.size(); ++i)
            {
                original.setParamValue (original.paramInfo (0)->id, 0.25 * (double) i);
                REQUIRE (original.saveState (saves[i]));
            }
            original.deactivate();
        }
        {
            // Restored first, the plug-in's file is one of the session's own
            // that the new generation links to.
            lv2::Lv2Instance reopened;
            start (reopened, directory);
            REQUIRE (reopened.loadState (saves[2]));
            reopened.setParamValue (reopened.paramInfo (0)->id, 1.0);
            REQUIRE (reopened.saveState (saves[3]));
            reopened.deactivate();
        }
        REQUIRE (std::filesystem::is_symlink (directory / "cur/payload.txt"));
        REQUIRE (std::filesystem::remove (std::filesystem::canonical (directory / "cur/payload.txt")));

        const auto res = SessionSerializer::consolidateInto (s, dirB);
        INFO (res.errorMessage);
        REQUIRE (res.ok);
        REQUIRE (std::filesystem::remove_all (directory) > 0);
        for (std::size_t i = 0; i < saves.size(); ++i)
        {
            INFO ("save " << i);
            lv2::Lv2Instance relocated;
            start (relocated, pathOf (dirB) / slot);
            REQUIRE (relocated.loadState (saves[i]));
            // The save it was restored from has its file in the store since then too.
            CHECK (relocated.missingStateFiles().size() == (i >= 2 ? 1u : 0u));
        }
    }
   #endif
}

// A reversed region remembers the render it plays and the file it reversed. Save As
// takes both along and repoints both, so reversing the region again in the new
// folder still finds its source rather than rendering the render in reverse.
TEST_CASE ("consolidateInto carries what a reversed region reversed",
           "[session][serializer][consolidate][reverse]")
{
    const auto dirA = makeTempDir ("dusk-consolidate-rev-a-");
    const auto dirB = makeTempDir ("dusk-consolidate-rev-b-");
    const struct Cleanup
    {
        juce::File a, b;
        ~Cleanup() { a.deleteRecursively(); b.deleteRecursively(); }
    } cleanup { dirA, dirB };

    Session s;
    s.setSessionDirectory (dirA);
    const auto source = makeFakeWav (dirA.getChildFile ("audio/imported.wav"));
    const auto render = makeFakeWav (dirA.getChildFile ("takes/imported-reversed.wav"));
    AudioRegion r;
    r.file = render;
    r.lengthInSamples = 1000;
    r.reversedFrom = AudioRegion::ReverseSource { render, source, 0, 1000, 0 };
    s.track (0).regions.push_back (r);

    const auto res = SessionSerializer::consolidateInto (s, dirB);
    REQUIRE (res.ok);
    CHECK (res.filesCopied == 2);
    const auto& moved = s.track (0).regions[0];
    REQUIRE (moved.reversedFrom.has_value());
    CHECK (moved.file == dirB.getChildFile ("takes/imported-reversed.wav"));
    CHECK (moved.reversedFrom->render == moved.file);
    CHECK (moved.reversedFrom->file == dirB.getChildFile ("audio/imported.wav"));
    CHECK (dirB.getChildFile ("audio/imported.wav").existsAsFile());
    CHECK (forwardOfReversed (moved).has_value());

    SessionSerializer::revertConsolidation (s, res);
    CHECK (s.track (0).regions[0].reversedFrom->file == source);
    CHECK (s.track (0).regions[0].reversedFrom->render == render);
}

namespace
{
std::vector<std::filesystem::path> sourcesOf (const SessionSerializer::ConsolidationResult& res)
{
    std::vector<std::filesystem::path> sources;
    for (const auto& file : res.copiedMidiFiles)
        sources.push_back (file.source);
    return sources;
}
} // namespace

// A session's MIDI recovery files are its own, like its plug-in state, so Save
// As takes midi/ along when the session owns the folder it leaves.
TEST_CASE ("consolidateInto carries the midi folder of a session that owns its old folder",
           "[session][serializer][consolidate][midi]")
{
    namespace fs = std::filesystem;
    const auto dirA   = makeTempDir ("dusk-consolidate-midi-a-");
    const auto parent = makeTempDir ("dusk-consolidate-midi-b-");
    const struct Cleanup
    {
        juce::File a, b;
        ~Cleanup() { a.deleteRecursively(); b.deleteRecursively(); }
    } cleanup { dirA, parent };

    Session s;
    s.setSessionDirectory (dirA);
    const auto take = makeFakeWav (dirA.getChildFile ("audio/take.wav"));
    {
        AudioRegion r;
        r.file = take;
        r.lengthInSamples = 100;
        s.track (0).regions.push_back (r);
    }
    const std::vector<std::string> midiFiles {
        "midi/takes/20261108-143005Z_track01_Keys.mid",
        "midi/takes/20261108-143005Z_track01_Keys_002.mid",
        "midi/tracks/20261108-143010Z_track01_Keys.mid",
        "midi/tracks/20261108-143010Z_track01_Keys.takes.mid",
        "midi/kept by hand/riff.mid",
    };
    for (const auto& name : midiFiles)
    {
        const auto file = dirA.getChildFile (name);
        file.getParentDirectory().createDirectory();
        file.replaceWithText (name);
    }
    const auto listingA = listing (dirA);

    SECTION ("every regular file is copied to the same place, and the copies and their sources are reported")
    {
        const auto dirB = parent.getChildFile ("New Session");
        const auto res = SessionSerializer::consolidateInto (s, dirB);
        REQUIRE (res.ok);
        CHECK (res.filesCopied == 6);
        std::vector<fs::path> sources, copies;
        for (const auto& name : midiFiles)
        {
            CAPTURE (name);
            CHECK (dirB.getChildFile (name).loadFileAsString() == juce::String (name));
            sources.push_back (pathOf (dirA.getChildFile (name)));
            copies.push_back (pathOf (dirB.getChildFile (name)));
        }
        auto reported = sourcesOf (res);
        std::sort (reported.begin(), reported.end());
        std::sort (sources.begin(), sources.end());
        CHECK (reported == sources);
        for (const auto& [source, copy] : res.copiedMidiFiles)
            CHECK (copy == pathOf (dirB) / source.lexically_relative (pathOf (dirA)));
        for (const auto& copy : copies)
            CHECK (res.copiedFiles.count (copy) == 1);
        CHECK (listing (dirA) == listingA);

        SECTION ("and a failed save takes them all back")
        {
            SessionSerializer::revertConsolidation (s, res);
            CHECK_FALSE (dirB.exists());
            CHECK (listing (dirA) == listingA);
        }

        SECTION ("and a first save then removes exactly those sources and the folders they leave empty")
        {
            dirA.getChildFile ("midi/tracks/notes.txt").replaceWithText ("not a copy");
            SessionSerializer::removeCopiedMidiSources (res, pathOf (dirA));
            CHECK (listing (dirA) == std::vector<std::string> {
                "audio", "audio/take.wav", "midi", "midi/kept by hand", "midi/tracks", "midi/tracks/notes.txt" });

            dirA.getChildFile ("midi/tracks/notes.txt").deleteFile();
            dirA.getChildFile ("midi/kept by hand").deleteRecursively();
            SessionSerializer::removeCopiedMidiSources (res, pathOf (dirA));
            CHECK (listing (dirA) == std::vector<std::string> { "audio", "audio/take.wav" });
        }

        SECTION ("a first save keeps the original when its copy changes")
        {
            const auto copy = copies.front();
            SECTION ("a different file has taken the same name")
            {
                const auto replacement = copy.parent_path() / "another.mid";
                REQUIRE (dusk::fs::writeStringToFile (replacement, "other MIDI"));
                fs::rename (replacement, copy);
            }
            SECTION ("the same file has different contents")
            {
                REQUIRE (dusk::fs::writeStringToFile (copy, "other MIDI"));
            }
            SessionSerializer::removeCopiedMidiSources (res, pathOf (dirA));
            CHECK (dusk::fs::loadFileAsString (pathOf (dirA) / midiFiles.front()) == midiFiles.front());
            CHECK (dusk::fs::loadFileAsString (copy) == "other MIDI");
        }

        SECTION ("and a first save keeps a source whose copy cannot reach the disk")
        {
            dirB.getChildFile (midiFiles[1]).deleteFile();
            SessionSerializer::removeCopiedMidiSources (res, pathOf (dirA));
            CHECK (listing (dirA) == std::vector<std::string> {
                "audio", "audio/take.wav", "midi", "midi/kept by hand", "midi/takes",
                "midi/takes/20261108-143005Z_track01_Keys_002.mid" });
            CHECK (dirA.getChildFile (midiFiles[1]).loadFileAsString() == juce::String (midiFiles[1]));
        }
    }

    SECTION ("a link in it is not a regular file and stays behind")
    {
        std::error_code ec;
        fs::create_symlink (pathOf (dirA.getChildFile (midiFiles[0])), pathOf (dirA.getChildFile ("midi/takes/link.mid")),
                            ec);
        if (ec) SKIP ("this filesystem cannot make a link");
        const auto dirB = parent.getChildFile ("Linked");
        const auto res = SessionSerializer::consolidateInto (s, dirB);
        REQUIRE (res.ok);
        CHECK (dirB.getChildFile (midiFiles[0]).existsAsFile());
        CHECK (fs::symlink_status (pathOf (dirB.getChildFile ("midi/takes/link.mid")), ec).type()
               == fs::file_type::not_found);
        CHECK (res.copiedMidiFiles.size() == midiFiles.size());
    }

    SECTION ("a file already in the destination is never written over, and a failed save leaves it")
    {
        const auto dirB = parent.getChildFile ("Shared");
        const auto theirs = dirB.getChildFile (midiFiles[2]);
        theirs.getParentDirectory().createDirectory();
        theirs.replaceWithText ("theirs");
        const auto listingB = listing (dirB);

        const auto res = SessionSerializer::consolidateInto (s, dirB);
        REQUIRE (res.ok);
        CHECK (theirs.loadFileAsString() == "theirs");
        const auto sources = sourcesOf (res);
        CHECK (std::find (sources.begin(), sources.end(), pathOf (dirA.getChildFile (midiFiles[2]))) == sources.end());
        CHECK (sources.size() == midiFiles.size() - 1);
        CHECK (dirB.getChildFile (midiFiles[3]).existsAsFile());

        SessionSerializer::revertConsolidation (s, res);
        CHECK (listing (dirB) == listingB);
        CHECK (theirs.loadFileAsString() == "theirs");
    }

    SECTION ("a copy that fails fails the Save As and takes back what it copied")
    {
        const auto dirB = parent.getChildFile ("Blocked");
        dirB.createDirectory();
        dirB.getChildFile ("midi").replaceWithText ("not a folder");
        const auto listingB = listing (dirB);

        const auto res = SessionSerializer::consolidateInto (s, dirB);
        REQUIRE_FALSE (res.ok);
        CHECK (dusk::text::startsWith (res.errorMessage, "Could not copy \""));
        CHECK (dusk::text::contains (res.errorMessage, (pathOf (dirB) / "midi").u8string()));
        CHECK (s.track (0).regions[0].file == take);
        CHECK (listing (dirB) == listingB);
        CHECK (listing (dirA) == listingA);
    }
}

// A session's backups are its own too, so Save As takes backups/ along when the
// session owns the folder it leaves. They are not MIDI recovery files, so a
// first save never moves them out of the old folder.
TEST_CASE ("consolidateInto carries the backups folder of a session that owns its old folder",
           "[session][serializer][consolidate][backups]")
{
    const auto dirA   = makeTempDir ("dusk-consolidate-backups-a-");
    const auto parent = makeTempDir ("dusk-consolidate-backups-b-");
    const struct Cleanup
    {
        juce::File a, b;
        ~Cleanup() { a.deleteRecursively(); b.deleteRecursively(); }
    } cleanup { dirA, parent };
    const auto portable = parent.getChildFile ("Portable");

    Session s;
    s.setSessionDirectory (dirA);
    const std::vector<std::string> backups {
        "backups/20261107-091500Z_session.json",
        "backups/20261108-143005Z_session.json",
        "backups/20261108-143005Z_session_002.json",
    };
    for (const auto& name : backups)
    {
        const auto file = dirA.getChildFile (name);
        file.getParentDirectory().createDirectory();
        file.replaceWithText (name);
    }
    const auto listingA = listing (dirA);

    SECTION ("each backup is copied to the same place and is not reported as a MIDI source")
    {
        const auto dirB = parent.getChildFile ("New Session");
        const auto res = SessionSerializer::consolidateInto (s, dirB);
        REQUIRE (res.ok);
        CHECK (res.filesCopied == (int) backups.size());
        for (const auto& name : backups)
        {
            CAPTURE (name);
            CHECK (dirB.getChildFile (name).loadFileAsString() == juce::String (name));
        }
        CHECK (res.copiedMidiFiles.empty());
        CHECK (listing (dirA) == listingA);

        SECTION ("and a failed save removes the backups folder it made")
        {
            SessionSerializer::revertConsolidation (s, res);
            CHECK_FALSE (dirB.exists());
            CHECK (listing (dirA) == listingA);
        }

        SECTION ("and a first save leaves the old folder's backups where they are")
        {
            SessionSerializer::removeCopiedMidiSources (res, pathOf (dirA));
            CHECK (listing (dirA) == listingA);
        }
    }

    SECTION ("a backups folder that is a link")
    {
        const auto source = pathOf (dirA);
        const auto elsewhere = pathOf (parent) / "Elsewhere";
        const auto store = elsewhere / "backups";
        REQUIRE (std::filesystem::create_directories (elsewhere));
        std::filesystem::rename (source / "backups", store);
        REQUIRE (std::filesystem::create_directories (store / "Photos"));
        REQUIRE (dusk::fs::writeStringToFile (store / "Photos" / "holiday.jpg", "the user's"));
        REQUIRE (dusk::fs::writeStringToFile (store / "notes.txt", "the user's"));
        std::filesystem::create_directories (source / "audio");
        REQUIRE (dusk::fs::writeStringToFile (source / "audio" / "take.wav", "archived audio"));
        REQUIRE (dusk::fs::writeStringToFile (store / std::filesystem::path (backups.front()).filename(), R"({
            "tracks": [{ "regions": [{ "file": "audio/take.wav" }] }]
        })"));
        const auto dirB = parent.getChildFile ("New Session");
        const auto destination = pathOf (dirB);

        SECTION ("to a folder of the user's gives the copy its backups and leaves the rest there")
        {
            duskstudio::test::linkFolder (store, source / "backups");
            const auto res = SessionSerializer::consolidateInto (s, dirB);
            REQUIRE (res.ok);
            CHECK (std::filesystem::is_directory (std::filesystem::symlink_status (destination / "backups")));
            for (const auto& name : backups)
            {
                CAPTURE (name);
                CHECK (dusk::fs::loadFileAsString (destination / name) == dusk::fs::loadFileAsString (source / name));
                CHECK (std::filesystem::exists (destination / name));
            }
            CHECK_FALSE (std::filesystem::exists (destination / "backups" / "Photos"));
            CHECK_FALSE (std::filesystem::exists (destination / "backups" / "notes.txt"));
            CHECK (dusk::fs::loadFileAsString (destination / "audio" / "take.wav") == "archived audio");

            SessionSerializer::revertConsolidation (s, res);
            CHECK_FALSE (dirB.exists());
            CHECK (std::filesystem::exists (store / "Photos" / "holiday.jpg"));
            CHECK (std::filesystem::exists (source / backups.back()));
        }

        SECTION ("to another session's gives it none of them")
        {
            REQUIRE (dusk::fs::writeStringToFile (elsewhere / "session.json", "{}"));
            duskstudio::test::linkFolder (store, source / "backups");
            const auto res = SessionSerializer::consolidateInto (s, dirB);
            REQUIRE (res.ok);
            CHECK_FALSE (std::filesystem::exists (destination / "backups"));
            CHECK_FALSE (std::filesystem::exists (destination / "audio" / "take.wav"));
        }

        SECTION ("to a folder that is gone does not stop the copy")
        {
            duskstudio::test::linkFolder (store, source / "backups");
            std::filesystem::rename (elsewhere, pathOf (parent) / "Unplugged");
            const auto res = SessionSerializer::consolidateInto (s, dirB);
            CHECK (res.ok);
            CHECK_FALSE (std::filesystem::exists (destination / "backups"));
        }
    }

    SECTION ("a session that does not own its old folder leaves its backups behind")
    {
        const auto dirB = parent.getChildFile ("Not Owned");
        const auto res = SessionSerializer::consolidateInto (s, dirB, /*ownsOldFolder*/ false);
        REQUIRE (res.ok);
        CHECK_FALSE (dirB.getChildFile ("backups").exists());
        CHECK (listing (dirA) == listingA);
    }

    SECTION ("rollback leaves audio added to the destination after consolidation")
    {
        const std::filesystem::path relativeTake = "audio/earlier/take.wav";
        const auto source = pathOf (dirA);
        REQUIRE (std::filesystem::create_directories (source / relativeTake.parent_path()));
        REQUIRE (dusk::fs::writeStringToFile (source / relativeTake, "archived audio"));
        REQUIRE (dusk::fs::writeStringToFile (source / backups.front(), R"({
            "tracks": [{ "regions": [{ "file": "audio/earlier/take.wav" }] }]
        })"));

        const auto destination = pathOf (portable);
        REQUIRE_FALSE (std::filesystem::exists (destination / "audio"));
        const auto res = SessionSerializer::consolidateInto (s, portable);
        REQUIRE (res.ok);
        REQUIRE (dusk::fs::loadFileAsString (destination / relativeTake) == "archived audio");
        const auto concurrentFile = destination / "audio" / "concurrent.wav";
        REQUIRE (dusk::fs::writeStringToFile (concurrentFile, "other audio"));

        SECTION ("a new name beside the copy")
        {
            SessionSerializer::revertConsolidation (s, res);
            CHECK (dusk::fs::loadFileAsString (concurrentFile) == "other audio");
            CHECK_FALSE (std::filesystem::exists (destination / relativeTake.parent_path()));
        }
        SECTION ("a different file published under the name of the copy")
        {
            std::filesystem::rename (concurrentFile, destination / relativeTake);
            SessionSerializer::revertConsolidation (s, res);
            CHECK (dusk::fs::loadFileAsString (destination / relativeTake) == "other audio");
        }
        SECTION ("a link to the same file now outside the destination")
        {
            const auto other = destination.parent_path() / "Other";
            std::filesystem::rename (destination / "audio", other);
            duskstudio::test::linkFolder (other, destination / "audio");
            SessionSerializer::revertConsolidation (s, res);
            CHECK (dusk::fs::loadFileAsString (other / "earlier/take.wav") == "archived audio");
        }
        CHECK_FALSE (std::filesystem::exists (destination / "backups"));
    }

   #if defined (__linux__)
    SECTION ("a partial backup copy is never published")
    {
        const auto source = pathOf (dirA) / backups.back();
        const auto contents = "{\"padding\":\"" + std::string (8192, 'x') + "\"}";
        REQUIRE (dusk::fs::writeStringToFile (source, contents));
        rlimit before {};
        REQUIRE (::getrlimit (RLIMIT_FSIZE, &before) == 0);
        static constexpr rlim_t cap = 1024;
        if (before.rlim_max < cap) SKIP ("the file size hard limit is already below the copy limit");
        SessionSerializer::ConsolidationResult res;
        {
            const auto handler = std::signal (SIGXFSZ, SIG_IGN);
            REQUIRE (handler != SIG_ERR);
            const struct RestoreLimit
            {
                rlimit limit;
                void (*handler) (int);
                ~RestoreLimit()
                {
                    ::setrlimit (RLIMIT_FSIZE, &limit);
                    std::signal (SIGXFSZ, handler);
                }
            } restore { before, handler };
            const rlimit reduced { cap, before.rlim_max };
            REQUIRE (::setrlimit (RLIMIT_FSIZE, &reduced) == 0);
            res = SessionSerializer::consolidateInto (s, portable);
        }
        CHECK_FALSE (res.ok);
        CHECK_FALSE (std::filesystem::exists (pathOf (portable)));
        CHECK (dusk::fs::loadFileAsString (source) == contents);
    }
   #endif

    SECTION ("a copied backup plays its mix and earlier region without the original media")
    {
        const auto oldMix = dirA.getChildFile ("earlier-mix.wav");
        const auto oldRegion = dirA.getChildFile ("audio/take.wav");
        const auto newMix = dirA.getChildFile ("current-mix.wav");
        const auto external = parent.getChildFile ("external/take.wav");
        const auto writeMono = [] (const std::filesystem::path& path, float value)
        {
            std::filesystem::create_directories (path.parent_path());
            dusk::audio::WriteSpec spec;
            spec.sampleRate = 48000;
            spec.numChannels = 1;
            auto writer = dusk::audio::FileWriter::create (path, spec);
            std::array<float, 128> samples;
            samples.fill (value);
            const float* channels[] { samples.data() };
            return writer && writer->write (channels, 1, samples.size()) && writer->flush();
        };
        const auto source = pathOf (dirA);
        REQUIRE (writeMono (source / "earlier-mix.wav", 0.125f));
        REQUIRE (writeMono (source / "audio/take.wav", 0.25f));
        REQUIRE (writeMono (source / "current-mix.wav", 0.375f));
        REQUIRE (writeMono (pathOf (external), 0.5f));
        s.mastering().sourceFile = oldMix;
        AudioRegion region;
        region.file = oldRegion;
        region.lengthInSamples = 128;
        s.track (0).regions.push_back (region);
        REQUIRE (SessionSerializer::save (s, dirA.getChildFile (backups.front())));
        s.mastering().sourceFile = newMix;
        s.track (0).regions.front().file = external;

        const auto res = SessionSerializer::consolidateInto (s, portable);
        REQUIRE (res.ok);
        CHECK (s.track (0).regions.front().file == portable.getChildFile ("audio/take_2.wav"));
        REQUIRE (std::filesystem::remove (source / "earlier-mix.wav"));
        REQUIRE (std::filesystem::remove (source / "audio/take.wav"));

        Session restored;
        restored.setSessionDirectory (portable);
        REQUIRE (SessionSerializer::load (restored, portable.getChildFile (backups.front())));
        CHECK (restored.mastering().sourceFile == portable.getChildFile ("earlier-mix.wav"));
        REQUIRE (restored.track (0).regions.size() == 1);
        const auto readFirst = [] (const std::filesystem::path& path)
        {
            auto file = dusk::audio::FileReader::open (path);
            REQUIRE (file != nullptr);
            REQUIRE (file->info().numFrames == 128);
            float sample = 0.0f;
            float* channels[] { &sample };
            REQUIRE (file->read (channels, 1, 0, 1) == 1);
            return sample;
        };
        CHECK_THAT (readFirst (pathOf (restored.mastering().sourceFile)), Catch::Matchers::WithinAbs (0.125f, 1.0e-5f));
        CHECK_THAT (readFirst (pathOf (restored.track (0).regions.front().file)), Catch::Matchers::WithinAbs (0.25f, 1.0e-5f));
    }

    SECTION ("a backup already in the destination is never written over, and a failed save leaves it")
    {
        const auto dirB = parent.getChildFile ("Shared");
        const auto theirs = dirB.getChildFile (backups[1]);
        theirs.getParentDirectory().createDirectory();
        theirs.replaceWithText ("theirs");
        const auto listingB = listing (dirB);

        const auto res = SessionSerializer::consolidateInto (s, dirB);
        REQUIRE (res.ok);
        CHECK (theirs.loadFileAsString() == "theirs");
        CHECK (dirB.getChildFile (backups[0]).loadFileAsString() == juce::String (backups[0]));
        CHECK (dirB.getChildFile (backups[2]).loadFileAsString() == juce::String (backups[2]));

        SessionSerializer::revertConsolidation (s, res);
        CHECK (listing (dirB) == listingB);
        CHECK (theirs.loadFileAsString() == "theirs");
    }

    SECTION ("older history uses audio fallback and never replaces conflicting media")
    {
        namespace fs = std::filesystem;
        const auto source = pathOf (dirA);
        const auto destination = pathOf (portable);
        const auto oldRegion = source / "audio/first.wav";
        const auto oldTake = source / "audio/previous.wav";
        REQUIRE (dusk::fs::writeStringToFile (oldRegion, "fake-wav"));
        REQUIRE (dusk::fs::writeStringToFile (oldTake, "fake-wav"));
        REQUIRE (dusk::fs::writeStringToFile (source / backups.front(), R"({
            "version": 9,
            "tracks": [{ "regions": [{
                "file": "audio/first.wav", "length": 128,
                "previous_takes": [{ "file": "Z:/old-folder/audio/previous.wav", "length": 128 }]
            }] }]
        })"));
        const auto target = destination / "audio/previous.wav";
        REQUIRE (fs::create_directories (target.parent_path()));
        REQUIRE (dusk::fs::writeStringToFile (target, "other audio"));
        const auto failed = SessionSerializer::consolidateInto (s, portable);
        CHECK_FALSE (failed.ok);
        CHECK (dusk::fs::loadFileAsString (target) == "other audio");
        CHECK_FALSE (fs::exists (destination / "audio/first.wav"));
        CHECK_FALSE (fs::exists (destination / "backups"));

        REQUIRE (fs::copy_file (oldTake, target, fs::copy_options::overwrite_existing));
        const auto done = SessionSerializer::consolidateInto (s, portable);
        REQUIRE (done.ok);
        REQUIRE (fs::remove (oldRegion));
        REQUIRE (fs::remove (oldTake));
        Session restored;
        restored.setSessionDirectory (portable);
        REQUIRE (SessionSerializer::load (restored, portable.getChildFile (backups.front())));
        REQUIRE (restored.track (0).regions.size() == 1);
        CHECK (restored.track (0).regions.front().file == portable.getChildFile ("audio/first.wav"));
        const auto& takes = restored.track (0).takes;
        const auto expectedTake = portable.getChildFile ("audio/previous.wav");
        CHECK (std::any_of (takes.begin(), takes.end(), [&expectedTake] (const AudioTake& take)
        {
            return take.file == expectedTake;
        }));
        CHECK (dusk::fs::loadFileAsString (target) == "fake-wav");
    }
}

// The new folder can be the old one's midi/ or backups/, or inside either. By
// the time those trees are copied, the save has copied the session's audio and
// plug-in state into it, and none of that may be taken for an old MIDI file: a
// first save would delete it as a moved source.
TEST_CASE ("consolidateInto leaves what it copies into the old midi or backups folder out of the walk",
           "[session][serializer][consolidate][midi]")
{
    const auto dirA = makeTempDir ("dusk-consolidate-nested-");
    const struct Cleanup
    {
        juce::File a;
        ~Cleanup() { a.deleteRecursively(); }
    } cleanup { dirA };

    Session s;
    s.setSessionDirectory (dirA);
    const auto take = makeFakeWav (dirA.getChildFile ("audio/take.wav"));
    {
        AudioRegion r;
        r.file = take;
        r.lengthInSamples = 100;
        s.track (0).regions.push_back (r);
    }
    dirA.getChildFile ("state/lv2/slot/state.ttl").getParentDirectory().createDirectory();
    dirA.getChildFile ("state/lv2/slot/state.ttl").replaceWithText ("state");
    const auto midiFile = dirA.getChildFile ("midi/takes/20261108-143005Z_track01_Keys.mid");
    midiFile.getParentDirectory().createDirectory();
    midiFile.replaceWithText ("midi");
    dirA.getChildFile ("backups/20261108-143005Z_session.json").getParentDirectory().createDirectory();
    dirA.getChildFile ("backups/20261108-143005Z_session.json").replaceWithText ("{}");

    for (const char* inside : { "midi/takes/Inside", "backups/Inside", "midi", "backups" })
    {
        DYNAMIC_SECTION ("Save As into " << inside)
        {
            const auto dirB = dirA.getChildFile (inside);
            const auto res = SessionSerializer::consolidateInto (s, dirB);
            REQUIRE (res.ok);
            CHECK (dirB.getChildFile ("audio/take.wav").loadFileAsString() == "fake-wav");
            CHECK (dirB.getChildFile ("state/lv2/slot/state.ttl").loadFileAsString() == "state");
            CHECK (dirB.getChildFile ("midi/takes/20261108-143005Z_track01_Keys.mid").loadFileAsString() == "midi");
            CHECK (dirB.getChildFile ("backups/20261108-143005Z_session.json").loadFileAsString() == "{}");
            CHECK (sourcesOf (res) == std::vector<std::filesystem::path> { pathOf (midiFile) });
            CHECK_FALSE (dirB.getChildFile ("midi/takes/Inside").exists());
            CHECK_FALSE (dirB.getChildFile ("backups/Inside").exists());
            CHECK (res.filesCopied == 3);
            for (const char* copy : { "audio/take.wav", "midi/takes/20261108-143005Z_track01_Keys.mid",
                                      "backups/20261108-143005Z_session.json" })
                CHECK (res.copiedFiles.count (pathOf (dirB) / copy) == 1);
            for (const char* tree : { "midi", "backups" })
                for (const char* copied : { "audio", "state", "midi", "backups" })
                {
                    CAPTURE (tree, copied);
                    CHECK_FALSE (dirB.getChildFile (tree).getChildFile (copied).exists());
                }

            SessionSerializer::removeCopiedMidiSources (res, pathOf (dirA));
            CHECK (dirB.getChildFile ("audio/take.wav").loadFileAsString() == "fake-wav");
            CHECK (dirB.getChildFile ("state/lv2/slot/state.ttl").loadFileAsString() == "state");
            CHECK (dirB.getChildFile ("midi/takes/20261108-143005Z_track01_Keys.mid").loadFileAsString() == "midi");
            CHECK (dirB.getChildFile ("backups/20261108-143005Z_session.json").loadFileAsString() == "{}");
            CHECK_FALSE (midiFile.exists());
        }
    }
}

TEST_CASE ("consolidateInto carries an owned MIDI sidecar independently of a foreign session folder",
           "[session][serializer][consolidate][midi]")
{
    const auto root = makeTempDir ("dusk-consolidate-private-midi-");
    const struct Cleanup { juce::File dir; ~Cleanup() { dir.deleteRecursively(); } } cleanup { root };
    const auto foreign = root.getChildFile ("Foreign");
    const auto sidecar = root.getChildFile ("Owned sidecar");
    const auto destination = root.getChildFile ("Saved");
    Session s;
    s.setSessionDirectory (foreign);
    for (const auto& folder : { foreign, sidecar })
        for (const char* name : { "midi/takes/pass.mid", "midi/tracks/track.mid",
                                  "backups/old.json", "state/lv2/state.ttl" })
        {
            const auto file = folder.getChildFile (name);
            REQUIRE (file.getParentDirectory().createDirectory().wasOk());
            REQUIRE (file.replaceWithText (folder.getFileName() + ": " + name));
        }
    REQUIRE (foreign.getChildFile ("session.json").replaceWithText ("foreign session"));
    const auto foreignBefore = listing (foreign);
    const auto ownedBefore = listing (sidecar);
    const auto result = SessionSerializer::consolidateInto (s, destination, false, pathOf (sidecar));
    REQUIRE (result.ok);
    REQUIRE (result.copiedMidiFiles.size() == 2);
    CHECK_FALSE (destination.getChildFile ("state").exists());
    CHECK_FALSE (destination.getChildFile ("backups").exists());
    for (const char* name : { "midi/takes/pass.mid", "midi/tracks/track.mid" })
        CHECK (destination.getChildFile (name).loadFileAsString() == sidecar.getChildFile (name).loadFileAsString());
    CHECK (listing (foreign) == foreignBefore);
    CHECK (listing (sidecar) == ownedBefore);

    SECTION ("a failed save removes copies and keeps both sources")
    {
        SessionSerializer::revertConsolidation (s, result);
        CHECK_FALSE (destination.exists());
        CHECK (listing (sidecar) == ownedBefore);
    }
    SECTION ("a successful first save removes only the durable MIDI sources")
    {
        SessionSerializer::removeCopiedMidiSources (result, pathOf (sidecar));
        CHECK_FALSE (sidecar.getChildFile ("midi").exists());
        CHECK (sidecar.getChildFile ("backups/old.json").existsAsFile());
        CHECK (sidecar.getChildFile ("state/lv2/state.ttl").existsAsFile());
        CHECK (destination.getChildFile ("midi/takes/pass.mid").existsAsFile());
    }
    CHECK (listing (foreign) == foreignBefore);
    CHECK (foreign.getChildFile ("session.json").loadFileAsString() == "foreign session");
}

TEST_CASE ("First Save carries owned live MIDI journals alongside ordinary recovery files", "[session][serializer][consolidate][midi][journal]")
{
    bool inPlace = false, rollback = false, foreign = false;
    SECTION ("new destination") {}
    SECTION ("first save in the current folder") { inPlace = true; }
    SECTION ("failed save rolls back both copies") { rollback = true; }
    SECTION ("failed first save in place preserves the original folder") { inPlace = rollback = true; }
    SECTION ("foreign current folder remains untouched") { foreign = true; }
    const auto root = makeTempDir ("dusk-consolidate-journal-");
    const struct Cleanup { juce::File dir; ~Cleanup() { dir.deleteRecursively(); } } cleanup { root };
    const auto oldDir = root.getChildFile ("Current");
    const auto sidecar = foreign ? root.getChildFile ("Owned sidecar") : oldDir;
    const auto journal = foreign ? sidecar.getChildFile ("recordings/owned") : root.getChildFile ("Owned journal");
    const auto destination = inPlace ? oldDir : root.getChildFile ("Saved");
    Session s;
    s.setSessionDirectory (oldDir);
    const auto ordinary = sidecar.getChildFile ("midi/takes/pass.mid");
    const auto checkpoint = journal.getChildFile ("midi/recording/pass.recording.mid");
    for (const auto& file : { ordinary, checkpoint })
    {
        REQUIRE (file.getParentDirectory().createDirectory().wasOk());
        REQUIRE (file.replaceWithText (file.getFileName()));
    }
    if (foreign) REQUIRE (oldDir.getChildFile ("session.json").replaceWithText ("foreign session"));
    const auto before = listing (oldDir);
    const auto result = SessionSerializer::consolidateInto (s, destination, ! foreign, pathOf (sidecar), pathOf (journal));
    REQUIRE (result.ok);
    REQUIRE (destination.getChildFile ("midi/takes/pass.mid").loadFileAsString() == "pass.mid");
    REQUIRE (destination.getChildFile ("midi/recording/pass.recording.mid").loadFileAsString() == "pass.recording.mid");
    REQUIRE (result.copiedMidiFiles.size() == (inPlace ? 1 : 2));
    if (rollback)
    {
        SessionSerializer::revertConsolidation (s, result);
        if (inPlace) REQUIRE (listing (destination) == before);
        else REQUIRE_FALSE (destination.exists());
        REQUIRE (ordinary.existsAsFile());
        REQUIRE (checkpoint.existsAsFile());
    }
    else
    {
        SessionSerializer::removeCopiedMidiSources (result, pathOf (sidecar));
        REQUIRE (checkpoint.existsAsFile());
        SessionSerializer::removeCopiedMidiSources (result, pathOf (journal));
        REQUIRE_FALSE (checkpoint.exists());
        REQUIRE_FALSE (journal.getChildFile ("midi").exists());
        REQUIRE (ordinary.existsAsFile() == inPlace);
        REQUIRE (destination.getChildFile ("midi/recording/pass.recording.mid").existsAsFile());
    }
    if (foreign) REQUIRE (listing (oldDir) == before);
}
