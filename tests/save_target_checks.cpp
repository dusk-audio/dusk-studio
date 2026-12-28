#include <catch2/catch_test_macros.hpp>

#include "foundation/Fs.h"
#include "ui/SaveTargetChecks.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace
{
namespace stdfs = std::filesystem;
using duskstudio::savecheck::holdsAnotherSession;

struct ScratchSessions
{
    ScratchSessions() : root (dusk::fs::createUniqueTempDirectory ("dusk-save-target-"))
    {
        stdfs::create_directories (mine);
        stdfs::create_directories (other);
        stdfs::create_directories (empty);
        std::ofstream (mine / "session.json") << "{}";
        std::ofstream (other / "session.json") << "{}";
    }
    ~ScratchSessions()
    {
        std::error_code ec;
        stdfs::remove_all (root, ec);
    }

    stdfs::path root;
    stdfs::path mine  = root / "Mine";
    stdfs::path other = root / "Other";
    stdfs::path empty = root / "Empty";
};
} // namespace

TEST_CASE ("Save As counts a different folder holding a session's files as another session")
{
    const ScratchSessions s;
    REQUIRE_FALSE (s.root.empty());

    CHECK (holdsAnotherSession (s.other, s.mine));
    CHECK (holdsAnotherSession (s.other, {}));
    CHECK (holdsAnotherSession (s.other, s.root / "Gone"));

    CHECK_FALSE (holdsAnotherSession (s.mine, s.mine));
    CHECK_FALSE (holdsAnotherSession (s.mine / ".", s.mine));
    CHECK_FALSE (holdsAnotherSession (s.root / "Other" / ".." / "Mine", s.mine));
    CHECK_FALSE (holdsAnotherSession (s.empty, s.mine));
    CHECK_FALSE (holdsAnotherSession (s.root / "New", s.mine));

    std::error_code ec;
    stdfs::create_directory_symlink (s.mine, s.root / "Link", ec);
    if (! ec)
        CHECK_FALSE (holdsAnotherSession (s.root / "Link", s.mine));

    SECTION ("a folder with no session.json but another session's backups, MIDI, autosave or notes")
    {
        for (const auto* name : { "backups", "midi" })
        {
            CAPTURE (name);
            const auto dir = s.root / (std::string ("Holds ") + name);
            stdfs::create_directories (dir / name);
            CHECK (holdsAnotherSession (dir, s.mine));
            CHECK (duskstudio::savecheck::holdsSessionFiles (dir));
        }
        for (const auto* name : { "session.json.autosave", "notepad.md" })
        {
            CAPTURE (name);
            const auto dir = s.root / (std::string ("Holds ") + name);
            stdfs::create_directories (dir);
            std::ofstream (dir / name) << "theirs";
            CHECK (holdsAnotherSession (dir, s.mine));
        }
        stdfs::create_directories (s.mine / "backups");
        CHECK_FALSE (holdsAnotherSession (s.mine, s.mine));
    }

    SECTION ("a folder with nothing but the files of another session's LV2 plug-ins")
    {
        const auto dir = s.root / "Holds state";
        stdfs::create_directories (dir / "state");
        CHECK_FALSE (holdsAnotherSession (dir, s.mine));
        stdfs::create_directories (dir / "state" / "lv2" / "track01" / "kept-1");
        CHECK (holdsAnotherSession (dir, s.mine));
        CHECK (duskstudio::savecheck::holdsSessionFiles (dir));

        const auto linked = s.root / "Links to state";
        stdfs::create_directories (linked);
        stdfs::create_directory_symlink (dir / "state", linked / "state", ec);
        if (! ec) CHECK (holdsAnotherSession (linked, s.mine));
    }

    SECTION ("a folder holding only audio is free")
    {
        stdfs::create_directories (s.empty / "audio");
        CHECK_FALSE (duskstudio::savecheck::holdsSessionFiles (s.empty));
        CHECK_FALSE (holdsAnotherSession (s.empty, s.mine));
    }

    SECTION ("a folder whose contents cannot be checked counts as holding one")
    {
        const auto locked = s.root / "Locked";
        stdfs::create_directories (locked);
        stdfs::permissions (locked, stdfs::perms::none, ec);
        if (! ec && stdfs::symlink_status (locked / "notepad.md", ec).type() != stdfs::file_type::not_found)
            CHECK (holdsAnotherSession (locked, s.mine));
        stdfs::permissions (locked, stdfs::perms::owner_all, ec);
    }
}

