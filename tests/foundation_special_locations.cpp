#include <catch2/catch_test_macros.hpp>

#include "foundation/Fs.h"
#include "session/RecentSessions.h"

#include <juce_core/juce_core.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

using namespace dusk;
namespace stdfs = std::filesystem;

namespace
{
stdfs::path jucePath (juce::File::SpecialLocationType type)
{
    // toStdString() is UTF-8; u8path interprets it as such (path(std::string)
    // would use the active code page on Windows).
    return stdfs::u8path (juce::File::getSpecialLocation (type).getFullPathName().toStdString());
}

class ScopedTestSpecialLocations
{
public:
    explicit ScopedTestSpecialLocations (const stdfs::path& value)
    {
       #if defined(_WIN32)
        if (const wchar_t* existing = ::_wgetenv (kWideName))
        {
            hadPrevious = true;
            previous = existing;
        }
        if (::_wputenv_s (kWideName, value.c_str()) != 0)
            throw std::runtime_error ("could not set the special-location test override");
       #else
        if (const char* existing = std::getenv (kName))
        {
            hadPrevious = true;
            previous = existing;
        }
        const auto encoded = value.u8string();
        if (::setenv (kName, encoded.c_str(), 1) != 0)
            throw std::runtime_error ("could not set the special-location test override");
       #endif
    }

    ~ScopedTestSpecialLocations()
    {
       #if defined(_WIN32)
        ::_wputenv_s (kWideName, hadPrevious ? previous.c_str() : L"");
       #else
        if (hadPrevious) ::setenv (kName, previous.c_str(), 1);
        else             ::unsetenv (kName);
       #endif
    }

    ScopedTestSpecialLocations (const ScopedTestSpecialLocations&) = delete;
    ScopedTestSpecialLocations& operator= (const ScopedTestSpecialLocations&) = delete;
    ScopedTestSpecialLocations (ScopedTestSpecialLocations&&) = delete;
    ScopedTestSpecialLocations& operator= (ScopedTestSpecialLocations&&) = delete;

private:
    static constexpr const char* kName = "DUSKSTUDIO_TEST_SPECIAL_LOCATIONS_ROOT";
   #if defined(_WIN32)
    static constexpr const wchar_t* kWideName = L"DUSKSTUDIO_TEST_SPECIAL_LOCATIONS_ROOT";
    std::wstring previous {};
   #else
    std::string previous {};
   #endif
    bool hadPrevious = false;
};

#if defined(_WIN32)
class ScopedWideEnvironment
{
public:
    ScopedWideEnvironment (const wchar_t* nameIn, const stdfs::path& value)
        : name (nameIn)
    {
        if (const wchar_t* existing = ::_wgetenv (name.c_str()))
        {
            hadPrevious = true;
            previous = existing;
        }
        if (::_wputenv_s (name.c_str(), value.c_str()) != 0)
            throw std::runtime_error ("could not set a wide environment override");
    }

    ~ScopedWideEnvironment()
    {
        ::_wputenv_s (name.c_str(), hadPrevious ? previous.c_str() : L"");
    }

    ScopedWideEnvironment (const ScopedWideEnvironment&) = delete;
    ScopedWideEnvironment& operator= (const ScopedWideEnvironment&) = delete;
    ScopedWideEnvironment (ScopedWideEnvironment&&) = delete;
    ScopedWideEnvironment& operator= (ScopedWideEnvironment&&) = delete;

private:
    std::wstring name;
    std::wstring previous {};
    bool hadPrevious = false;
};
#endif
} // namespace

