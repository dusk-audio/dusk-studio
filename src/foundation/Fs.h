#pragma once

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "Text.h"

#if defined(_WIN32)
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
 #include <shlobj.h>
#else
 #include <pwd.h>
 #include <sys/stat.h>
 #include <unistd.h>
#endif
#if defined(__APPLE__)
 #include <mach-o/dyld.h>
#endif

// Filesystem helpers over std::filesystem for the JUCE File operations that
// don't map 1:1 (whole-file read/write, wildcard child search, size, mtime).
// The 1:1 operations (getChildFile, exists, getFileName, extension, ...) are
// used inline as std::filesystem at call sites, so they live no helper here.
namespace dusk::fs
{
inline std::filesystem::path absolutePathForInspection (const std::filesystem::path& path, std::error_code& error)
{
    error.clear();
    if (path.empty()) { error = std::make_error_code (std::errc::invalid_argument); return {}; }
    auto logical = path;
   #if defined(_WIN32)
    const auto& spelling = path.native();
    if (spelling.compare (0, 4, L"\\\\?\\") == 0)
    {
        if (spelling.size() >= 8 && (spelling[4] == L'U' || spelling[4] == L'u')
            && (spelling[5] == L'N' || spelling[5] == L'n') && (spelling[6] == L'C' || spelling[6] == L'c')
            && spelling[7] == L'\\') logical = std::filesystem::path (L"\\\\" + spelling.substr (8));
        else if (spelling.size() >= 7 && spelling[5] == L':' && spelling[6] == L'\\')
            logical = std::filesystem::path (spelling.substr (4));
        else { error = std::make_error_code (std::errc::invalid_argument); return {}; }
    }
    logical.make_preferred();
   #endif
    if (logical.is_absolute()) return logical;
    // GetFullPathNameW would erase link components followed by "..".
    auto base = std::filesystem::current_path (error);
    if (error) return {};
   #if defined(_WIN32)
    if (logical.has_root_name() && logical.root_name() != base.root_name())
        base = std::filesystem::absolute (logical.root_name(), error);
    if (error) return {};
   #endif
    return base / logical;
}

inline std::filesystem::path nativeIOPath (const std::filesystem::path& path)
{
    if (path.empty()) return path;
   #if defined(_WIN32)
    if (path.native().compare (0, 4, L"\\\\?\\") == 0) return std::filesystem::path (path).make_preferred();
    auto absolute = std::filesystem::absolute (path).lexically_normal();
    const auto full = absolute.make_preferred().native();
    if (full.compare (0, 2, L"\\\\") == 0) return std::filesystem::path (L"\\\\?\\UNC\\" + full.substr (2));
    return std::filesystem::path (L"\\\\?\\" + full);
   #else
    return path;
   #endif
}

// The first folder on the way from root down to folder that is a symbolic link or
// a Windows junction, so what is in it may belong to someone else; empty when every
// one that exists is a folder of its own. root may itself be reached through a
// link. A folder that is not below root is returned as it is. On an error the
// folder that could not be looked at is returned.
inline std::filesystem::path linkedFolderBelow (const std::filesystem::path& root, const std::filesystem::path& folder,
                                                std::error_code& error)
{
    error.clear();
    const auto relative = folder.lexically_normal().lexically_relative (root.lexically_normal());
    if (relative.empty() || *relative.begin() == "..") return folder;
    auto level = root;
    for (const auto& name : relative)
    {
        level /= name;
        const auto type = std::filesystem::symlink_status (nativeIOPath (level), error).type();
        if (type == std::filesystem::file_type::not_found)
        {
            error.clear();
            return {};
        }
        if (error || type != std::filesystem::file_type::directory) return level;
    }
    return {};
}

inline std::string loadFileAsString (const std::filesystem::path& path)
{
    std::ifstream in (nativeIOPath (path), std::ios::binary);
    if (! in) return {};
    // libstdc++ throws when a read fails partway: EIO, a directory, or a /proc
    // file whose process has just been reaped.
    try
    {
        return std::string (std::istreambuf_iterator<char> (in), std::istreambuf_iterator<char>());
    }
    catch (const std::ios_base::failure&) { return {}; }
}

inline bool writeStringToFile (const std::filesystem::path& path, std::string_view text,
                               std::error_code* nativeError = nullptr)
{
    if (nativeError) nativeError->clear();
    const auto failed = [&]
    {
        if (nativeError) *nativeError = { errno ? errno : EIO, std::generic_category() };
        return false;
    };
    const auto ioPath = nativeIOPath (path);
    errno = 0;
    std::ofstream out (ioPath, std::ios::binary | std::ios::trunc);
    if (! out) return failed();
    errno = 0;
    out.write (text.data(), (std::streamsize) text.size());
    if (! out) return failed();
    errno = 0;
    out.flush();
    if (! out) return failed();
    errno = 0;
    out.close();
    return out ? true : failed();
}

inline std::int64_t fileSize (const std::filesystem::path& path) noexcept
{
    try
    {
        std::error_code ec;
        const auto sz = std::filesystem::file_size (nativeIOPath (path), ec);
        return ec ? 0 : (std::int64_t) sz;
    }
    catch (...) { return 0; }
}

// glob with '*' (any run) and '?' (one character), case-insensitive, matching
// JUCE. Names are UTF-8, so '?', and a '*' giving a character back, step over a
// whole sequence. A POSIX name may hold bytes that are not UTF-8; each of those
// is a character of its own.
inline bool matchesWildcard (std::string_view name, std::string_view pattern)
{
    const std::string n = text::toLowerCase (std::string (name));
    const std::string p = text::toLowerCase (std::string (pattern));
    const auto characterAt = [&n] (size_t i)
    {
        const auto lead = static_cast<unsigned char> (n[i]);
        const size_t length = lead >= 0xC2 && lead <= 0xDF ? 2 : lead >= 0xE0 && lead <= 0xEF ? 3
                            : lead >= 0xF0 && lead <= 0xF4 ? 4 : 1;
        if (length > n.size() - i) return size_t { 1 };
        for (size_t k = 1; k < length; ++k)
            if ((static_cast<unsigned char> (n[i + k]) & 0xC0) != 0x80) return size_t { 1 };
        return length;
    };
    size_t ni = 0, pi = 0, star = std::string::npos, mark = 0;
    while (ni < n.size())
    {
        if (pi < p.size() && p[pi] == '?')        { ni += characterAt (ni); ++pi; }
        else if (pi < p.size() && p[pi] == n[ni]) { ++ni; ++pi; }
        else if (pi < p.size() && p[pi] == '*')   { star = pi++; mark = ni; }
        else if (star != std::string::npos)       { pi = star + 1; mark += characterAt (mark); ni = mark; }
        else return false;
    }
    while (pi < p.size() && p[pi] == '*') ++pi;
    return pi == p.size();
}

// Walk a filesystem iterator without invoking its throwing operator++. Returning
// false from the visitor stops normally; a false result means construction or
// increment reported an error through ec.
template <typename Iterator, typename Visitor>
inline bool walkDirectoryEntries (Iterator iterator, std::error_code& ec, Visitor&& visitor)
{
    const Iterator end;
    while (! ec && iterator != end)
    {
        if (! visitor (*iterator))
            return true;
        iterator.increment (ec);
    }
    return ! ec;
}

inline std::vector<std::filesystem::path> findChildFiles (const std::filesystem::path& dir,
                                                          std::string_view wildcard,
                                                          bool recursive)
{
    namespace stdfs = std::filesystem;
    std::vector<stdfs::path> out;
    std::error_code ec;

    auto take = [&] (const stdfs::directory_entry& e)
    {
        if (e.is_regular_file (ec) && matchesWildcard (e.path().filename().u8string(), wildcard))
            out.push_back (e.path());
    };

    if (recursive)
        for (auto it = stdfs::recursive_directory_iterator (dir, ec);
             ! ec && it != stdfs::recursive_directory_iterator(); it.increment (ec))
            take (*it);
    else
        for (auto it = stdfs::directory_iterator (dir, ec);
             ! ec && it != stdfs::directory_iterator(); it.increment (ec))
            take (*it);

    return out;
}

// std::filesystem::file_time_type has no C++17 clock_cast; shift by the offset
// between the file clock's now and the system clock's now.
inline std::int64_t lastModificationTimeSecs (const std::filesystem::path& path) noexcept
{
    std::error_code ec;
    const auto ft = std::filesystem::last_write_time (path, ec);
    if (ec) return 0;
    const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration> (
        ft - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
    return (std::int64_t) std::chrono::system_clock::to_time_t (sys);
}

// JUCE hasFileExtension: case-insensitive, tolerant of a leading dot on either side.
// u8string, not string: on Windows string() converts to the ANSI code page and
// throws for a character it has no mapping for.
inline bool hasExtension (const std::filesystem::path& path, std::string_view ext)
{
    std::string a = text::toLowerCase (path.extension().u8string());   // ".wav"
    std::string b = text::toLowerCase (std::string (ext));           // "wav" or ".wav"
    if (! a.empty() && a[0] == '.') a.erase (0, 1);
    if (! b.empty() && b[0] == '.') b.erase (0, 1);
    return a == b;
}

// ---- Special-location helpers (JUCE File::getSpecialLocation equivalents) ----
// These map to no std::filesystem primitive. Paths mirror JUCE exactly so a
// migrated build still finds the same config/recent/session files JUCE wrote.
// Verified against juce_core/native/juce_Files_{linux,mac,windows}.
namespace detail
{
inline bool isXdgWhitespace (char c) noexcept
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

inline std::string trimBoth (std::string s)
{
    size_t b = 0, e = s.size();
    while (b < e && isXdgWhitespace (s[b])) ++b;
    while (e > b && isXdgWhitespace (s[e - 1])) --e;
    return s.substr (b, e - b);
}

inline std::string trimStart (std::string s)
{
    size_t b = 0;
    while (b < s.size() && isXdgWhitespace (s[b])) ++b;
    return s.substr (b);
}

// JUCE String::unquoted: drops one leading and one trailing quote independently.
inline std::string unquote (std::string s)
{
    if (s.empty()) return s;
    const size_t dropStart = (s.front() == '"' || s.front() == '\'') ? 1 : 0;
    const size_t dropEnd   = (s.back()  == '"' || s.back()  == '\'') ? 1 : 0;
    if (dropStart + dropEnd > s.size()) return {};
    return s.substr (dropStart, s.size() - dropStart - dropEnd);
}

inline std::string replaceAll (std::string s, const std::string& from, const std::string& to)
{
    if (from.empty()) return s;
    for (size_t pos = 0; (pos = s.find (from, pos)) != std::string::npos; pos += to.size())
        s.replace (pos, from.size(), to);
    return s;
}

#if defined(_WIN32)
struct CoTaskMemDeleter
{
    void operator() (wchar_t* value) const noexcept { ::CoTaskMemFree (value); }
};

inline std::filesystem::path knownFolderPath (REFKNOWNFOLDERID folderId)
{
    wchar_t* value = nullptr;
    if (FAILED (::SHGetKnownFolderPath (folderId, KF_FLAG_DEFAULT, nullptr, &value)))
        return {};

    const std::unique_ptr<wchar_t, CoTaskMemDeleter> owned (value);
    return std::filesystem::path (owned.get());
}
#endif

inline std::filesystem::path testSpecialLocation (const char* child)
{
 #if defined(DUSKSTUDIO_TESTS)
   #if defined(_WIN32)
    // Test-only UTF-16 override: Windows never consults the narrow CRT
    // environment for paths. Shipping builds compile this branch out.
    if (const wchar_t* root = ::_wgetenv (L"DUSKSTUDIO_TEST_SPECIAL_LOCATIONS_ROOT"))
        if (*root != L'\0')
            return std::filesystem::path (root) / std::filesystem::u8path (child);
   #else
    // The Dusk-named test flag has an explicit UTF-8 contract on POSIX.
    if (const char* root = std::getenv ("DUSKSTUDIO_TEST_SPECIAL_LOCATIONS_ROOT"))
        if (*root != '\0')
            return std::filesystem::u8path (root) / child;
   #endif
 #else
    (void) child;
 #endif
    return {};
}

#if defined(_WIN32)
inline std::filesystem::path windowsTempPath()
{
    std::vector<wchar_t> buffer (MAX_PATH + 1);
    for (;;)
    {
        const DWORD length = ::GetTempPathW ((DWORD) buffer.size(), buffer.data());
        if (length == 0) return {};
        if ((std::size_t) length < buffer.size())
        {
            const std::filesystem::path result (std::wstring (buffer.data(), length));
            return result.has_filename() ? result : result.parent_path();
        }
        buffer.resize ((std::size_t) length + 1);
    }
}
#endif
} // namespace detail

inline std::filesystem::path userHomeDir()
{
    if (const auto testPath = detail::testSpecialLocation ("Home"); ! testPath.empty())
        return testPath;
#if defined(_WIN32)
    // The Profile known folder comes from the account, not the environment, so
    // it would take a run with a private USERPROFILE back to the real one.
    if (const wchar_t* profile = ::_wgetenv (L"USERPROFILE"))
    {
        const std::filesystem::path path (profile);
        if (path.is_absolute()) return path;
    }
    return detail::knownFolderPath (FOLDERID_Profile);
#else
    if (const char* home = std::getenv ("HOME"))
        return std::filesystem::path (home);
    if (auto* pw = ::getpwuid (::getuid()))
        return std::filesystem::path (pw->pw_dir);
    return {};
#endif
}

inline std::filesystem::path resolveSessionPluginPath (const std::string& savedPath)
{
    auto path = std::filesystem::u8path (savedPath);
   #if ! defined(_WIN32)
    if (! savedPath.empty() && savedPath.front() == '~')
    {
        const auto slash = savedPath.find ('/');
        const auto user = savedPath.substr (1, slash == std::string::npos ? slash : slash - 1);
        std::filesystem::path home;
        if (user.empty())
            home = userHomeDir();
        else
        {
            const long bufferHint = ::sysconf (_SC_GETPW_R_SIZE_MAX);
            std::vector<char> buffer (bufferHint > 0 ? static_cast<std::size_t> (bufferHint) : 1024);
            struct passwd account {};
            struct passwd* result = nullptr;
            int lookupError = 0;
            while ((lookupError = ::getpwnam_r (user.c_str(), &account, buffer.data(), buffer.size(), &result))
                       == ERANGE && buffer.size() <= buffer.max_size() / 2)
                buffer.resize (buffer.size() * 2);
            if (lookupError == 0 && result != nullptr && result->pw_dir != nullptr)
                home = result->pw_dir;
        }
        if (! home.empty())
        {
            const auto suffix = savedPath.find_first_not_of ('/', slash);
            path = suffix == std::string::npos ? home : home / std::filesystem::u8path (savedPath.substr (suffix));
        }
    }
   #endif
    if (path.is_relative())
    {
        std::error_code error;
        auto absolute = absolutePathForInspection (path, error);
        if (error) return path;
        path = std::move (absolute);
    }
    path = path.lexically_normal();
    path.make_preferred();
    if (path.has_relative_path() && ! path.has_filename())
        path = path.parent_path();
    return path;
}

#if ! defined(_WIN32) && ! defined(__APPLE__)
// Replicates juce_core's resolveXDGFolder: parses ~/.config/user-dirs.dirs for a
// KEY=... line (KEY is the freedesktop name, NOT an env var), returns its dir if
// it exists, else the tilde-expanded fallback.
inline std::filesystem::path resolveXdgFolder (const std::string& key,
                                               const std::filesystem::path& fallback)
{
    const auto home = userHomeDir();
    if (home.empty()) return fallback;   // never open/build a CWD-relative path

    std::ifstream in (home / ".config" / "user-dirs.dirs");
    std::string line;
    while (std::getline (in, line))
    {
        const std::string trimmed = detail::trimStart (line);
        if (trimmed.rfind (key, 0) != 0) continue;

        const auto eq = trimmed.find ('=');
        if (eq == std::string::npos) continue;

        std::string value = detail::replaceAll (trimmed.substr (eq + 1), "$HOME", home.string());
        value = detail::unquote (detail::trimBoth (value));

        std::error_code ec;
        if (std::filesystem::is_directory (value, ec))
            return std::filesystem::path (value);
    }
    return fallback;
}
#endif

// JUCE File::userApplicationDataDirectory.
inline std::filesystem::path userConfigDir()
{
    if (const auto testPath = detail::testSpecialLocation ("Config"); ! testPath.empty())
        return testPath;
#if defined(_WIN32)
    return detail::knownFolderPath (FOLDERID_RoamingAppData);
#else
    const auto home = userHomeDir();
    if (home.empty()) return {};   // never build a CWD-relative config path
 #if defined(__APPLE__)
    return home / "Library";
 #else
    return resolveXdgFolder ("XDG_CONFIG_HOME", home / ".config");
 #endif
#endif
}

inline std::filesystem::path userDataDir()
{
    if (const auto testPath = detail::testSpecialLocation ("Data"); ! testPath.empty())
        return testPath;
#if defined(_WIN32)
    return detail::knownFolderPath (FOLDERID_LocalAppData);
#elif defined(__APPLE__)
    const auto home = userHomeDir();
    return home.empty() ? std::filesystem::path {} : home / "Library" / "Application Support";
#else
    if (const char* value = std::getenv ("XDG_DATA_HOME"))
    {
        const auto path = std::filesystem::u8path (value);
        if (path.is_absolute()) return path;
    }
    const auto home = userHomeDir();
    return home.empty() ? std::filesystem::path {} : home / ".local" / "share";
#endif
}

// JUCE File::userMusicDirectory.
inline std::filesystem::path userMusicDir()
{
    if (const auto testPath = detail::testSpecialLocation ("Music"); ! testPath.empty())
        return testPath;
#if defined(_WIN32)
    return detail::knownFolderPath (FOLDERID_Music);
#else
    const auto home = userHomeDir();
    if (home.empty()) return {};   // never build a CWD-relative music path
 #if defined(__APPLE__)
    return home / "Music";
 #else
    return resolveXdgFolder ("XDG_MUSIC_DIR", home / "Music");
 #endif
#endif
}

// JUCE File::userDocumentsDirectory, except that on macOS it follows $HOME:
// JUCE asks the OS for the home folder there and ignores the environment.
inline std::filesystem::path userDocumentsDir()
{
    if (const auto testPath = detail::testSpecialLocation ("Documents"); ! testPath.empty())
        return testPath;
#if defined(_WIN32)
    return detail::knownFolderPath (FOLDERID_Documents);
#else
    const auto home = userHomeDir();
    if (home.empty()) return {};
 #if defined(__APPLE__)
    return home / "Documents";
 #else
    return resolveXdgFolder ("XDG_DOCUMENTS_DIR", home / "Documents");
 #endif
#endif
}

// JUCE File::tempDirectory.
inline std::filesystem::path tempDir()
{
    if (const auto testPath = detail::testSpecialLocation ("Temp"); ! testPath.empty())
        return testPath;
#if defined(_WIN32)
    return detail::windowsTempPath();
#else
    if (const char* t = std::getenv ("TMPDIR")) return std::filesystem::path (t);
    return std::filesystem::path ("/tmp");
#endif
}

// The name carries the process id, so processes running side by side (ctest
// runs cases that way) never build the same one. A name that is taken - even
// by a directory another process is removing as we look, which reports as an
// error rather than as an existing directory - moves on to the next.
// Returns an empty path when no directory could be made, with the reason in `why`.
inline std::filesystem::path createUniqueTempDirectory (std::string_view prefix,
                                                         const std::filesystem::path& base = tempDir(),
                                                         std::error_code* why = nullptr)
{
    static std::atomic<std::uint64_t> sequence { 0 };
    const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
#if defined(_WIN32)
    const auto process = std::to_string ((unsigned long) GetCurrentProcessId());
#else
    const auto process = std::to_string ((long) ::getpid());
#endif

    std::error_code error;
    for (int attempt = 0; attempt < 128; ++attempt)
    {
        const auto ticket = sequence.fetch_add (1, std::memory_order_relaxed);
        const auto candidate = base / (std::string (prefix) + process + "-" + std::to_string (tick)
                                        + "-" + std::to_string (ticket));
#if defined(_WIN32)
        if (std::filesystem::create_directory (nativeIOPath (candidate), error)) return candidate;
        if (! error) error = std::make_error_code (std::errc::file_exists);
#else
        // Owner-only from the start: the directory sits in a shared temp root.
        if (::mkdir (candidate.c_str(), 0700) == 0) return candidate;
        error = { errno, std::generic_category() };
#endif
        if (error != std::errc::file_exists) break;
    }
    if (why != nullptr) *why = error;
    return {};
}

// JUCE File::currentExecutableFile.
inline std::filesystem::path currentExecutablePath()
{
#if defined(_WIN32)
    std::vector<wchar_t> buf (MAX_PATH);
    for (;;)
    {
        const DWORD n = GetModuleFileNameW (nullptr, buf.data(), (DWORD) buf.size());
        if (n == 0) return {};
        if (n < buf.size()) return std::filesystem::path (std::wstring (buf.data(), n));
        buf.resize (buf.size() * 2);   // truncated (n == size) - grow and retry
    }
#elif defined(__APPLE__)
    std::uint32_t size = 0;
    _NSGetExecutablePath (nullptr, &size);   // sets size to the required length
    std::vector<char> buf (size + 1, '\0');
    if (_NSGetExecutablePath (buf.data(), &size) != 0) return {};
    return std::filesystem::u8path (std::string (buf.data()));
#else
    std::vector<char> buf (4096);
    for (;;)
    {
        const auto n = ::readlink ("/proc/self/exe", buf.data(), buf.size());
        if (n < 0) return {};
        if ((std::size_t) n < buf.size())
            return std::filesystem::u8path (std::string (buf.data(), (std::size_t) n));
        buf.resize (buf.size() * 2);   // possibly truncated - grow and retry
    }
#endif
}
} // namespace dusk::fs