TEST_CASE ("Save As counts anything named session.json, even a folder, as another session")
{
    const ScratchSessions s;
    REQUIRE_FALSE (s.root.empty());
    stdfs::create_directories (s.empty / "session.json");

    CHECK (holdsAnotherSession (s.empty, s.mine));
}

TEST_CASE ("the replace prompt names the file and adds a note only when given one")
{
    using duskstudio::savecheck::replaceFileMessage;

    CHECK (replaceFileMessage ("mix.wav")
           == "This file already exists and will be replaced:\n\nmix.wav\n\nContinue?");
    CHECK (replaceFileMessage ("mix.wav", "Realtime bounces are always written as WAV.")
           == "This file already exists and will be replaced:\n\nmix.wav\n\n"
              "Realtime bounces are always written as WAV.\n\nContinue?");
}

TEST_CASE ("Save As treats another spelling of the session's own folder as the same folder")
{
    using duskstudio::savecheck::isSameLocation;
    const ScratchSessions s;
    REQUIRE_FALSE (s.root.empty());

    CHECK (isSameLocation (s.mine, s.mine));
    CHECK (isSameLocation (s.root / "Other" / ".." / "Mine", s.mine));
    CHECK_FALSE (isSameLocation (s.other, s.mine));
    CHECK_FALSE (isSameLocation (s.root / "New", s.mine));
    CHECK_FALSE (isSameLocation (s.mine, {}));

    std::error_code ec;
    stdfs::create_directory_symlink (s.mine, s.root / "Link", ec);
    if (! ec)
        CHECK (isSameLocation (s.root / "Link", s.mine));
}

TEST_CASE ("Export master knows the loaded mix under any name that reaches it")
{
    using duskstudio::savecheck::isSameLocation;
    const ScratchSessions s;
    REQUIRE_FALSE (s.root.empty());
    const auto mix = s.mine / "mixdown.wav";
    std::ofstream (mix, std::ios::binary) << "mix";
    std::ofstream (s.mine / "master.wav", std::ios::binary) << "master";

    CHECK (isSameLocation (mix, mix));
    CHECK (isSameLocation (s.other / ".." / "Mine" / "mixdown.wav", mix));
    CHECK_FALSE (isSameLocation (s.mine / "master.wav", mix));
    CHECK_FALSE (isSameLocation (s.mine / "master2.wav", mix));
    CHECK_FALSE (isSameLocation (s.mine / "mixdown.wav", {}));

    std::error_code ec;
    const auto relative = stdfs::relative (mix, ec);
    if (! ec && ! relative.empty() && relative.is_relative())
        CHECK (isSameLocation (relative, mix));

    stdfs::create_symlink (mix, s.other / "link.wav", ec);
    if (! ec)
        CHECK (isSameLocation (s.other / "link.wav", mix));

    stdfs::create_hard_link (mix, s.other / "hard.wav", ec);
    if (! ec)
        CHECK (isSameLocation (s.other / "hard.wav", mix));

    // Where the filesystem ignores case, the other spelling opens the mix.
    const auto upper = s.mine / "MIXDOWN.wav";
    CHECK (isSameLocation (upper, mix) == stdfs::exists (upper, ec));
}

TEST_CASE ("the loaded-mix refusal names the file and says nothing was written")
{
    using duskstudio::savecheck::loadedMixMessage;

    CHECK (loadedMixMessage ("mixdown.wav")
           == "This file is the mix the master is rendered from:\n\n    mixdown.wav\n\n"
              "Exporting over it would destroy the mix, so nothing was exported and nothing was changed. "
              "Choose another name for the master.");
}