TEST_CASE ("dusk::fs special locations match juce::File", "[foundation][fs]")
{
    SECTION ("userHomeDir")
    {
        REQUIRE (fs::userHomeDir() == jucePath (juce::File::userHomeDirectory));
    }

    SECTION ("saved plug-in paths resolve to absolute paths")
    {
        const auto root = stdfs::current_path();
        CHECK (fs::resolveSessionPluginPath ("").empty());
        CHECK (fs::resolveSessionPluginPath ("plugins/cache/../Example.lv2/")
               == root / "plugins" / "Example.lv2");
       #if ! defined(_WIN32)
        const ScopedTestSpecialLocations locations (root);
        CHECK (fs::resolveSessionPluginPath ("~") == root / "Home");
        CHECK (fs::resolveSessionPluginPath ("~//plugins/Example.lv2/")
               == root / "Home" / "plugins" / "Example.lv2");

        const auto* account = ::getpwuid (::getuid());
        if (account == nullptr || account->pw_name == nullptr || account->pw_dir == nullptr)
            SKIP ("current user has no home directory in the account database");
        const std::string name = account->pw_name;
        const stdfs::path home = account->pw_dir;
        if (! home.is_absolute())
            SKIP ("current user's account has no absolute home directory");
        CHECK (fs::resolveSessionPluginPath ("~" + name + "//plugins/Example.lv2/")
               == (home / "plugins" / "Example.lv2").lexically_normal());
       #endif
    }

    SECTION ("userConfigDir == userApplicationDataDirectory")
    {
        REQUIRE (fs::userConfigDir() == jucePath (juce::File::userApplicationDataDirectory));
    }

    SECTION ("userMusicDir")
    {
        REQUIRE (fs::userMusicDir() == jucePath (juce::File::userMusicDirectory));
    }

    SECTION ("userDocumentsDir")
    {
        REQUIRE (fs::userDocumentsDir() == jucePath (juce::File::userDocumentsDirectory));
    }

#if ! defined(_WIN32)
    SECTION ("home and Documents follow $HOME")
    {
        const char* previous = std::getenv ("HOME");
        const std::string saved = previous != nullptr ? previous : "";
        const auto home = stdfs::temp_directory_path() / ("dusk-fs-home-" + std::to_string ((long) ::getpid()));
        REQUIRE (::setenv ("HOME", home.c_str(), 1) == 0);
        const auto homeDir = fs::userHomeDir();
        const auto documents = fs::userDocumentsDir();
        if (previous != nullptr) ::setenv ("HOME", saved.c_str(), 1);
        else                     ::unsetenv ("HOME");
        REQUIRE (homeDir == home);
        REQUIRE (documents == home / "Documents");
    }
#else
    SECTION ("home follows an absolute USERPROFILE, Documents stays the shell's")
    {
        const auto profile = stdfs::temp_directory_path()
                           / ("dusk-fs-profile-" + std::to_string ((unsigned long) GetCurrentProcessId()));
        std::error_code ec;
        stdfs::create_directories (profile / "Documents", ec);
        REQUIRE_FALSE (ec);
        stdfs::path homeDir, documents, shellDocuments;
        {
            const ScopedWideEnvironment scoped (L"USERPROFILE", profile);
            homeDir = fs::userHomeDir();
            documents = fs::userDocumentsDir();
            shellDocuments = jucePath (juce::File::userDocumentsDirectory);
        }
        stdfs::remove_all (profile, ec);
        REQUIRE (homeDir == profile);
        // A redirected Documents folder is not under the profile at all.
        REQUIRE (documents == shellDocuments);
    }

    SECTION ("home falls back to the Profile known folder without an absolute USERPROFILE")
    {
        for (const wchar_t* value : { L"", L"relative\\profile", L"\\no-drive\\profile" })
        {
            const ScopedWideEnvironment scoped (L"USERPROFILE", stdfs::path (value));
            const auto account = fs::detail::knownFolderPath (FOLDERID_Profile);
            REQUIRE_FALSE (account.empty());
            REQUIRE (fs::userHomeDir() == account);
        }
    }
#endif

    SECTION ("tempDir")
    {
#if defined(__linux__) || defined(_WIN32)
        REQUIRE (fs::tempDir() == jucePath (juce::File::tempDirectory));
#else
        // JUCE's macOS tempDirectory has bespoke ~/Library/Caches/<exe>
        // semantics; dusk::fs deliberately follows $TMPDIR there.
        REQUIRE (std::filesystem::is_directory (fs::tempDir()));
#endif
    }

    SECTION ("createUniqueTempDirectory atomically claims distinct paths")
    {
        const auto first = fs::createUniqueTempDirectory ("dusk-fs-test-");
        const auto second = fs::createUniqueTempDirectory ("dusk-fs-test-");
        REQUIRE_FALSE (first.empty());
        REQUIRE_FALSE (second.empty());
        REQUIRE (first != second);
        REQUIRE (stdfs::is_directory (first));
        REQUIRE (stdfs::is_directory (second));

        std::error_code ec;
        stdfs::remove_all (first, ec);
        REQUIRE_FALSE (ec);
        stdfs::remove_all (second, ec);
        REQUIRE_FALSE (ec);
    }

    SECTION ("createUniqueTempDirectory says why it made none")
    {
        const auto base = fs::createUniqueTempDirectory ("dusk-fs-why-");
        REQUIRE_FALSE (base.empty());
        std::error_code why;
        CHECK (fs::createUniqueTempDirectory ("dusk-", base / "missing", &why).empty());
        CHECK (why == std::errc::no_such_file_or_directory);
        std::error_code ec;
        stdfs::remove_all (base, ec);
        REQUIRE_FALSE (ec);
    }

    SECTION ("createUniqueTempDirectory names carry the process id")
    {
#if defined(_WIN32)
        const auto process = std::to_string ((unsigned long) GetCurrentProcessId());
#else
        const auto process = std::to_string ((long) ::getpid());
#endif
        const auto dir = fs::createUniqueTempDirectory ("dusk-fs-pid-");
        REQUIRE_FALSE (dir.empty());
        REQUIRE (dir.filename().u8string().rfind ("dusk-fs-pid-" + process + "-", 0) == 0);
        std::error_code ec;
        stdfs::remove_all (dir, ec);
        REQUIRE_FALSE (ec);
    }

    SECTION ("currentExecutablePath points at the same file as juce")
    {
        // JUCE resolves via dladdr (path relative to CWD); dusk reads /proc/self/exe.
        // Both name the running binary — compare canonical form.
        std::error_code ec1, ec2;
        const auto dusk = stdfs::canonical (fs::currentExecutablePath(), ec1);
        const auto juce = stdfs::canonical (jucePath (juce::File::currentExecutableFile), ec2);
        REQUIRE_FALSE (ec1);
        REQUIRE_FALSE (ec2);
        REQUIRE (dusk == juce);
    }
}


