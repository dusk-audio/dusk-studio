#include "JuceLv2TempFolders.h"

#include "../foundation/Fs.h"

#include <cerrno>
#include <string_view>
#include <system_error>
#include <utility>

#if ! defined(_WIN32)
 #include <fcntl.h>
 #include <pwd.h>
 #include <sys/file.h>
 #include <sys/stat.h>
 #include <unistd.h>
#endif

namespace duskstudio::lv2temp
{
namespace
{
constexpr std::string_view kPrefix = "temp_";
constexpr std::string_view kRecordSuffix = ".dusk-owner";

bool hasSuffix (const std::string& text, std::string_view suffix)
{
    return text.size() >= suffix.size()
        && text.compare (text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool ownedByThisUser (const std::filesystem::path& path)
{
   #if defined(_WIN32)
    (void) path;
    return true;
   #else
    struct stat info {};
    return ::lstat (path.c_str(), &info) == 0 && info.st_uid == ::geteuid();
   #endif
}

bool isMissing (const std::filesystem::path& path)
{
    std::error_code error;
    return std::filesystem::symlink_status (path, error).type() == std::filesystem::file_type::not_found;
}

// True once the folder is gone or turns out not to be one JUCE wrote, so the
// record may go too; false keeps the record for the next sweep to retry.
bool removeRecordedFolder (const std::filesystem::path& folder)
{
    if (isMissing (folder)) return true;
    if (! isSpecificationFolder (folder)) return true;
    std::error_code error;
    std::filesystem::remove_all (folder, error);
    return ! error && isMissing (folder);
}

#if defined(_WIN32)
HANDLE asHandle (std::intptr_t value) noexcept { return reinterpret_cast<HANDLE> (value); }

bool writeAll (HANDLE file, const std::string& text)
{
    DWORD written = 0;
    return ::WriteFile (file, text.data(), (DWORD) text.size(), &written, nullptr) != 0
        && written == (DWORD) text.size();
}

std::string readAll (HANDLE file)
{
    char buffer[256];
    DWORD bytes = 0;
    if (::ReadFile (file, buffer, (DWORD) sizeof (buffer), &bytes, nullptr) == 0) return {};
    return std::string (buffer, bytes);
}

// The file goes when its last handle closes, so no other process can open the
// name between the close and the removal.
void closeAndDelete (HANDLE file, const std::filesystem::path& path) noexcept
{
    FILE_DISPOSITION_INFO disposition { TRUE };
    const bool marked = ::SetFileInformationByHandle (file, FileDispositionInfo, &disposition,
                                                      (DWORD) sizeof (disposition)) != 0;
    ::CloseHandle (file);
    if (! marked) ::DeleteFileW (path.c_str());
}

// Opening the record without sharing succeeds only once no process holds it.
void sweepRecord (const std::filesystem::path& record, const std::string& folderName)
{
    const HANDLE file = ::CreateFileW (record.c_str(), GENERIC_READ | DELETE, 0, nullptr, OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    BY_HANDLE_FILE_INFORMATION info {};
    const bool plainFile = ::GetFileInformationByHandle (file, &info) != 0
        && (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0;
    if (! plainFile || readAll (file) != folderName
        || ! removeRecordedFolder (record.parent_path() / std::filesystem::u8path (folderName)))
    {
        ::CloseHandle (file);
        return;
    }
    closeAndDelete (file, record);
}
#else
bool writeAll (int fd, const std::string& text)
{
    std::size_t done = 0;
    while (done < text.size())
    {
        const auto bytes = ::write (fd, text.data() + done, text.size() - done);
        if (bytes < 0 && errno == EINTR) continue;
        if (bytes <= 0) return false;
        done += (std::size_t) bytes;
    }
    return true;
}

std::string readAll (int fd)
{
    char buffer[256];
    ssize_t bytes = -1;
    do bytes = ::pread (fd, buffer, sizeof (buffer), 0);
    while (bytes < 0 && errno == EINTR);
    return bytes > 0 ? std::string (buffer, (std::size_t) bytes) : std::string {};
}

bool lockExclusive (int fd, bool wait)
{
    int result = -1;
    do result = ::flock (fd, LOCK_EX | (wait ? 0 : LOCK_NB));
    while (result != 0 && errno == EINTR);
    return result == 0;
}

// flock belongs to the open file, not the process, so a record this process
// holds is as busy to its own sweep as to anyone else's. An owner writes the
// folder's name only once it holds the lock, so an empty record may be one
// still being made and is left alone.
void sweepRecord (const std::filesystem::path& record, const std::string& folderName)
{
    const int fd = ::open (record.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    struct stat info {};
    const bool ours = ::fstat (fd, &info) == 0 && S_ISREG (info.st_mode) && info.st_uid == ::geteuid();
    if (ours && lockExclusive (fd, false) && readAll (fd) == folderName
        && removeRecordedFolder (record.parent_path() / folderName))
        ::unlink (record.c_str());
    ::close (fd);
}
#endif
} // namespace

std::filesystem::path juceTempDirectory (const std::filesystem::path& executable)
{
   #if defined(__APPLE__)
    // JUCE asks the system for the home folder here, never $HOME.
    const auto stem = executable.stem();
    const auto* account = ::getpwuid (::getuid());
    if (stem.empty() || account == nullptr || account->pw_dir == nullptr) return {};
    return std::filesystem::path (account->pw_dir) / "Library" / "Caches" / stem;
   #else
    (void) executable;
    return dusk::fs::tempDir();
   #endif
}

std::filesystem::path juceTempDirectory()
{
    return juceTempDirectory (dusk::fs::currentExecutablePath());
}

bool isFolderName (const std::string& name)
{
    if (name.size() <= kPrefix.size() || name.size() > kPrefix.size() + 16
        || name.compare (0, kPrefix.size(), kPrefix) != 0) return false;
    for (auto i = kPrefix.size(); i < name.size(); ++i)
    {
        const char c = name[i];
        if (! ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == '_')) return false;
    }
    return true;
}

bool isSpecificationFolder (const std::filesystem::path& folder)
{
    namespace fs = std::filesystem;
    std::error_code error;
    if (! isFolderName (folder.filename().u8string())
        || ! fs::is_directory (fs::symlink_status (folder, error)) || ! ownedByThisUser (folder))
        return false;
    for (auto bundle = fs::directory_iterator (folder, error); ! error && bundle != fs::directory_iterator();
         bundle.increment (error))
    {
        if (! fs::is_directory (bundle->symlink_status (error)) || bundle->path().extension() != ".lv2")
            return false;
        for (auto file = fs::directory_iterator (bundle->path(), error); ! error && file != fs::directory_iterator();
             file.increment (error))
            if (! fs::is_regular_file (file->symlink_status (error)) || file->path().extension() != ".ttl")
                return false;
        if (error) return false;
    }
    return ! error;
}

std::vector<std::string> folderNames (const std::filesystem::path& directory)
{
    std::vector<std::string> found;
    if (! directory.is_absolute()) return found;
    std::error_code error;
    for (auto entry = std::filesystem::directory_iterator (directory, error);
         ! error && entry != std::filesystem::directory_iterator(); entry.increment (error))
    {
        auto name = entry->path().filename().u8string();
        std::error_code status;
        if (isFolderName (name) && std::filesystem::is_directory (entry->symlink_status (status)))
            found.push_back (std::move (name));
    }
    std::sort (found.begin(), found.end());
    return found;
}

std::filesystem::path recordFor (const std::filesystem::path& folder)
{
    return folder.parent_path() / std::filesystem::u8path (folder.filename().u8string() + std::string (kRecordSuffix));
}

void sweep (const std::filesystem::path& directory)
{
    if (! directory.is_absolute()) return;
    std::vector<std::pair<std::filesystem::path, std::string>> records;
    std::error_code error;
    for (auto entry = std::filesystem::directory_iterator (directory, error);
         ! error && entry != std::filesystem::directory_iterator(); entry.increment (error))
    {
        const auto name = entry->path().filename().u8string();
        if (! hasSuffix (name, kRecordSuffix)) continue;
        auto folderName = name.substr (0, name.size() - kRecordSuffix.size());
        if (isFolderName (folderName)) records.emplace_back (entry->path(), std::move (folderName));
    }
    for (const auto& [record, folderName] : records) sweepRecord (record, folderName);
}

BuildLock::BuildLock (const std::filesystem::path& requested)
{
    namespace fs = std::filesystem;
    if (! requested.is_absolute()) return;
    const auto input = dusk::fs::nativeIOPath (requested);
    std::error_code error;
    fs::create_directories (input, error);
    if (error) return;
    directory = dusk::fs::nativeIOPath (fs::canonical (input, error));
    if (error) return;

    // Keep the lock file itself so a waiter and the next opener always lock
    // the same file. The OS releases the lock when the handle closes.
   #if defined(_WIN32)
    const auto path = directory / ".dusk-lv2-build.lock";
    const HANDLE file = ::CreateFileW (path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    BY_HANDLE_FILE_INFORMATION info {};
    OVERLAPPED position {};
    const bool regular = ::GetFileInformationByHandle (file, &info) != 0
        && (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0;
    if (! regular || ::LockFileEx (file, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &position) == 0)
    {
        ::CloseHandle (file);
        return;
    }
    handle = reinterpret_cast<std::intptr_t> (file);
   #else
    const auto path = directory / (".dusk-lv2-build-" + std::to_string (::geteuid()) + ".lock");
    const int fd = ::open (path.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    struct stat info {};
    const bool ours = ::fstat (fd, &info) == 0 && S_ISREG (info.st_mode) && info.st_uid == ::geteuid();
    if (! ours || ! lockExclusive (fd, true))
    {
        ::close (fd);
        return;
    }
    handle = fd;
   #endif
}

BuildLock::~BuildLock()
{
    if (! held()) return;
   #if defined(_WIN32)
    const HANDLE file = asHandle (handle);
    OVERLAPPED position {};
    ::UnlockFileEx (file, 0, 1, 0, &position);
    ::CloseHandle (file);
   #else
    ::close (static_cast<int> (handle));
   #endif
}

OwnedFolder::OwnedFolder (const std::filesystem::path& folder)
{
    const auto path = recordFor (folder);
    const auto name = folder.filename().u8string();
   #if defined(_WIN32)
    const HANDLE file = ::CreateFileW (path.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr,
                                       CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    if (! writeAll (file, name))
    {
        closeAndDelete (file, path);
        return;
    }
    handle = reinterpret_cast<std::intptr_t> (file);
   #else
    const int fd = ::open (path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    if (! lockExclusive (fd, true) || ! writeAll (fd, name))
    {
        ::unlink (path.c_str());
        ::close (fd);
        return;
    }
    handle = fd;
   #endif
    record = path;
}

OwnedFolder::~OwnedFolder() { release(); }

OwnedFolder::OwnedFolder (OwnedFolder&& other) noexcept
    : record (std::move (other.record)), handle (std::exchange (other.handle, -1))
{
}

OwnedFolder& OwnedFolder::operator= (OwnedFolder&& other) noexcept
{
    if (this != &other)
    {
        release();
        record = std::move (other.record);
        handle = std::exchange (other.handle, -1);
    }
    return *this;
}

void OwnedFolder::release() noexcept
{
    if (handle == -1) return;
   #if defined(_WIN32)
    closeAndDelete (asHandle (handle), record);
   #else
    ::unlink (record.c_str());
    ::close ((int) handle);
   #endif
    handle = -1;
    record.clear();
}
} // namespace duskstudio::lv2temp