TEST_CASE ("a never-saved session keeps its autosave and notes out of a folder holding a session")
{
    using duskstudio::savecheck::sidecarFolder;
    const ScratchSessions s;
    REQUIRE_FALSE (s.root.empty());
    const auto privateDir = s.root / "private";

    CHECK (sidecarFolder (s.other, false, privateDir) == privateDir);
    CHECK (sidecarFolder (s.other, false, {}).empty());
    CHECK (sidecarFolder (s.empty, false, privateDir) == s.empty);
    CHECK (sidecarFolder (s.root / "New", false, privateDir) == s.root / "New");
    CHECK (sidecarFolder (s.mine, true, privateDir) == s.mine);
    CHECK (sidecarFolder ({}, false, privateDir).empty());

    stdfs::create_directories (s.empty / "session.json");
    CHECK (sidecarFolder (s.empty, false, privateDir) == privateDir);

    std::error_code ec;
    stdfs::create_directories (s.root / "Linked");
    stdfs::create_symlink (s.root / "Gone" / "session.json", s.root / "Linked" / "session.json", ec);
    if (! ec)
        CHECK (sidecarFolder (s.root / "Linked", false, privateDir) == privateDir);
}

TEST_CASE ("a never-saved session starts in the first Untitled folder that holds no session")
{
    using duskstudio::savecheck::unsavedSessionFolder;
    const ScratchSessions s;
    REQUIRE_FALSE (s.root.empty());

    CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled");
    CHECK (stdfs::is_directory (s.root / "Untitled" / "audio"));
    CHECK (stdfs::is_empty (s.root / "Untitled" / "audio"));
    CHECK (std::distance (stdfs::directory_iterator (s.root / "Untitled"), stdfs::directory_iterator()) == 1);
    CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled");

    SECTION ("crashed recovery and notes reserve their folders")
    {
        std::ofstream (s.root / "Untitled" / "session.json.autosave") << "recovery";
        CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 2");
        CHECK (duskstudio::savecheck::sidecarFolder (s.root / "Untitled", false, s.other)
               == s.root / "Untitled");

        stdfs::create_directories (s.root / "Untitled 2");
        std::ofstream (s.root / "Untitled 2" / "notepad.md") << "notes";
        CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 3");
    }

    SECTION ("MIDI recovery files reserve their folders")
    {
        stdfs::create_directories (s.root / "Untitled" / "midi" / "takes");
        std::ofstream (s.root / "Untitled" / "midi" / "takes" / "20261108-143005Z_track01_Keys.mid") << "MThd";
        CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 2");

        stdfs::create_directories (s.root / "Untitled 2" / "midi");
        CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 3");

        stdfs::create_directories (s.root / "Untitled 3");
        std::ofstream (s.root / "Untitled 3" / "midi") << "not a folder";
        CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 4");
    }

    SECTION ("session backups reserve their folders")
    {
        stdfs::create_directories (s.root / "Untitled" / "backups");
        std::ofstream (s.root / "Untitled" / "backups" / "20261108-143005Z_session.json") << "{}";
        CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 2");

        stdfs::create_directories (s.root / "Untitled 2" / "backups");
        CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 3");

        stdfs::create_directories (s.root / "Untitled 3");
        std::ofstream (s.root / "Untitled 3" / "backups") << "not a folder";
        CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 4");
    }

    SECTION ("saved sessions reserve their folders")
    {
        std::ofstream (s.root / "Untitled" / "session.json") << "{}";
        CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 2");

        stdfs::create_directories (s.root / "Untitled 2" / "session.json");
        CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 3");
    }

    SECTION ("recovery directories and dangling notes links reserve their folders")
    {
        stdfs::create_directories (s.root / "Untitled" / "session.json.autosave");
        CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 2");
        stdfs::create_directories (s.root / "Untitled 2");
        std::error_code ec;
        stdfs::create_symlink (s.root / "Gone", s.root / "Untitled 2" / "notepad.md", ec);
        if (! ec)
            CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 3");
    }

    SECTION ("a folder whose contents cannot be checked is passed over")
    {
        std::ofstream (s.root / "Untitled" / "session.json.autosave") << "recovery";
        const auto unreadable = s.root / "Untitled 2";
        stdfs::create_directories (unreadable);
        std::error_code ec;
        stdfs::permissions (unreadable, stdfs::perms::none, ec);
        if (! ec && stdfs::symlink_status (unreadable / "notepad.md", ec).type() != stdfs::file_type::not_found)
            CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 3");
        stdfs::permissions (unreadable, stdfs::perms::owner_all, ec);
    }

    SECTION ("a folder that cannot take an audio folder is passed over")
    {
        std::ofstream (s.root / "Untitled" / "session.json.autosave") << "recovery";
        stdfs::create_directories (s.root / "Untitled 2");
        std::ofstream (s.root / "Untitled 2" / "audio") << "not a folder";
        CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 3");

        const auto readOnly = s.root / "Untitled 4";
        std::ofstream (s.root / "Untitled 3" / "notepad.md") << "notes";
        stdfs::create_directories (readOnly);
        std::error_code ec;
        stdfs::permissions (readOnly, stdfs::perms::owner_read | stdfs::perms::owner_exec, ec);
        if (! ec && ! stdfs::create_directory (readOnly / "probe", ec))
            CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 5");
        stdfs::permissions (readOnly, stdfs::perms::owner_all, ec);
    }

    SECTION ("a folder that already has its audio folder is passed over when either cannot be written in")
    {
        const auto readOnly = stdfs::perms::owner_read | stdfs::perms::owner_exec;
        std::error_code ec;
        for (const auto& locked : { s.root / "Untitled" / "audio", s.root / "Untitled" })
        {
            stdfs::permissions (locked, readOnly, ec);
            if (! ec && ! stdfs::create_directory (locked / "probe", ec))
                CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 2");
            stdfs::permissions (locked, stdfs::perms::owner_all, ec);
        }
    }

    SECTION ("occupied names do not exhaust the search after 99 sessions")
    {
        for (int n = 1; n < 100; ++n)
        {
            const auto dir = s.root / (n == 1 ? "Untitled" : "Untitled " + std::to_string (n));
            stdfs::create_directories (dir);
            std::ofstream (dir / "session.json") << "{}";
        }
        CHECK (unsavedSessionFolder (s.root) == s.root / "Untitled 100");
    }

    SECTION ("a missing sessions folder is created before it is offered")
    {
        const auto parent = s.root / "Music" / "Dusk Studio";
        CHECK (unsavedSessionFolder (parent) == parent / "Untitled");
        CHECK (stdfs::is_directory (parent));
    }

    SECTION ("an unavailable parent cannot supply a session folder")
    {
        CHECK (unsavedSessionFolder ({}).empty());
        CHECK (unsavedSessionFolder (s.mine / "session.json").empty());
        CHECK (unsavedSessionFolder (s.mine / "session.json" / "Dusk Studio").empty());

        const auto locked = s.root / "Locked";
        stdfs::create_directories (locked);
        std::error_code ec;
        stdfs::permissions (locked, stdfs::perms::owner_read | stdfs::perms::owner_exec, ec);
        if (! ec && ! stdfs::create_directory (locked / "probe", ec))
        {
            CHECK (unsavedSessionFolder (locked / "Dusk Studio").empty());
            CHECK (unsavedSessionFolder (locked).empty());
        }
        stdfs::permissions (locked, stdfs::perms::owner_all, ec);
    }
}

