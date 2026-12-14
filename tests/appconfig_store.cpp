#include <catch2/catch_test_macros.hpp>

#include "ui/AppConfig.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
namespace stdfs = std::filesystem;

#if ! defined(_WIN32)
void setEnv (const char* name, const char* value)
{
    if (value != nullptr) ::setenv (name, value, 1);
    else                  ::unsetenv (name);
}
#endif

// Redirects the store into a scratch directory and puts the environment back
// afterwards. XDG_CONFIG_HOME is redirected too: left alone it outranks HOME on
// Linux, and the store would land in the real configuration directory.
class ScopedStore
{
public:
    explicit ScopedStore (const char* name)
    {
       #if defined(_WIN32)
        if (const wchar_t* existing = ::_wgetenv (kStoreEnvVar))
            previousStore = existing;
       #else
        if (const char* existing = std::getenv ("HOME"))
            previousStore = existing;
        if (const char* existing = std::getenv ("XDG_CONFIG_HOME"))
            previousXdg = existing;
       #endif

        root = stdfs::temp_directory_path() / "dusk-appconfig" / name;
        std::error_code ec;
        stdfs::remove_all (root, ec);
        stdfs::create_directories (root, ec);
       #if defined(_WIN32)
        ::_wputenv_s (kStoreEnvVar, root.c_str());
       #else
        setEnv ("HOME", root.string().c_str());
        setEnv ("XDG_CONFIG_HOME", (root / ".config").string().c_str());
       #endif
    }

    ~ScopedStore()
    {
       #if defined(_WIN32)
        ::_wputenv_s (kStoreEnvVar, previousStore.c_str());
       #else
        setEnv ("HOME", previousStore.empty() ? nullptr : previousStore.c_str());
        setEnv ("XDG_CONFIG_HOME", previousXdg.empty() ? nullptr : previousXdg.c_str());
       #endif
    }

    // Located rather than constructed: the directory layout under the
    // configuration root differs per platform, and the test cares that the
    // store round-trips, not where it sits.
    stdfs::path file() const
    {
        std::error_code ec;
        for (const auto& entry : stdfs::recursive_directory_iterator (root, ec))
            if (entry.path().filename() == "app-config.properties")
                return entry.path();
        return {};
    }

    // Forces the store into existence so a test can seed its contents.
    void create() const { duskstudio::appconfig::setScanPluginsOnStartup (false); }

    std::string contents() const
    {
        std::ifstream in (file(), std::ios::binary);
        return { std::istreambuf_iterator<char> (in), std::istreambuf_iterator<char>() };
    }

    void write (const std::string& raw) const
    {
        std::ofstream out (file(), std::ios::binary | std::ios::trunc);
        out << raw;
    }

private:
    stdfs::path root;
   #if defined(_WIN32)
    static constexpr const wchar_t* kStoreEnvVar = L"DUSKSTUDIO_TEST_SPECIAL_LOCATIONS_ROOT";
    std::wstring previousStore;
   #else
    std::string previousStore;
    std::string previousXdg;
   #endif
};
} // namespace

TEST_CASE ("An absent notepad switch leaves the notepad available", "[appconfig]")
{
    const ScopedStore store { "default" };
    CHECK (duskstudio::appconfig::getNotepadEnabled());
}

TEST_CASE ("The notepad switch round-trips", "[appconfig]")
{
    const ScopedStore store { "roundtrip" };
    duskstudio::appconfig::setNotepadEnabled (false);
    CHECK_FALSE (duskstudio::appconfig::getNotepadEnabled());
    duskstudio::appconfig::setNotepadEnabled (true);
    CHECK (duskstudio::appconfig::getNotepadEnabled());
}

// The manual tells users to set keys in this file by hand. A store whose last
// line has no terminator silently glues an appended key onto the previous one,
// which reads back as a corrupted value for that previous key and as no value
// at all for the appended one.
TEST_CASE ("The store leaves its last line terminated", "[appconfig]")
{
    const ScopedStore store { "terminated" };
    duskstudio::appconfig::setNotepadEnabled (false);
    REQUIRE_FALSE (store.file().empty());

    const auto raw = store.contents();
    REQUIRE_FALSE (raw.empty());
    CHECK (raw.back() == '\n');
}

TEST_CASE ("A key appended by hand is read back", "[appconfig]")
{
    const ScopedStore store { "appended" };
    duskstudio::appconfig::setScanPluginsOnStartup (true);
    REQUIRE_FALSE (store.file().empty());
    // Exactly what a user or a shell redirection does to the file.
    {
        std::ofstream out (store.file(), std::ios::binary | std::ios::app);
        out << "notepad_enabled=0\n";
    }

    CHECK_FALSE (duskstudio::appconfig::getNotepadEnabled());
    CHECK (duskstudio::appconfig::getScanPluginsOnStartup());
}

TEST_CASE ("Writing one key preserves the others", "[appconfig]")
{
    using duskstudio::appconfig::Appearance;
    using duskstudio::appconfig::getLightTintRgb;
    const ScopedStore store { "preserve" };
    store.create();
    store.write ("# a comment\nscan_plugins_on_startup=1\nnotepad_enabled=0\n");

    CHECK (duskstudio::appconfig::getAppearance() == Appearance::dark);
    CHECK (getLightTintRgb (123) == 123);
    duskstudio::appconfig::setLightTintRgb (0x00beef);
    duskstudio::appconfig::setAppearance (Appearance::light);
    duskstudio::appconfig::setNotepadEnabled (true);

    CHECK (duskstudio::appconfig::getNotepadEnabled());
    CHECK (duskstudio::appconfig::getScanPluginsOnStartup());
    CHECK (duskstudio::appconfig::getAppearance() == Appearance::light);
    CHECK (store.contents().find ("# a comment") != std::string::npos);

    duskstudio::appconfig::setAppearance (Appearance::dark);
    CHECK (getLightTintRgb (123) == 0x00beef);
    CHECK (duskstudio::appconfig::getAppearance() == Appearance::dark);
    store.write ("appearance=invalid\nlight_tint=12345z\n");
    CHECK (duskstudio::appconfig::getAppearance() == Appearance::dark);
    CHECK (getLightTintRgb (123) == 123);
    store.write ("light_tint=1234567\n");
    CHECK (getLightTintRgb (123) == 123);
}

