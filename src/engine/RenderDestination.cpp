#include "RenderDestination.h"

#include "../foundation/Fs.h"

#include <array>
#include <cstring>
#include <system_error>
#include <utility>

#if ! defined(_WIN32)
 #include <fcntl.h>
 #include <sys/stat.h>
 #include <unistd.h>
#endif

namespace duskstudio
{
// Tells a file from another as long and as old as it is, such as a second stem of one
// render on a drive that keeps whole seconds. By the number the drive has for it, which
// is given to another file once the first is gone, and which FAT and exFAT make up and
// change when they please. Neither happens to a file that is open, so outside Windows
// this keeps it open, without reading it.
class RenderDestination::Existing::Identity
{
public:
    static std::shared_ptr<const Identity> of (const std::filesystem::path& file)
    {
        auto identity = std::make_shared<Identity>();
        // A drive that has another number for it a moment later has none to compare.
        const auto again = std::make_shared<Identity>();
        if (! identity->read (file) || ! again->read (file) || ! identity->same (*again)) return {};
        return identity;
    }

    Identity() = default;
    Identity (const Identity&) = delete;
    Identity& operator= (const Identity&) = delete;

    bool same (const Identity& other) const { return number == other.number; }

   #if defined(_WIN32)
private:
    bool read (const std::filesystem::path& file)
    {
        const auto handle = CreateFileW (file.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return false;
        FILE_ID_INFO info {};
        const bool known = GetFileInformationByHandleEx (handle, FileIdInfo, &info, sizeof (info)) != 0;
        CloseHandle (handle);
        if (! known) return false;
        number[0] = info.VolumeSerialNumber;
        static_assert (sizeof (info.FileId.Identifier) == 2 * sizeof (number[0]));
        std::memcpy (number.data() + 1, info.FileId.Identifier, sizeof (info.FileId.Identifier));
        return true;
    }
   #else
    ~Identity() { if (held >= 0) ::close (held); }

private:
    bool read (const std::filesystem::path& file)
    {
       #if defined(__linux__)
        held = ::open (file.c_str(), O_PATH | O_CLOEXEC);
       #elif defined(__APPLE__)
        held = ::open (file.c_str(), O_EVTONLY | O_NONBLOCK | O_CLOEXEC);
       #else
        held = ::open (file.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
       #endif
        struct stat info {};
        if (held < 0 || ::fstat (held, &info) != 0) return false;
        number = { static_cast<std::uint64_t> (info.st_dev), static_cast<std::uint64_t> (info.st_ino), 0 };
        return true;
    }

    int held = -1;
   #endif
    std::array<std::uint64_t, 3> number {};
};

bool RenderDestination::Existing::operator== (const Existing& other) const
{
    return location == other.location && size == other.size && modified == other.modified
        && (identity == nullptr || other.identity == nullptr || identity->same (*other.identity));
}

RenderDestination::RenderDestination (std::filesystem::path chosen)
    : file (std::move (chosen)), replaces (existingAt (file))
{}

std::optional<RenderDestination::Existing> RenderDestination::existingAt (const std::filesystem::path& path)
{
    auto reached = dusk::fs::nativeIOPath (path);
    std::error_code error;
    if (! std::filesystem::is_regular_file (reached, error)) return std::nullopt;

    Existing existing;
    existing.location = std::filesystem::canonical (reached, error);
    if (error) return std::nullopt;
    reached = dusk::fs::nativeIOPath (existing.location);
    existing.size = std::filesystem::file_size (reached, error);
    if (error) return std::nullopt;
    existing.modified = std::filesystem::last_write_time (reached, error);
    if (error) return std::nullopt;
    existing.identity = Existing::Identity::of (reached);
    return existing;
}

bool RenderDestination::sameName (const std::filesystem::path& a, const std::filesystem::path& b)
{
    if (a == b) return true;
    const auto first = dusk::fs::nativeIOPath (a), second = dusk::fs::nativeIOPath (b);
    std::error_code error;
    if (! std::filesystem::equivalent (first, second, error)) return false;
    return std::filesystem::hard_link_count (first, error) == 1
        || std::filesystem::canonical (first, error) == std::filesystem::canonical (second, error);
}
} // namespace duskstudio