TEST_CASE ("Special locations preserve Unicode paths end to end",
           "[foundation][fs][windows][issue-379]")
{
    const auto root = stdfs::temp_directory_path()
                    / stdfs::u8path (u8"dusk-locations-\u97f3\u58f0")
                    / std::to_string ((long long) std::chrono::steady_clock::now()
                                           .time_since_epoch().count());
    std::error_code ec;
    stdfs::remove_all (root, ec);
    ec.clear();
    for (const auto* child : { "Home", "Config", "Data", "Music", "Documents", "Temp" })
    {
        REQUIRE (stdfs::create_directories (root / child, ec));
        REQUIRE_FALSE (ec);
    }

   #if defined(_WIN32)
    REQUIRE (stdfs::create_directories (root / L"ApiTemp", ec));
    REQUIRE_FALSE (ec);
    {
        const ScopedWideEnvironment temp (L"TEMP", root / L"ApiTemp");
        const ScopedWideEnvironment tmp (L"TMP", root / L"ApiTemp");
        REQUIRE (fs::tempDir() == root / L"ApiTemp");
    }
   #endif

    {
        const ScopedTestSpecialLocations locations (root);
        REQUIRE (fs::userHomeDir() == root / "Home");
        REQUIRE (fs::userConfigDir() == root / "Config");
        REQUIRE (fs::userDataDir() == root / "Data");
        REQUIRE (fs::userMusicDir() == root / "Music");
        REQUIRE (fs::userDocumentsDir() == root / "Documents");
        REQUIRE (fs::tempDir() == root / "Temp");

        const auto session = root / "Home" / stdfs::u8path (u8"session-\u66f8\u304d\u51fa\u3057");
        REQUIRE (stdfs::create_directories (session, ec));
        REQUIRE_FALSE (ec);
        duskstudio::RecentSessions::add (session);
        REQUIRE (duskstudio::RecentSessions::load() == std::vector<stdfs::path> { session });
        REQUIRE (stdfs::is_regular_file (root / "Config" / "Dusk Studio" / "recent.txt"));

        const auto work = fs::createUniqueTempDirectory ("dusk-unicode-");
        REQUIRE_FALSE (work.empty());
        REQUIRE (work.parent_path() == root / "Temp");
        REQUIRE (fs::writeStringToFile (work / stdfs::u8path (u8"state-\u72b6\u614b.bin"), "state"));
        REQUIRE (fs::writeStringToFile (work / stdfs::u8path (u8"import-\u97f3\u58f0.wav"), "audio"));
        REQUIRE (fs::loadFileAsString (work / stdfs::u8path (u8"state-\u72b6\u614b.bin")) == "state");
        REQUIRE (fs::loadFileAsString (work / stdfs::u8path (u8"import-\u97f3\u58f0.wav")) == "audio");

        duskstudio::RecentSessions::clear();
    }

    stdfs::remove_all (root, ec);
    REQUIRE_FALSE (ec);
}