TEST_CASE ("An absent stop behaviour returns to where play or record started", "[appconfig]")
{
    const ScopedStore store { "stop-default" };
    CHECK (duskstudio::appconfig::getStopBehavior()
           == duskstudio::StopBehavior::ReturnToRollStart);
}

TEST_CASE ("A saved stop behaviour keeps its meaning", "[appconfig]")
{
    using duskstudio::StopBehavior;
    const ScopedStore store { "stop-saved" };

    SECTION ("every choice round-trips")
    {
        for (auto b : { StopBehavior::PauseInPlace, StopBehavior::ReturnToZero,
                        StopBehavior::ReturnToLastClicked, StopBehavior::ReturnToRollStart })
        {
            duskstudio::appconfig::setStopBehavior (b);
            CHECK (duskstudio::appconfig::getStopBehavior() == b);
        }
    }

    SECTION ("a pause-in-place choice saved by an earlier release stays pause")
    {
        store.create();
        store.write ("stop_behavior=0\n");
        CHECK (duskstudio::appconfig::getStopBehavior() == StopBehavior::PauseInPlace);
    }

    SECTION ("a value no release wrote falls back to the default")
    {
        store.create();
        store.write ("stop_behavior=9\n");
        CHECK (duskstudio::appconfig::getStopBehavior() == StopBehavior::ReturnToRollStart);
    }
}

TEST_CASE ("Soundfont library roots round-trip", "[appconfig]")
{
    const ScopedStore store { "sfz-roots" };
    CHECK (duskstudio::appconfig::getSfzLibraryRoots().empty());

    const std::vector<std::string> roots {
        "/home/someone/soundfonts",
        "/mnt/library/packs with spaces",
        "/srv/instruments",
    };
    duskstudio::appconfig::setSfzLibraryRoots (roots);
    CHECK (duskstudio::appconfig::getSfzLibraryRoots() == roots);

    duskstudio::appconfig::setSfzLibraryRoots ({});
    CHECK (duskstudio::appconfig::getSfzLibraryRoots().empty());
}

TEST_CASE ("A library root carrying a separator still round-trips", "[appconfig]")
{
    const ScopedStore store { "sfz-roots-separator" };
    const std::vector<std::string> awkward {
        "/good/one",
        "/has:a:colon",
        "/has\nnewline",
        "/has%percent",
    };
    duskstudio::appconfig::setSfzLibraryRoots (awkward);
    CHECK (duskstudio::appconfig::getSfzLibraryRoots() == awkward);
}

TEST_CASE ("Offline render quality defaults to High and round-trips safely", "[appconfig]")
{
    using duskstudio::OfflineRenderQuality;
    const ScopedStore store { "render-quality" };

    SECTION ("missing or invalid choices preserve high quality")
    {
        CHECK (duskstudio::appconfig::getOfflineRenderQuality() == OfflineRenderQuality::High);
        store.create();
        for (const std::string value : { "invalid", "-1", "2", "999999999999999999999" })
        {
            store.write ("offline_render_quality=" + value + "\n");
            CHECK (duskstudio::appconfig::getOfflineRenderQuality() == OfflineRenderQuality::High);
        }
    }

    SECTION ("both choices survive other preference writes")
    {
        for (const auto quality : { OfflineRenderQuality::MatchPlayback, OfflineRenderQuality::High })
        {
            duskstudio::appconfig::setOfflineRenderQuality (quality);
            duskstudio::appconfig::setScanPluginsOnStartup (true);
            CHECK (duskstudio::appconfig::getOfflineRenderQuality() == quality);
            CHECK (duskstudio::appconfig::getScanPluginsOnStartup());
        }
    }

    SECTION ("an unknown enum value is saved as high quality")
    {
        duskstudio::appconfig::setOfflineRenderQuality (static_cast<OfflineRenderQuality> (99));
        CHECK (duskstudio::appconfig::getOfflineRenderQuality() == OfflineRenderQuality::High);
    }
}

TEST_CASE ("Autosave defaults to two minutes and preserves saved intervals", "[appconfig]")
{
    const ScopedStore store { "autosave-default" };

    SECTION ("missing or invalid intervals use two minutes")
    {
        CHECK (duskstudio::appconfig::getAutosaveIntervalSeconds() == 120);
        store.create();
        for (const std::string value : { "invalid", "-1", "0", "9", "601" })
        {
            store.write ("autosave_interval_sec=" + value + "\n");
            CHECK (duskstudio::appconfig::getAutosaveIntervalSeconds() == 120);
        }
    }

    SECTION ("a saved thirty-second interval keeps its meaning")
    {
        store.create();
        store.write ("autosave_interval_sec=30\n");
        CHECK (duskstudio::appconfig::getAutosaveIntervalSeconds() == 30);
        duskstudio::appconfig::setAutosaveIntervalSeconds (300);
        CHECK (duskstudio::appconfig::getAutosaveIntervalSeconds() == 300);
    }
}