TEST_CASE ("a launch with no usable sessions or configuration folder starts in a private temporary folder")
{
    using duskstudio::savecheck::launchSessionFolder;
    const ScratchSessions s;
    REQUIRE_FALSE (s.root.empty());
    const auto sessions    = s.root / "Music" / "Dusk Studio";
    const auto config      = s.root / "config" / "unsaved-session";
    const auto unavailable = s.mine / "session.json" / "Dusk Studio";
    const auto temp        = s.root / "temp";
    int tempFoldersMade = 0;
    const auto makeTemp = [&] { ++tempFoldersMade; return temp; };

    SECTION ("the temporary folder is made only when both others fail")
    {
        CHECK (launchSessionFolder (sessions, config, makeTemp) == sessions / "Untitled");
        CHECK (launchSessionFolder (unavailable, config, makeTemp) == config / "Untitled");
        CHECK (launchSessionFolder ({}, config, makeTemp) == config / "Untitled");
        CHECK (tempFoldersMade == 0);

        CHECK (launchSessionFolder (unavailable, {}, makeTemp) == temp / "Untitled");
        CHECK (launchSessionFolder ({}, s.mine / "session.json" / "unsaved-session", makeTemp)
               == temp / "Untitled");
        CHECK (tempFoldersMade == 2);
    }

    SECTION ("with no temporary folder either there is no folder")
    {
        const auto noTemp = [&] { ++tempFoldersMade; return stdfs::path(); };
        CHECK (launchSessionFolder (unavailable, {}, noTemp).empty());
        CHECK (launchSessionFolder ({}, {}, noTemp).empty());
        CHECK (tempFoldersMade == 2);
    }
}
