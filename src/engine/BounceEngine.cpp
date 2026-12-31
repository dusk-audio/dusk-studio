#include "BounceEngine.h"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <system_error>
#include <thread>
#include <vector>
#include "AudioEngine.h"
#include "LameMp3Writer.h"
#include "MasteringPlayer.h"
#include "../foundation/AtomicFile.h"
#include "../foundation/FolderRoute.h"
#include "../foundation/MessageThread.h"
#include "../session/Session.h"
#include "../session/UnreferencedAudio.h"
#include "audiofile/FileWriter.h"
#include "audiofile/ThreadedFileWriter.h"
#include "audiofile/WriterDrainPool.h"

#if defined (_WIN32)
 #include <aclapi.h>
 #include <sddl.h>
#elif defined (__linux__)
 #include <sys/xattr.h>
#elif defined (__APPLE__)
 #include <copyfile.h>
#endif

namespace duskstudio
{
namespace
{
struct ScopedOfflineRender
{
    explicit ScopedOfflineRender (AudioEngine& e) noexcept
        : engine (e), savedLoop (e.getTransport().isLoopEnabled())
    {
        engine.setOfflineRenderActive (true);
        engine.getTransport().setLoopEnabled (false);
    }
    ~ScopedOfflineRender() { restore(); }
    void restore() noexcept
    {
        if (! active) return;
        engine.getTransport().setLoopEnabled (savedLoop);
        engine.setOfflineRenderActive (false);
        active = false;
    }
    AudioEngine& engine;
    const bool savedLoop;
    bool active = true;
};

std::error_code replacementAccess (const std::filesystem::path& path)
{
    std::error_code error;
    if (! std::filesystem::is_regular_file (path, error))
        return error ? error : std::make_error_code (std::errc::invalid_argument);
   #if defined (_WIN32)
    const auto handle = CreateFileW (path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return { static_cast<int> (GetLastError()), std::system_category() };
    CloseHandle (handle);
   #else
    if (::access (path.c_str(), W_OK) != 0) return { errno, std::generic_category() };
   #endif
    return {};
}

#if defined (_WIN32)
constexpr SECURITY_INFORMATION kFileAccessFields = OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION
                                                 | DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION;

struct WindowsFileAccess
{
    std::unique_ptr<void, decltype (&LocalFree)> descriptor { nullptr, &LocalFree };
    PSID owner = nullptr, group = nullptr;
    PACL acl = nullptr, label = nullptr;
    BOOL aclPresent = FALSE;
    SECURITY_DESCRIPTOR_CONTROL control = 0;

    DWORD read (const std::filesystem::path& path)
    {
        PSECURITY_DESCRIPTOR nativeDescriptor = nullptr;
        const auto result = GetNamedSecurityInfoW (path.c_str(), SE_FILE_OBJECT, kFileAccessFields,
                                                  &owner, &group, &acl, &label, &nativeDescriptor);
        descriptor.reset (nativeDescriptor);
        if (result != ERROR_SUCCESS) return result;
        DWORD revision = 0;
        BOOL defaulted = FALSE;
        if (! GetSecurityDescriptorControl (descriptor.get(), &control, &revision)
            || ! GetSecurityDescriptorDacl (descriptor.get(), &aclPresent, &acl, &defaulted))
            return GetLastError();
        return ERROR_SUCCESS;
    }
};

bool sameFileSid (PSID a, PSID b)
{
    return a == b || (a != nullptr && b != nullptr && EqualSid (a, b));
}

bool sameFileAcl (PACL a, PACL b)
{
    if (a == b) return true;
    if (a == nullptr || b == nullptr || a->AceCount != b->AceCount) return false;
    for (DWORD i = 0; i < a->AceCount; ++i)
    {
        void* first = nullptr;
        void* second = nullptr;
        if (! GetAce (a, i, &first) || ! GetAce (b, i, &second)) return false;
        const auto size = static_cast<const ACE_HEADER*> (first)->AceSize;
        if (size != static_cast<const ACE_HEADER*> (second)->AceSize || std::memcmp (first, second, size) != 0)
            return false;
    }
    return true;
}

bool sameFileDacl (const WindowsFileAccess& a, const WindowsFileAccess& b)
{
    return a.aclPresent == b.aclPresent && ((a.control ^ b.control) & SE_DACL_PROTECTED) == 0
        && sameFileAcl (a.acl, b.acl);
}

std::error_code createPrivateFile (const std::filesystem::path& path)
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (! ConvertStringSecurityDescriptorToSecurityDescriptorW (L"D:P(A;;FA;;;OW)(A;;FA;;;SY)", SDDL_REVISION_1,
                                                                &descriptor, nullptr))
        return { static_cast<int> (GetLastError()), std::system_category() };
    const std::unique_ptr<void, decltype (&LocalFree)> cleanup (descriptor, &LocalFree);
    SECURITY_ATTRIBUTES access { sizeof (SECURITY_ATTRIBUTES), descriptor, FALSE };
    const auto handle = CreateFileW (path.c_str(), GENERIC_WRITE, 0, &access, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return { static_cast<int> (GetLastError()), std::system_category() };
    CloseHandle (handle);
    return {};
}
#endif

std::error_code copyAccessPermissions (const std::filesystem::path& source,
                                       const std::filesystem::path& temporary)
{
   #if defined (_WIN32)
    WindowsFileAccess original;
    auto status = original.read (source);
    if (status == ERROR_NOT_SUPPORTED || status == ERROR_INVALID_FUNCTION) return {};
    if (status != ERROR_SUCCESS) return { static_cast<int> (status), std::system_category() };
    WindowsFileAccess staged;
    status = staged.read (temporary);
    if (status != ERROR_SUCCESS) return { static_cast<int> (status), std::system_category() };

    SECURITY_INFORMATION changes = 0;
    if (! sameFileDacl (original, staged)) changes |= DACL_SECURITY_INFORMATION;
    if (! sameFileSid (original.owner, staged.owner)) changes |= OWNER_SECURITY_INFORMATION;
    if (! sameFileSid (original.group, staged.group)) changes |= GROUP_SECURITY_INFORMATION;
    if (! sameFileAcl (original.label, staged.label)) changes |= LABEL_SECURITY_INFORMATION;
    if (changes == 0) return {};
    // SetNamedSecurityInfo would work out the inherited entries again from the
    // folder, which doubles, adds or drops some. This stores them as they are, and
    // the inheritance markers of the two lists when asked to.
    const auto markers = ((original.control & SE_DACL_AUTO_INHERITED) != 0 ? SE_DACL_AUTO_INHERIT_REQ : 0)
                       | ((original.control & SE_SACL_AUTO_INHERITED) != 0 ? SE_SACL_AUTO_INHERIT_REQ : 0);
    if (! SetSecurityDescriptorControl (original.descriptor.get(), SE_DACL_AUTO_INHERIT_REQ | SE_SACL_AUTO_INHERIT_REQ,
                                        static_cast<SECURITY_DESCRIPTOR_CONTROL> (markers))
        || ! SetFileSecurityW (temporary.c_str(), changes, original.descriptor.get()))
        return { static_cast<int> (GetLastError()), std::system_category() };

    WindowsFileAccess applied;
    status = applied.read (temporary);
    if (status != ERROR_SUCCESS) return { static_cast<int> (status), std::system_category() };
    // A file server can keep less than it was given.
    if (! sameFileSid (original.owner, applied.owner) || ! sameFileSid (original.group, applied.group)
        || ! sameFileDacl (original, applied) || ! sameFileAcl (original.label, applied.label))
        return std::make_error_code (std::errc::permission_denied);
   #else
    struct stat existing {}, staged {};
    if (::stat (source.c_str(), &existing) != 0 || ::stat (temporary.c_str(), &staged) != 0)
        return { errno, std::generic_category() };
    if ((existing.st_uid != staged.st_uid || existing.st_gid != staged.st_gid)
        && ::chown (temporary.c_str(), existing.st_uid, existing.st_gid) != 0)
        return { errno, std::generic_category() };
    if (::chmod (temporary.c_str(), existing.st_mode & 0777) != 0)
        return { errno, std::generic_category() };

    #if defined (__linux__)
    static constexpr const char* attribute = "system.posix_acl_access";
    const auto size = ::getxattr (source.c_str(), attribute, nullptr, 0);
    if (size < 0)
    {
        if (errno == EOPNOTSUPP) return {};
        if (errno != ENODATA) return { errno, std::generic_category() };
        if (::removexattr (temporary.c_str(), attribute) != 0 && errno != ENODATA && errno != EOPNOTSUPP)
            return { errno, std::generic_category() };
        return {};
    }
    std::vector<std::uint8_t> acl (static_cast<std::size_t> (size));
    const auto actual = ::getxattr (source.c_str(), attribute, acl.data(), acl.size());
    if (actual < 0) return { errno, std::generic_category() };
    if (actual != size) return std::make_error_code (std::errc::resource_unavailable_try_again);
    if (::setxattr (temporary.c_str(), attribute, acl.data(), acl.size(), 0) != 0)
        return { errno, std::generic_category() };
    #elif defined (__APPLE__)
    if (::copyfile (source.c_str(), temporary.c_str(), nullptr, COPYFILE_ACL) != 0)
        return { errno, std::generic_category() };
    #endif
   #endif
    return {};
}

// Why no render can start while something it would play is still loading, or
// null. Message thread.
const char* loadingRefusal (const AudioEngine& engine)
{
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    if (engine.multisampleLoadsAwaitDevice())
        return "Soundfonts cannot finish loading with no audio device open. Open Settings \xE2\x86\x92 Audio and select a device, then render again.";
    if (engine.hasPendingMultisampleLoads())
        return "Wait for soundfont loading to finish, then render again.";
   #endif
    return engine.hasPendingPluginLoads() ? "Wait for plug-in loading to finish, then render again." : nullptr;
}
} // namespace

// A render on its way to `destination`, in a folder of its own beside it.
struct BounceEngine::StagedRender
{
    std::filesystem::path chosen, destination, folder, file;
    std::optional<RenderDestination::Existing> previous;

    StagedRender() = default;
    StagedRender (const StagedRender&) = delete;
    StagedRender& operator= (const StagedRender&) = delete;

    // A previous file that could not be put back keeps the folder: a folder
    // that is not empty is not removed.
    ~StagedRender()
    {
        if (folder.empty()) return;
        std::error_code ignored;
        std::filesystem::remove (dusk::fs::nativeIOPath (file), ignored);
        std::filesystem::remove (dusk::fs::nativeIOPath (folder), ignored);
    }

    std::filesystem::path target() const { return dusk::fs::nativeIOPath (destination); }
    std::filesystem::path setAside() const { return dusk::fs::nativeIOPath (folder / "previous"); }

    // Whether the render may take the target's place. Gives it the target's
    // permissions.
    std::error_code prepareToPublish()
    {
        if (! previous) return {};
        // A link the user chose can come to lead elsewhere while its old target stays.
        if (const auto now = RenderDestination::existingAt (chosen); now != previous)
        {
            std::error_code unknown, targetUnknown;
            const bool taken = std::filesystem::exists (dusk::fs::nativeIOPath (chosen), unknown)
                            || std::filesystem::exists (target(), targetUnknown);
            if (taken || unknown || targetUnknown) return std::make_error_code (std::errc::file_exists);
            // Deleted while the render ran, so the name is free: its own again, for a
            // link that went with the file. One that is a link now has to lead where
            // the render was allowed to go.
            const auto free = dusk::fs::routeOf (chosen).end;
            std::error_code ignored;
            if (std::filesystem::is_symlink (std::filesystem::symlink_status (dusk::fs::nativeIOPath (chosen), ignored))
                && (free.filename() != destination.filename()
                    || ! std::filesystem::equivalent (dusk::fs::nativeIOPath (free.parent_path()),
                                                      target().parent_path(), ignored)))
                return std::make_error_code (std::errc::file_exists);
            previous.reset();
            destination = free;
            return {};
        }
        const auto error = replacementAccess (target());
        return error ? error : copyAccessPermissions (target(), dusk::fs::nativeIOPath (file));
    }

    // One rename replaces one file whole. In a set, the file it replaces is
    // set aside instead, so takeBack() can undo it if a later one fails.
    std::error_code publish (bool inSet)
    {
        std::error_code error;
        if (previous && ! inSet)
        {
            std::filesystem::rename (dusk::fs::nativeIOPath (file), target(), error);
            return error;
        }
        if (previous) std::filesystem::rename (target(), setAside(), error);
        if (! error && ! dusk::fs::publishNewFile (file, destination, error) && previous)
        {
            // Nothing here is the render's, so a file that has taken the name
            // keeps it, and the previous one stays in the folder.
            std::error_code ignored;
            dusk::fs::publishNewFile (setAside(), destination, ignored);
        }
        return error;
    }

    void takeBack()
    {
        std::error_code ignored;
        if (previous) std::filesystem::rename (setAside(), target(), ignored);
        else          std::filesystem::remove (target(), ignored);
    }

    // An NFS server keeps a file someone has open, and with it the folder.
    void dropPrevious()
    {
        previous.reset();
        std::error_code ignored;
        std::filesystem::remove (setAside(), ignored);
    }
};

bool BounceEngine::anyHardwareInsertActive (const AudioEngine& engine)
{
    return anyHardwareInsertActive (engine.getSession(),
        [&engine] (int track)
        {
            return engine.getChannelStrip (track).insertMode.load (std::memory_order_acquire)
                == ChannelStrip::kInsertHardware;
        },
        [&engine] (int lane, int slot)
        {
            return engine.getAuxLaneStrip (lane).insertMode[(size_t) slot].load (std::memory_order_acquire)
                == AuxLaneStrip::kInsertHardware;
        });
}

BounceEngine::BounceEngine (AudioEngine& e, Session& s, OfflineRenderQuality quality) noexcept
    : juce::Thread ("Dusk Studio bounce"), engine (e), session (s),
      renderOversamplingFactor (quality == OfflineRenderQuality::MatchPlayback ? 0 : 4)
{}

BounceEngine::~BounceEngine()
{
    cancel();
    stopThread (5000);
    releaseAssetRenderPause();
    releaseEngine();
}

bool BounceEngine::claimEngine()
{
    // A take has no region until Stop. Detaching now would commit it after
    // the render had already measured the timeline.
    if (engine.getRecordManager().isActive() || engine.getTransport().isRecording())
    {
        setError ("Stop recording before rendering.");
        return false;
    }
    if (! engine.claimRender())
    {
        setError ("Another render is running. Finish or cancel it first.");
        return false;
    }
    engineClaimed.store (true, std::memory_order_release);
    return true;
}

bool BounceEngine::takeEngineOffline()
{
    return runOnMessageThread ([this]
    {
        engine.detachAudioCallback();
        engine.settleStripSettings();
        for (int t = 0; t < Session::kNumTracks; ++t) engine.getChannelStrip (t).expectInsert (true);
        for (int a = 0; a < Session::kNumAuxLanes; ++a) engine.getAuxLaneStrip (a).expectInserts (true);
        engine.setRenderOversamplingOverride (renderOversamplingFactor);
        engine.prepareForSelfTest (renderSampleRate, renderBlockSize);
        // What live playing could not read is not the render's.
        for (int t = 0; t < Session::kNumTracks; ++t)
            engine.getChannelStrip (t).startRender();
    });
}

bool BounceEngine::audioLost()
{
    const auto insertLost = [this] (hosting::InsertLoss loss, const char* where, int index)
    {
        if (loss == hosting::InsertLoss::none) return false;
        setError ("The plug-in on " + std::string (where) + ' ' + std::to_string (index + 1)
                  + (loss == hosting::InsertLoss::files
                         ? " could not find every file it uses. Put the files back and open the session again, "
                           "or render again to go without them."
                         : " stopped during the render. Load it again, or bypass or remove it to render without it."));
        return true;
    };
    // A freeze prints its track before the sends.
    for (int a = 0; a < Session::kNumAuxLanes && renderMode != Mode::FreezeTrack; ++a)
        if (insertLost (engine.getAuxLaneStrip (a).insertLoss(), "aux", a)) return true;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto& strip = engine.getChannelStrip (t);
        if (insertLost (strip.insertLoss(), "track", t)) return true;
        const bool sample = strip.soundfontFailuresSinceMark() != 0;
        if (! sample && strip.takeFailuresSinceMark() == 0) continue;
        setError ((sample ? "A sample of the soundfont on track " : "An audio file on track ")
                  + std::to_string (t + 1) + " could not be read. "
                  "Check that the drive holding its files is connected, "
                  + (sample ? "choose Reload in the soundfont's editor, " : "") + "then render again.");
        return true;
    }
    return false;
}

void BounceEngine::releaseEngine() noexcept
{
    if (engineClaimed.exchange (false, std::memory_order_acq_rel))
        engine.releaseRender();
}

void BounceEngine::finishRun (bool succeeded)
{
    releaseEngine();
    rendering.store (false, std::memory_order_release);
    if (onFinished) onFinished (succeeded, getLastError());
}

void BounceEngine::holdAssetRenderPause() noexcept
{
    if (! pauseHeld.exchange (true, std::memory_order_acq_rel))
        engine.setAssetRenderActive (true);
}

void BounceEngine::releaseAssetRenderPause() noexcept
{
    if (pauseHeld.exchange (false, std::memory_order_acq_rel))
        engine.setAssetRenderActive (false);
}

bool BounceEngine::runOnMessageThread (std::function<void()> fn)
{
    auto* mm = juce::MessageManager::getInstanceWithoutCreating();
    if (mm == nullptr || mm->isThisTheMessageThread())
    {
        fn();
        return true;
    }

    // The queued lambda owns the sync state and fn. fn captures this, so an
    // abandoned message must never run it: after ~BounceEngine the capture is
    // dangling. The abandoned flag is decisive because the queued lambda and
    // every ~BounceEngine path run on the message thread (serialized), and the
    // worker's store below is published to the message thread by the dtor's
    // stopThread join.
    struct Sync { juce::WaitableEvent done; std::atomic<bool> abandoned { false }; };
    auto sync = std::make_shared<Sync>();
    const bool posted = dusk::callAsync ([sync, fn = std::move (fn)]
    {
        if (! sync->abandoned.load (std::memory_order_acquire))
            fn();
        sync->done.signal();
    });

    if (! posted)
    {
        // The queue rejected the post (message manager quitting): the lambda
        // will never run and never signal, so don't wait on it. fn did not run.
        sync->abandoned.store (true, std::memory_order_release);
        return false;
    }

    while (! sync->done.wait (50))
        if (threadShouldExit())
        {
            // App shutdown: don't block ~BounceEngine's stopThread join.
            sync->abandoned.store (true, std::memory_order_release);
            return false;
        }
    return true;
}

void BounceEngine::watchPlayback() noexcept
{
    playedUpTo = engine.getTransport().getPlayhead();
    playerRevision = engine.getMasteringPlayer().getControlRevision();
}

bool BounceEngine::playbackUndisturbed() const noexcept
{
    if (renderMode == Mode::MasteringChain)
        return engine.getStage() == AudioEngine::Stage::Mastering
            && engine.getMasteringPlayer().getControlRevision() == playerRevision;
    const auto& transport = engine.getTransport();
    return engine.getStage() == AudioEngine::Stage::Mixing
        && transport.isPlaying() && transport.getPlayhead() == playedUpTo;
}

bool BounceEngine::processOfflineBlock (
    const float* const* inputChannelData,
    int numInputChannels,
    float* const* outputChannelData,
    int numOutputChannels,
    int numSamples,
    const device::CallbackContext& context)
{
    // Ceiling exists only to fail a truly wedged gate; sized well past any
    // legitimate suspend (plugin instantiation, consolidate file I/O).
    constexpr int kMaxGateRetries = 60000;
    auto offlineContext = context;
    offlineContext.offlineRender = true;
    offlineContext.renderCancelled = &cancelRequested;
    int gateRetries = 0;
    while (! cancelRequested.load (std::memory_order_relaxed))
    {
        if (engine.getStage() == AudioEngine::Stage::Mastering
            && ! engine.getMasteringPlayer().primeOfflineBlock (numSamples))
        {
            setError ("Cannot read the mastering source for offline export");
            return false;
        }
        engine.getPlaybackEngine().primeAt (engine.getTransport().getPlayhead());
        const auto gatedBefore = engine.getGatedBlockCount();
        engine.audioDeviceIOCallback (inputChannelData,
                                      numInputChannels,
                                      outputChannelData,
                                      numOutputChannels,
                                      numSamples,
                                      offlineContext);
        if (engine.getGatedBlockCount() == gatedBefore)
        {
            playedUpTo += numSamples;
            // Asked first: moved playback also reads where nothing is ready.
            if (playbackUndisturbed()) return ! audioLost();
            setError ("Playback was stopped or moved during the render");
            return false;
        }

        if (cancelRequested.load (std::memory_order_relaxed))
            return false;

        if (++gateRetries >= kMaxGateRetries)
        {
            const auto diagnostic =
                "Offline render aborted: AudioEngine process gate "
                "(processingSuspended=true) remained stuck for "
                + std::to_string (gateRetries) + " retries";
            std::fprintf (stderr, "[Dusk Studio/BounceEngine] %s\n",
                          diagnostic.c_str());
            {
                const std::lock_guard<std::mutex> lock (lastErrorLock);
                lastError = diagnostic;
            }
            return false;
        }

        juce::Thread::sleep (1);
    }
    return false;
}

std::unique_ptr<dusk::audio::IFileWriteSink>
BounceEngine::makeStagedWriter (const RenderDestination& destination, std::string& errOut,
                                std::vector<StagedRender>& renders, std::size_t index) const
{
    const auto refuse = [&] (const std::string& why)
    {
        errOut = "Could not write " + destination.file.filename().u8string() + ": " + why;
        return nullptr;
    };

    std::error_code error;
    auto& staged = renders[index];
    staged.chosen = destination.file;
    staged.previous = RenderDestination::existingAt (destination.file);
    staged.destination = staged.previous ? staged.previous->location : staged.chosen;
    const auto taken = std::make_error_code (std::errc::file_exists).message();
    if (! staged.previous)
    {
        if (std::filesystem::exists (staged.target(), error)) return refuse (taken);
        if (std::filesystem::is_symlink (staged.target(), error))
            return refuse ("it is a link to a file that is not there");
    }
    else
    {
        if (! destination.replaces) return refuse (taken);
        if (staged.previous != destination.replaces)
            return refuse ("the file there has changed since you chose it");
        error = replacementAccess (staged.target());
        if (error) return refuse (error.message());
        if (renderMode == Mode::MasteringChain
            && std::filesystem::equivalent (staged.target(), dusk::fs::nativeIOPath (masteringSource), error))
            return refuse ("it is the mix the master is rendered from");
        if (std::any_of (trackAudio.begin(), trackAudio.end(), [&] (const auto& file)
                         { return RenderDestination::sameName (staged.destination, file); }))
            return refuse ("a track of this session plays it");
        for (std::size_t i = 0; i < index; ++i)
            if (renders[i].previous && RenderDestination::sameName (renders[i].destination, staged.destination))
                return refuse ("it leads to the same file as " + renders[i].file.filename().u8string());
    }
    staged.folder = dusk::fs::createUniqueTempDirectory (".dusk-render-", staged.destination.parent_path(), &error);
    if (staged.folder.empty()) return refuse (error.message());
    staged.file = staged.folder / destination.file.filename();
    const auto temporary = dusk::fs::nativeIOPath (staged.file);
   #if defined (_WIN32)
    // Inherited access could let someone keep a read handle after the DACL changes.
    if (staged.previous)
    {
        error = createPrivateFile (temporary);
        if (! error) error = copyAccessPermissions (staged.target(), temporary);
        if (error) return refuse (error.message());
    }
   #endif
    return makeWriter (temporary, errOut);
}

std::string BounceEngine::publish (std::vector<StagedRender>& renders)
{
    const auto refuse = [] (const StagedRender& render, const std::error_code& why)
    {
        return "Could not replace " + render.chosen.filename().u8string() + ": " + why.message();
    };

    for (auto& render : renders)
        if (const auto error = render.prepareToPublish())
            return refuse (render, error);

    const bool inSet = renders.size() > 1;
    for (std::size_t i = 0; i < renders.size(); ++i)
        if (const auto error = renders[i].publish (inSet))
        {
            for (auto published = i; published-- > 0;) renders[published].takeBack();
            return refuse (renders[i], error);
        }
    output.replaces.reset();
    for (auto& stem : stemTargets) stem.replaces.reset();
    for (auto& render : renders) render.dropPrevious();
    return {};
}

bool BounceEngine::finishRenders (std::vector<StagedRender>& renders, bool succeeded)
{
    std::string error;
    if (cancelRequested.load (std::memory_order_relaxed)) error = kCancelledError;
    else if (succeeded)                                   error = publish (renders);
    renders.clear();
    if (error.empty()) return succeeded;

    const std::lock_guard<std::mutex> lock (lastErrorLock);
    lastError = std::move (error);
    return false;
}

std::unique_ptr<dusk::audio::IFileWriteSink>
BounceEngine::makeWriter (const std::filesystem::path& path, std::string& errOut) const
{
    static constexpr int kNumChannels = 2;   // bounce is always stereo
    const auto before = RenderDestination::existingAt (path);

    std::string whyNot, message;
    if (renderFormat == Format::Mp3)
    {
        errno = 0;
        auto writer = std::make_unique<LameMp3Writer> (path, renderSampleRate,
                                                        kNumChannels, renderBitrateKbps);
        const int openErrno = errno;
        if (writer->isOk())
            return writer;
        if (writer->fileOpened())
            message = "MP3 export is not available - this build has no libmp3lame.";
        else
            whyNot = openErrno != 0 ? std::generic_category().message (openErrno)
                                    : std::string ("the file could not be opened");
    }
    else
    {
        dusk::audio::WriteSpec spec;
        spec.sampleRate    = renderSampleRate;
        spec.numChannels   = kNumChannels;
        spec.bitsPerSample = renderWavBitDepth;
        spec.format        = dusk::audio::WriteSpec::Format::Wav;
        if (auto writer = dusk::audio::FileWriter::create (path, spec, &whyNot))
            return writer;
    }

    errOut = message.empty() ? "Could not write " + path.filename().u8string() + ": " + whyNot
                             : message;
    // A writer that fails may already have created or truncated its target, or it
    // may have been refused before touching it (a read-only file in a writable
    // folder). Only the first is ours to delete; when in doubt the file stays.
    if (const auto now = RenderDestination::existingAt (path); now && now != before)
    {
        std::error_code ignored;
        std::filesystem::remove (path, ignored);
    }
    return nullptr;
}

std::int64_t BounceEngine::computeBounceLength (double sampleRate, double tail) const
{
    // Longest region end across all tracks defines the natural bounce end;
    // tail extends that so reverb/comp/EQ ringouts decay before we cut.
    // MIDI regions and freeze WAVs count too - a virtual-instrument song has
    // no audio regions at all, and MIDI playing past the last audio region
    // must not be truncated.
    std::int64_t maxRegionEnd = 0;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto& track = session.track (t);
        for (const auto& r : track.regions)
            maxRegionEnd = std::max (maxRegionEnd, r.timelineStart + r.lengthInSamples);
        for (const auto& mr : track.midiRegions.current())
            maxRegionEnd = std::max (maxRegionEnd, mr.timelineStart + mr.lengthInSamples);
        if (track.frozen.load (std::memory_order_relaxed)
            && track.frozenRegion.lengthInSamples > 0)
            maxRegionEnd = std::max (maxRegionEnd,
                                        track.frozenRegion.timelineStart
                                            + track.frozenRegion.lengthInSamples);
    }
    if (maxRegionEnd <= 0) maxRegionEnd = (std::int64_t) (sampleRate * 1.0);  // 1 s of silence
    return maxRegionEnd + (std::int64_t) (sampleRate * tail);
}

bool BounceEngine::setOutput (RenderDestination destination, const char* unresolved)
{
    output = std::move (destination);
    if (output.file.is_absolute()) return true;
    std::error_code error;
    output.file = dusk::fs::absolutePathForInspection (output.file, error);
    if (! error) return true;
    setError (unresolved);
    return false;
}

bool BounceEngine::start (RenderDestination destination, double sr, int bs, double tail,
                          Mode mode, Format format, int mp3BitrateKbps, int wavBitDepth,
                          bool realtimeCapture, std::optional<std::vector<StemDestination>> stems)
{
    if (mode == Mode::MasteringChain)
        return startMasterExport (std::move (destination), sr, bs, tail, format, mp3BitrateKbps, wavBitDepth);
    if (! prepareRender (sr, bs, tail, mode, format, mp3BitrateKbps, wavBitDepth, realtimeCapture)
        || ! setOutput (std::move (destination), "Could not resolve the bounce destination"))
        return false;
    if (mode == Mode::Stems)
    {
        stemTargets = stems ? std::move (*stems) : collectStemTargets (session, output.file);
        if (stemTargets.empty())
        {
            setError ("No tracks with content or armed for recording");
            return false;
        }
    }
    return launchRender();
}

bool BounceEngine::startMasterExport (RenderDestination destination, double sr, int bs, double tail,
                                      Format format, int mp3BitrateKbps, int wavBitDepth)
{
    if (! prepareRender (sr, bs, tail, Mode::MasteringChain, format, mp3BitrateKbps, wavBitDepth, false)
        || ! setOutput (std::move (destination), "Could not resolve the master export destination"))
        return false;
    masteringSource = engine.getMasteringPlayer().getLoadedFile();
    return launchRender();
}

void BounceEngine::setError (std::string message)
{
    const std::lock_guard<std::mutex> lock (lastErrorLock);
    lastError = std::move (message);
}

bool BounceEngine::prepareRender (double sr, int bs, double tail, Mode mode, Format format,
                                  int mp3BitrateKbps, int wavBitDepth, bool realtimeCapture)
{
    if (rendering.load (std::memory_order_acquire)) return false;

    if (const auto* refusal = loadingRefusal (engine))
    {
        setError (refusal);
        return false;
    }

    // FreezeTrack is reachable only through startFreeze(), which initialises
    // freezeTrackIndex / freezeLenSamples. Entering the generic path would run a
    // default-initialised (-1 / 0) freeze render.
    if (mode == Mode::FreezeTrack)
    {
        setError ("FreezeTrack render must go through startFreeze()");
        return false;
    }

    renderRealtime = realtimeCapture
                       && (mode == Mode::MasterMix || mode == Mode::Stems);
    if (renderRealtime)
    {
        // The live callback IS the render clock: it runs at the device rate,
        // and a rolling transport would print from wherever it happens to be.
        sr = 0.0;
        if (! engine.getTransport().isStopped())
        {
            setError ("Stop the transport before a realtime bounce");
            return false;
        }
    }

    renderSampleRate = (sr > 0.0) ? sr : engine.getTimelineSampleRate();
    renderBlockSize = std::max (64, bs);
    renderMode      = mode;
    // Stems must stay WAV: MP3 encoder delay + frame padding shift each stem by
    // a different amount and change its length, breaking the sample-accurate
    // alignment stems need for re-import. Realtime is WAV too: its disk path
    // streams through the drain pool, whose sinks flush on drain-to-empty, so
    // the MP3 encoder's explicit finalize flush has no place to run. Force WAV
    // at the engine boundary regardless of what the caller requested.
    renderFormat    = (mode == Mode::Stems || renderRealtime) ? Format::Wav : format;
    renderBitrateKbps = mp3BitrateKbps;
    // Stems keep 24-bit regardless: they exist for re-import, not delivery.
    // Realtime does too: its disk path streams straight to the sink with no
    // dither stage, so a 16-bit realtime file would truncate undithered (the
    // offline loop is where the TPDF dither lives).
    renderWavBitDepth = (mode != Mode::Stems && ! renderRealtime && wavBitDepth == 16)
                          ? 16 : 24;

    if (renderMode == Mode::MasterMix || renderMode == Mode::Stems)
    {
        totalSamples = computeBounceLength (renderSampleRate, tail);
    }
    else
    {
        // Mastering: render length = player's loaded file length + tail.
        // The player's length is in SOURCE samples; the render loop counts
        // DEVICE-rate samples, so scale when the rates differ (the player
        // resamples in process()).
        const auto playerLen = engine.getMasteringPlayer().getLengthSamples();
        const auto sourceSr  = engine.getMasteringPlayer().getSourceSampleRate();
        const auto playerLenAtRender = sourceSr > 0.0
            ? (std::int64_t) std::llround ((double) playerLen * renderSampleRate / sourceSr)
            : playerLen;
        totalSamples = playerLenAtRender + (std::int64_t) (renderSampleRate * tail);
        if (totalSamples <= 0) return false;  // no file loaded
    }

    stemTargets.clear();
    return true;
}

bool BounceEngine::launchRender()
{
    if (! claimEngine()) return false;

    trackAudio = trackAudioFiles (session);
    // The progress view reads the stem count before the worker starts.
    totalStemsToRender.store ((int) stemTargets.size(), std::memory_order_relaxed);

    // The WAV rate and length are already fixed. A device restart during
    // acceptance or thread startup must invalidate them too.
    if (renderRealtime) renderBlockSize = engine.beginRealtimeBounce();
    if (onAccepted) onAccepted();

    cancelRequested.store (false, std::memory_order_relaxed);
    progress.store (0.0f, std::memory_order_relaxed);
    renderedSamples.store (0, std::memory_order_relaxed);
    setError ("");
    rendering.store (true, std::memory_order_relaxed);

    holdAssetRenderPause();
    if (! startThread())
    {
        if (renderRealtime) engine.endRealtimeBounce();
        releaseAssetRenderPause();
        releaseEngine();
        rendering.store (false, std::memory_order_release);
        setError ("Could not start the bounce render thread");
        return false;
    }
    return true;
}

void BounceEngine::run()
{
    struct AssetPauseGuard
    {
        BounceEngine& owner;
        ~AssetPauseGuard() { owner.releaseAssetRenderPause(); }
    } assetPauseGuard { *this };

    if (onStarted) onStarted();

    if (renderRealtime)
    {
        finishRun (runRealtimeMode());
        return;
    }

    if (renderMode == Mode::Stems)
    {
        finishRun (runStemsMode());
        return;
    }

    if (renderMode == Mode::FreezeTrack)
    {
        finishRun (renderFreezeTrack (freezeTrackIndex, freezeOutput,
                                       freezeLenSamples, renderSampleRate,
                                       renderBlockSize));
        return;
    }

    // Open the writer first - failure here means we don't bother touching the
    // engine state.
    constexpr int kNumChannels = 2;   // bounce is always stereo
    std::string writerErr;
    std::vector<StagedRender> staged (1);
    auto writer = makeStagedWriter (output, writerErr, staged, 0);
    if (writer == nullptr)
    {
        staged.clear();
        setError (writerErr);
        finishRun (false);
        return;
    }

    // Detach the engine from the realtime device - we drive its audio
    // callback ourselves at non-realtime pace. State is restored at the
    // bottom of this function regardless of how we exit.
    ScopedOfflineRender offlineGuard (engine);
    // The render override is cleared before the live re-prepare below.
    if (! takeEngineOffline())
    {
        // Detach/prepare never ran (shutdown or dead message queue). The engine
        // is still live-attached and unprepared for offline - touch no engine
        // state. Drop the partial file and bail.
        writer.reset();
        staged.clear();
        releaseEngine();
        rendering.store (false, std::memory_order_release);
        return;
    }

    // Synthetic input buffers - silent, since the bounce is master-mix
    // (we render whatever's on the timeline through the channel strips,
    // not live input). 16 input channels matches the engine's expected
    // numInputChannels at full configuration.
    constexpr int kNumIn = 16;
    std::vector<std::vector<float>> inputs (kNumIn,
                                              std::vector<float> ((size_t) renderBlockSize, 0.0f));
    std::vector<const float*> inputPtrs (kNumIn);
    for (int c = 0; c < kNumIn; ++c) inputPtrs[(size_t) c] = inputs[(size_t) c].data();

    std::vector<std::vector<float>> outputs (kNumChannels,
                                               std::vector<float> ((size_t) renderBlockSize, 0.0f));
    std::vector<float*> outputPtrs (kNumChannels);
    for (int c = 0; c < kNumChannels; ++c) outputPtrs[(size_t) c] = outputs[(size_t) c].data();

    duskstudio::device::CallbackContext ctx {};

    // Drive the transport / mastering player from sample 0. We don't go
    // through engine.play() because that's RT-safe-message-thread; we
    // mutate engine state directly here on the worker thread, which is
    // safe because the engine is detached from the device.
    auto& transport = engine.getTransport();
    const auto savedTransportState = transport.getState();
    const auto savedPlayhead       = transport.getPlayhead();
    const auto savedStage          = engine.getStage();

    if (renderMode == Mode::MasterMix)
    {
        // Force Mixing/Recording stage so the audio callback runs the
        // track-mix path even if the user happens to be in Mastering.
        engine.setStage (AudioEngine::Stage::Mixing);
        transport.setPlayhead (0);
        transport.setState (Transport::State::Playing);
        engine.getPlaybackEngine().preparePlayback (PlaybackEngine::Audition::Ignore);
        // The in-callback relatch of the master-stage aux PDC only runs while
        // stopped - and this offline drive is Playing from the first block.
        // Latch the targets here (callback is detached) or the render plays
        // wet returns misaligned against the dry mix.
        engine.applyMasterPdcTargetsNow();
    }
    else
    {
        // Mastering chain: the audio callback's mastering branch reads
        // from MasteringPlayer, so seek the player to 0 + start it.
        engine.setStage (AudioEngine::Stage::Mastering);
        engine.getMasteringPlayer().setPlayhead (0);
        engine.getMasteringPlayer().play();
    }
    watchPlayback();

    // Lead-in: everything between the timeline and the captured output delays
    // it - plugin compensation, the oversamplers, the master-stage aux delay
    // and the tape (see getMixLatencySamples). Render that many extra samples
    // and drop them up front so the file isn't shifted. The mastering stage
    // runs the player straight into the mastering chain, so only the chain's
    // own latency applies there.
    const std::int64_t leadIn = (renderMode == Mode::MasteringChain)
                                 ? (std::int64_t) engine.getMasteringChain().getLatencySamples()
                                 : (std::int64_t) engine.getMixLatencySamples();
    const std::int64_t toRender = totalSamples + leadIn;

    std::int64_t done    = 0;   // samples processed through the engine
    std::int64_t written = 0;   // samples committed to the file
    std::int64_t dropped = 0;   // lead-in samples discarded
    bool succeeded = true;
    const bool dither16 = renderFormat == Format::Wav && renderWavBitDepth == 16;
    juce::Random ditherRng;
    std::vector<float> interleaved ((size_t) renderBlockSize * kNumChannels, 0.0f);
    while (done < toRender && ! cancelRequested.load (std::memory_order_relaxed))
    {
        const int remaining = (int) std::min ((std::int64_t) renderBlockSize,
                                                  toRender - done);

        // Reset outputs each block.
        for (auto& o : outputs) std::fill (o.begin(), o.end(), 0.0f);

        if (! processOfflineBlock (inputPtrs.data(), kNumIn,
                                    outputPtrs.data(), kNumChannels,
                                    remaining, ctx))
        {
            succeeded = false;
            break;
        }

        // Drop the leading PDC samples, then write the rest.
        int writeStart = 0;
        if (dropped < leadIn)
        {
            writeStart = (int) std::min ((std::int64_t) remaining, leadIn - dropped);
            dropped += writeStart;
        }
        const int writeCount = remaining - writeStart;
        if (writeCount > 0)
        {
            std::array<float*, kNumChannels> offPtrs {};
            for (int c = 0; c < kNumChannels; ++c) offPtrs[(size_t) c] = outputPtrs[(size_t) c] + writeStart;

            if (dither16)
            {
                // TPDF at ±1 LSB ahead of the 16-bit truncation: decorrelates
                // the quantisation error so fades decay into noise instead of
                // distortion.
                constexpr float lsb = 1.0f / 32768.0f;
                for (int c = 0; c < kNumChannels; ++c)
                {
                    auto* p = offPtrs[(size_t) c];
                    for (int i = 0; i < writeCount; ++i)
                        p[i] += (ditherRng.nextFloat() - ditherRng.nextFloat()) * lsb;
                }
            }
            for (int i = 0; i < writeCount; ++i)
                for (int c = 0; c < kNumChannels; ++c)
                    interleaved[(size_t) i * kNumChannels + (size_t) c] = offPtrs[(size_t) c][i];
            if (! writer->writeInterleaved (interleaved.data(), writeCount))
            {
                const std::lock_guard<std::mutex> lock (lastErrorLock);
                lastError = "Writer failed mid-render at " + std::to_string (written) + " samples";
                succeeded = false;
                break;
            }
            written += writeCount;
        }

        done += remaining;
        renderedSamples.store (written, std::memory_order_relaxed);
        const float p = (float) ((double) written / (double) totalSamples);
        progress.store (p, std::memory_order_relaxed);
        if (onProgressUpdated) onProgressUpdated (p);
    }

    const bool flushed = writer->flush();
    writer.reset();
    if (succeeded && ! flushed)
    {
        succeeded = false;
        const std::lock_guard<std::mutex> lock (lastErrorLock);
        lastError = "Writer flush failed (disk full?)";
    }
    succeeded = finishRenders (staged, succeeded);

    // Restore engine state. Each mode reverses what it set up above;
    // anything outside the mode's purview stays untouched.
    if (renderMode == Mode::MasterMix)
    {
        engine.getPlaybackEngine().stopPlayback();
        transport.setState (savedTransportState);
        transport.setPlayhead (savedPlayhead);
    }
    else
    {
        engine.getMasteringPlayer().stop();
        engine.getMasteringPlayer().setPlayhead (0);
        engine.getMasteringPlayer().finishOfflineRender();
    }
    engine.setStage (savedStage);
    offlineGuard.restore();
    // Back to the user's realtime oversampling, then reattach on the message
    // thread - addAudioCallback re-prepares the engine (plugin (de)activate),
    // which must not run on this worker. A finished master export keeps the
    // loudness readings on the master it rendered, which the meter measured
    // whole; the re-prepare would clear them.
    const bool keepLoudness = succeeded && renderMode == Mode::MasteringChain;
    runOnMessageThread ([this, keepLoudness]
    {
        std::optional<LoudnessMeter::History> measured;
        if (keepLoudness)
            measured = engine.getMasteringChain().saveLoudnessHistory();
        engine.setRenderOversamplingOverride (0);
        engine.reattachAudioCallback();
        if (measured)
            engine.restoreMasteringLoudness (*measured);
    });

    finishRun (succeeded);
}

void BounceEngine::armStemTap (const StemDestination& target, float* l, float* r)
{
    switch (target.kind)
    {
        case StemTarget::Kind::Track: engine.getStrip (target.index).setStemCapture (l, r); break;
        case StemTarget::Kind::Bus:   engine.setBusStemCapture (target.index, l, r);        break;
        case StemTarget::Kind::Aux:   engine.setAuxStemCapture (target.index, l, r);        break;
        case StemTarget::Kind::Mix:   break;   // fed straight off the mix bus, no tap
    }
}

void BounceEngine::clearAllStemTaps()
{
    for (int t = 0; t < Session::kNumTracks; ++t)
        engine.getStrip (t).setStemCapture (nullptr, nullptr);
    for (int a = 0; a < Session::kNumBuses; ++a)
        engine.setBusStemCapture (a, nullptr, nullptr);
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
        engine.setAuxStemCapture (a, nullptr, nullptr);
}

std::int64_t BounceEngine::leadInFor (StemTarget::Kind kind) const
{
    switch (kind)
    {
        case StemTarget::Kind::Track: return engine.getTrackOutputLatencySamples();
        case StemTarget::Kind::Bus:   return engine.getBusOutputLatencySamples();
        case StemTarget::Kind::Aux:   return engine.getAuxReturnLatencySamples();
        case StemTarget::Kind::Mix:   break;
    }
    return engine.getMixLatencySamples();
}

bool BounceEngine::runStemsMode()
{
    const auto& targets = stemTargets;

    ScopedOfflineRender offlineGuard (engine);
    // The render override is cleared before the live re-prepare below.
    if (! takeEngineOffline())
        return false;   // shutdown before detach/prepare - engine untouched

    auto& transport = engine.getTransport();
    const auto savedTransportState = transport.getState();
    const auto savedPlayhead       = transport.getPlayhead();
    const auto savedStage          = engine.getStage();
    engine.setStage (AudioEngine::Stage::Mixing);
    // Same reason as the master-mix path: the stem drive runs Playing from
    // block 0, so the in-callback (stopped-only) relatch never engages the
    // master-stage aux PDC - latch it while the callback is detached.
    engine.applyMasterPdcTargetsNow();

    const int numStems = (int) targets.size();

    // One stereo capture scratch per stem, registered as taps below. The
    // strips / engine accumulate into them; we clear them before each driven
    // block, so a skipped (silent) unit leaves silence.
    std::vector<std::vector<float>> capL ((size_t) numStems,
                                            std::vector<float> ((size_t) renderBlockSize, 0.0f));
    std::vector<std::vector<float>> capR ((size_t) numStems,
                                            std::vector<float> ((size_t) renderBlockSize, 0.0f));

    // Open every writer up front so a full disk / bad path fails before any
    // rendering.
    bool succeeded = true;
    std::vector<StagedRender> staged ((size_t) numStems);
    std::vector<std::unique_ptr<dusk::audio::IFileWriteSink>> writers;
    writers.reserve ((size_t) numStems);
    for (size_t i = 0; i < targets.size(); ++i)
    {
        std::string writerErr;
        auto writer = makeStagedWriter (targets[i], writerErr, staged, i);
        if (writer == nullptr)
        {
            {
                const std::lock_guard<std::mutex> lock (lastErrorLock);
                lastError = writerErr;
            }
            succeeded = false;
            break;
        }
        writers.push_back (std::move (writer));
    }

    if (succeeded)
    {
        for (int i = 0; i < numStems; ++i)
            armStemTap (targets[(size_t) i],
                        capL[(size_t) i].data(), capR[(size_t) i].data());

        constexpr int kNumChannels = 2;
        constexpr int kNumIn = 16;
        std::vector<std::vector<float>> inputs (kNumIn,
                                                  std::vector<float> ((size_t) renderBlockSize, 0.0f));
        std::vector<const float*> inputPtrs (kNumIn);
        for (int c = 0; c < kNumIn; ++c) inputPtrs[(size_t) c] = inputs[(size_t) c].data();

        std::vector<std::vector<float>> outputs (kNumChannels,
                                                   std::vector<float> ((size_t) renderBlockSize, 0.0f));
        std::vector<float*> outputPtrs (kNumChannels);
        for (int c = 0; c < kNumChannels; ++c) outputPtrs[(size_t) c] = outputs[(size_t) c].data();

        std::vector<float> interleaved ((size_t) renderBlockSize * kNumChannels, 0.0f);

        duskstudio::device::CallbackContext ctx {};

        transport.setPlayhead (0);
        transport.setState (Transport::State::Playing);
        engine.getPlaybackEngine().preparePlayback (PlaybackEngine::Audition::Ignore);
        watchPlayback();

        // Per-kind PDC lead-in trim (see leadInFor). Trimming each stem by
        // its own offset keeps the whole set mutually sample-aligned at
        // sample 0 without cutting real head content off track / bus stems.
        std::vector<std::int64_t> leadIn     ((size_t) numStems, 0);
        std::vector<std::int64_t> droppedFor ((size_t) numStems, 0);
        std::vector<std::int64_t> writtenFor ((size_t) numStems, 0);
        std::int64_t maxLead = 0;
        for (int i = 0; i < numStems; ++i)
        {
            leadIn[(size_t) i] = leadInFor (targets[(size_t) i].kind);
            maxLead = std::max (maxLead, leadIn[(size_t) i]);
        }
        const std::int64_t toRender = totalSamples + maxLead;

        std::int64_t done = 0;
        while (done < toRender && ! cancelRequested.load (std::memory_order_relaxed))
        {
            const int remaining = (int) std::min ((std::int64_t) renderBlockSize,
                                                      toRender - done);

            for (auto& o : outputs) std::fill (o.begin(), o.end(), 0.0f);
            for (int i = 0; i < numStems; ++i)
            {
                std::fill (capL[(size_t) i].begin(),
                           capL[(size_t) i].begin() + remaining, 0.0f);
                std::fill (capR[(size_t) i].begin(),
                           capR[(size_t) i].begin() + remaining, 0.0f);
            }

            if (! processOfflineBlock (inputPtrs.data(), kNumIn,
                                        outputPtrs.data(), kNumChannels,
                                        remaining, ctx))
            {
                succeeded = false;
                break;
            }

            std::int64_t minWritten = totalSamples;
            for (int i = 0; i < numStems; ++i)
            {
                int writeStart = 0;
                if (droppedFor[(size_t) i] < leadIn[(size_t) i])
                {
                    writeStart = (int) std::min ((std::int64_t) remaining,
                                                     leadIn[(size_t) i] - droppedFor[(size_t) i]);
                    droppedFor[(size_t) i] += writeStart;
                }
                // Shorter-lead stems run out of file before the render loop
                // ends; cap each writer at totalSamples so lengths stay equal.
                const int writeCount = (int) std::min ((std::int64_t) (remaining - writeStart),
                                                           totalSamples - writtenFor[(size_t) i]);
                if (writeCount > 0)
                {
                    const float* srcL = capL[(size_t) i].data() + writeStart;
                    const float* srcR = capR[(size_t) i].data() + writeStart;
                    for (int f = 0; f < writeCount; ++f)
                    {
                        interleaved[(size_t) f * 2]       = srcL[f];
                        interleaved[(size_t) f * 2 + 1]   = srcR[f];
                    }
                    if (! writers[(size_t) i]->writeInterleaved (interleaved.data(), writeCount))
                    {
                        const std::lock_guard<std::mutex> lock (lastErrorLock);
                        lastError = "Writer failed mid-stem at "
                                    + std::to_string (writtenFor[(size_t) i]) + " samples in "
                                    + targets[(size_t) i].file.filename().u8string();
                        succeeded = false;
                        break;
                    }
                    writtenFor[(size_t) i] += writeCount;
                }
                minWritten = std::min (minWritten, writtenFor[(size_t) i]);
            }
            if (! succeeded) break;

            done += remaining;
            renderedSamples.store (minWritten, std::memory_order_relaxed);
            const float overall = (float) ((double) minWritten / (double) totalSamples);
            progress.store (overall, std::memory_order_relaxed);
            if (onProgressUpdated) onProgressUpdated (overall);
        }

        engine.getPlaybackEngine().stopPlayback();
    }

    clearAllStemTaps();
    for (size_t i = 0; i < writers.size(); ++i)
        if (! writers[i]->flush() && succeeded)
        {
            succeeded = false;
            const std::lock_guard<std::mutex> lock (lastErrorLock);
            lastError = "Writer flush failed in " + targets[i].file.filename().u8string();
        }
    writers.clear();  // every file closed before any is published or removed
    succeeded = finishRenders (staged, succeeded);

    // Restore everything - transport, stage, device callback.
    transport.setState (savedTransportState);
    transport.setPlayhead (savedPlayhead);
    engine.setStage (savedStage);
    offlineGuard.restore();
    // Back to the user's realtime oversampling, then reattach on the message
    // thread - addAudioCallback re-prepares the engine (plugin (de)activate),
    // which must not run on this worker.
    runOnMessageThread ([this]
    {
        engine.setRenderOversamplingOverride (0);
        engine.reattachAudioCallback();
    });
    return succeeded;
}

// Lets the mixer run that long without rolling. False when it does not, with the reason
// set, or when the bounce was cancelled.
bool BounceEngine::letMixerRest (double seconds)
{
    const auto enough = (std::int64_t) (seconds * renderSampleRate);
    const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds (5);
    while (! cancelRequested.load (std::memory_order_relaxed))
    {
        if (engine.wasRealtimeBounceAborted())
        {
            setError (kDeviceChangedError);
            return false;
        }
        // One that rolls by now is refused where the bounce would start it.
        if (engine.realtimeBounceRestedSamples() >= enough || ! engine.getTransport().isStopped()) return true;
        if (std::chrono::steady_clock::now() > giveUp)
        {
            setError ("Realtime bounce stalled (no audio callbacks)");
            return false;
        }
        std::this_thread::sleep_for (std::chrono::milliseconds (2));
    }
    return false;
}

bool BounceEngine::runRealtimeMode()
{
    // Realtime capture: the engine stays attached and the session PLAYS.
    // The audio callback pushes the capture taps (or the master mix) into
    // ThreadedFileWriters (see AudioEngine::RtBounceSink); this worker only
    // orchestrates transport state and polls progress. Hardware inserts run
    // their external loop for real - the whole point of this mode.
    std::vector<StemDestination> files;
    if (renderMode == Mode::Stems)
        files = stemTargets;
    else
        files.push_back ({ output, StemTarget::Kind::Mix, -1 });
    const int numFiles = (int) files.size();

    const struct MixerHold
    {
        AudioEngine& engine;
        ~MixerHold() { engine.endRealtimeBounce(); }
    } mixerHold { engine };

    if (engine.wasRealtimeBounceAborted() || std::abs (engine.getCurrentSampleRate() - renderSampleRate) > 0.5)
    {
        setError (kDeviceChangedError);
        return false;
    }

    // Capture scratches sized to the live block; the callback never hands the
    // strips more than the prepared block size (oversized host blocks are
    // guarded upstream).
    const int scratchLen = std::max (renderBlockSize, 4096);
    std::vector<std::vector<float>> capL, capR;
    if (renderMode == Mode::Stems)
    {
        capL.assign ((size_t) numFiles, std::vector<float> ((size_t) scratchLen, 0.0f));
        capR.assign ((size_t) numFiles, std::vector<float> ((size_t) scratchLen, 0.0f));
    }

    bool succeeded = true;
    std::vector<StagedRender> staged ((size_t) numFiles);
    std::vector<std::unique_ptr<dusk::audio::ThreadedFileWriter>> writers;
    writers.reserve ((size_t) numFiles);

    // One disk thread drains every writer's ring round-robin. Declared after the
    // writers so it destructs first: its thread joins before any ThreadedFileWriter
    // is torn down (the teardown also unregisters + drains each writer explicitly).
    dusk::audio::WriterDrainPool drainPool (numFiles);

    for (size_t i = 0; i < files.size(); ++i)
    {
        std::string writerErr;
        auto writer = makeStagedWriter (files[i], writerErr, staged, i);
        if (writer == nullptr)
        {
            {
                const std::lock_guard<std::mutex> lock (lastErrorLock);
                lastError = writerErr;
            }
            succeeded = false;
            break;
        }
        auto threaded = std::make_unique<dusk::audio::ThreadedFileWriter> (
            std::move (writer), 1 << 17, dusk::audio::ThreadedFileWriter::Drain::External);
        drainPool.add (threaded.get());
        writers.push_back (std::move (threaded));
    }

    auto& transport = engine.getTransport();
    const auto savedPlayhead = transport.getPlayhead();
    const bool savedLoop     = transport.isLoopEnabled();

    // Longer than any fade of the mixer's compressor stages. The lead-ins below are
    // the delays it has settled on.
    if (succeeded) succeeded = letMixerRest (0.05);

    if (succeeded)
    {
        auto sinks = std::make_unique<AudioEngine::RtBounceSink[]> ((size_t) numFiles);
        for (int i = 0; i < numFiles; ++i)
        {
            auto& sink = sinks[(size_t) i];
            sink.writer = writers[(size_t) i].get();
            sink.cap    = totalSamples;
            sink.leadRemaining = leadInFor (files[(size_t) i].kind);
            if (files[(size_t) i].kind != StemTarget::Kind::Mix)
            {
                auto* l = capL[(size_t) i].data();
                auto* r = capR[(size_t) i].data();
                sink.srcL = l;
                sink.srcR = r;
                sink.wipeL = l;
                sink.wipeR = r;
            }
            // Mix sinks keep srcL null - the callback feeds them the mix bus.
        }

        const bool armed = engine.armRealtimeBounce (sinks.get(), numFiles, [&]
        {
            for (int i = 0; i < numFiles; ++i)
                armStemTap (files[(size_t) i], sinks[(size_t) i].wipeL, sinks[(size_t) i].wipeR);
        });

        // Re-check the transport INSIDE the marshaled start: start()'s
        // stopped-gate ran when the dialog opened, but MCU / MIDI-binding
        // transport commands can start playback in the gap - yanking a live
        // take to sample 0 here would corrupt it.
        bool transportWasBusy = false;
        if (! armed)
        {
            setError (kDeviceChangedError);
            succeeded = false;
        }
        else if (! runOnMessageThread ([this, &transport, &transportWasBusy]
            {
                if (! transport.isStopped())
                {
                    transportWasBusy = true;
                    return;
                }
                // The MASTERING stage does not run its player while the mixer prints, so
                // it would play on from where it was once this is over.
                engine.getMasteringPlayer().stop();
                transport.setLoopEnabled (false);
                transport.setPlayhead (0);
                engine.play (PlaybackEngine::Audition::Ignore);
            }))
        {
            engine.disarmRealtimeBounce();
            succeeded = false;
        }
        else if (transportWasBusy)
        {
            engine.disarmRealtimeBounce();
            {
                const std::lock_guard<std::mutex> lock (lastErrorLock);
                lastError = "Transport started before the realtime bounce could begin";
            }
            succeeded = false;
        }

        if (succeeded)
        {
            // Poll until every sink has its full length, the user cancels, or
            // the transport stops from under us (device change, user Stop).
            std::int64_t minWritten = 0;
            std::int64_t lastProgressCount = -1;
            juce::uint32 lastProgressMs = juce::Time::getMillisecondCounter();
            while (! cancelRequested.load (std::memory_order_relaxed))
            {
                minWritten = totalSamples;
                bool anyWriteFailed = false;
                for (int i = 0; i < numFiles; ++i)
                {
                    minWritten = std::min (minWritten,
                                             sinks[(size_t) i].written.load (std::memory_order_acquire));
                    anyWriteFailed = anyWriteFailed
                                   || sinks[(size_t) i].writeFailed.load (std::memory_order_acquire);
                }
                if (anyWriteFailed)
                {
                    const std::lock_guard<std::mutex> lock (lastErrorLock);
                    lastError = "Realtime bounce overran the disk writer (disk too slow)";
                    succeeded = false;
                    break;
                }
                if (engine.hasRealtimeBounceRolled() && audioLost())
                {
                    succeeded = false;
                    break;
                }
                if (engine.wasRealtimeBounceAborted())
                {
                    // A re-prepare (device change, buffer renegotiation)
                    // invalidated the armed scratches; the engine disarmed.
                    setError (kDeviceChangedError);
                    succeeded = false;
                    break;
                }
                renderedSamples.store (minWritten, std::memory_order_relaxed);
                const float p = (float) ((double) minWritten / (double) totalSamples);
                progress.store (p, std::memory_order_relaxed);
                if (onProgressUpdated) onProgressUpdated (p);

                if (minWritten >= totalSamples) break;

                const auto nowMs = juce::Time::getMillisecondCounter();
                if (minWritten != lastProgressCount)
                {
                    lastProgressCount = minWritten;
                    lastProgressMs = nowMs;
                }
                else if (nowMs - lastProgressMs > 5000)
                {
                    const std::lock_guard<std::mutex> lock (lastErrorLock);
                    lastError = transport.isPlaying()
                                  ? "Realtime bounce stalled (no audio callbacks)"
                                  : "Transport stopped during the realtime bounce";
                    succeeded = false;
                    break;
                }
                wait (50);
            }

            runOnMessageThread ([this] { engine.stop(); });
            // The block behind a stop lets go of every note that still sounded, on gear
            // outside too, and once this is over MASTERING runs the mixer no more.
            const auto rested = engine.realtimeBounceRestedSamples();
            for (int i = 0; i < 100 && engine.realtimeBounceRestedSamples() == rested
                            && ! engine.wasRealtimeBounceAborted(); ++i)
                std::this_thread::sleep_for (std::chrono::milliseconds (5));
        }

        engine.disarmRealtimeBounce();
        clearAllStemTaps();
        // A callback that loaded the sink count before the disarm can still
        // be mid-loop over the sinks; the process gate waits for in-flight
        // callbacks to drain, so after this fence nothing references the
        // sink array or the scratches. A fixed sleep can't guarantee that -
        // a device period or scheduler stall can exceed any constant.
        runOnMessageThread ([this]
        {
            engine.suspendProcessing();
            engine.resumeProcessing();
        });
    }

    // Producers are stopped (engine.stop + the process fence above): drain each
    // writer's ring to disk and unregister it before the pool thread goes away,
    // then destroy the writers. drainPool joins its disk thread at scope exit.
    for (auto& w : writers)
    {
        drainPool.remove (w.get());
        if (! w->isValid() && succeeded)
        {
            succeeded = false;
            const std::lock_guard<std::mutex> lock (lastErrorLock);
            lastError = "Realtime bounce writer failed while finalizing";
        }
    }
    writers.clear();
    succeeded = finishRenders (staged, succeeded);

    runOnMessageThread ([&transport, savedPlayhead, savedLoop]
    {
        transport.setLoopEnabled (savedLoop);
        transport.setPlayhead (savedPlayhead);
    });
    return succeeded;
}

bool BounceEngine::startFreeze (int trackIndex, const std::filesystem::path& outFile,
                                std::int64_t lenSamples, double sampleRate, int blockSize)
{
    if (rendering.load (std::memory_order_acquire))
        return false;

    if (const auto* refusal = loadingRefusal (engine))
    {
        setError (refusal);
        return false;
    }
    if (! claimEngine()) return false;
    setError ("");

    freezeOutput     = outFile;
    renderSampleRate = (sampleRate > 0.0) ? sampleRate : engine.getTimelineSampleRate();
    renderBlockSize  = std::max (16, blockSize);
    renderMode       = Mode::FreezeTrack;
    renderFormat     = Format::Wav;
    freezeTrackIndex = trackIndex;
    freezeLenSamples = lenSamples;

    cancelRequested.store (false, std::memory_order_relaxed);
    progress.store (0.0f, std::memory_order_relaxed);
    renderedSamples.store (0, std::memory_order_relaxed);
    rendering.store (true, std::memory_order_relaxed);

    holdAssetRenderPause();
    // run() owns clearing `rendering`, so if the thread never starts we must
    // clear it here - otherwise isRendering() stays true forever and the dialog
    // wedges. The freeze panel then shows the failure instead of a progress bar.
    if (! startThread())   // -> run() -> renderFreezeTrack on the worker thread
    {
        releaseAssetRenderPause();
        releaseEngine();
        rendering.store (false, std::memory_order_release);
        setError ("Could not start the freeze render thread");
        return false;
    }
    return true;
}

bool BounceEngine::renderFreezeTrack (int trackIndex, const std::filesystem::path& outFile,
                                      std::int64_t lenSamples, double sampleRate, int blockSize)
{
    // Clear any stale error from a prior render at the API boundary: a direct
    // synchronous call (test harness) doesn't go through startFreeze (which clears
    // it), so getLastError() must reflect THIS render's outcome, not the last one.
    setError ("");

    // Caller (startFreeze / run, or a direct synchronous test) owns the
    // rendering + cancelRequested flags; this method only does the render.
    if (trackIndex < 0 || trackIndex >= Session::kNumTracks || lenSamples <= 0)
    {
        setError ("Invalid freeze render request");
        return false;
    }

    // startFreeze has claimed the engine already; a direct call has not.
    struct ClaimGuard
    {
        BounceEngine& owner;
        const bool claims;
        ~ClaimGuard() { if (claims) owner.releaseEngine(); }
    } const claimGuard { *this, ! engineClaimed.load (std::memory_order_acquire) };
    if (claimGuard.claims && ! claimEngine()) return false;

    renderMode       = Mode::FreezeTrack;
    renderSampleRate = (sampleRate > 0.0) ? sampleRate : renderSampleRate;
    renderBlockSize  = std::max (16, blockSize);
    renderFormat     = Format::Wav;   // freeze is always WAV (sample-accurate re-import)

    // Open the writer first - a failure here means we never touch engine state.
    constexpr int kNumChannels = 2;
    std::string writerErr;
    auto writer = makeWriter (outFile, writerErr);
    if (writer == nullptr)
    {
        setError (writerErr);
        return false;
    }

    ScopedOfflineRender offlineGuard (engine);
    if (! takeEngineOffline())
    {
        // Detach/prepare never ran (shutdown) - engine untouched. Drop the
        // 0-byte file we truncated above and bail.
        writer.reset();
        std::error_code ignored;
        std::filesystem::remove (outFile, ignored);
        return false;
    }

    constexpr int kNumIn = 16;
    std::vector<std::vector<float>> inputs (kNumIn,
                                              std::vector<float> ((size_t) renderBlockSize, 0.0f));
    std::vector<const float*> inputPtrs (kNumIn);
    for (int c = 0; c < kNumIn; ++c) inputPtrs[(size_t) c] = inputs[(size_t) c].data();

    std::vector<std::vector<float>> outputs (kNumChannels,
                                               std::vector<float> ((size_t) renderBlockSize, 0.0f));
    std::vector<float*> outputPtrs (kNumChannels);
    for (int c = 0; c < kNumChannels; ++c) outputPtrs[(size_t) c] = outputs[(size_t) c].data();

    // Pre-fader capture scratch the target strip fills each block. Cleared
    // per-block so a strip early-return writes silence, never a stale block.
    std::vector<float> capL ((size_t) renderBlockSize, 0.0f);
    std::vector<float> capR ((size_t) renderBlockSize, 0.0f);
    std::vector<float> interleaved ((size_t) renderBlockSize * kNumChannels, 0.0f);

    duskstudio::device::CallbackContext ctx {};

    auto& transport = engine.getTransport();
    const auto savedTransportState = transport.getState();
    const auto savedPlayhead       = transport.getPlayhead();
    const auto savedStage          = engine.getStage();

    std::array<bool, (size_t) Session::kNumTracks> savedSolo {};
    for (int t = 0; t < Session::kNumTracks; ++t)
        savedSolo[(size_t) t] = session.track (t).strip.solo.load (std::memory_order_relaxed);

    engine.setStage (AudioEngine::Stage::Mixing);
    // Solo the target exclusively. The capture tap is pre-gate so this isn't
    // strictly required, but it keeps the render deterministic and skips the
    // other tracks' mix contribution.
    for (int t = 0; t < Session::kNumTracks; ++t)
        if (t != trackIndex) session.setTrackSoloed (t, false);
    session.setTrackSoloed (trackIndex, true);

    transport.setPlayhead (0);
    transport.setState (Transport::State::Playing);
    engine.getPlaybackEngine().preparePlayback (PlaybackEngine::Audition::Ignore);
    watchPlayback();

    engine.getChannelStrip (trackIndex).setFreezeCapture (capL.data(), capR.data());

    // The capture tap is post-insert, so an audio track's latent insert
    // (lookahead comp, linear-phase EQ) delays the captured signal by its own
    // latency - and frozen playback reports 0 to PDC, so that delay would be
    // baked in and replayed late. MIDI instruments are excluded: the scheduler
    // pre-shifts their events by the plugin latency, so their capture is
    // already aligned. Every track's capture also carries the strip's
    // oversampler at the render factor and the strips' compressor stage as the
    // render's prepare set it; frozen playback adds back what the live path
    // has at the session's factor and stage. A compressor keyed from another
    // track holds back its own input until the key arrives, the track's delay
    // compensation with it, and that stays in the capture too
    // (ChannelStrip::getFreezeCaptureDelaySamples). Render that many extra
    // samples and drop them from the head.
    const bool isMidiTrack =
        session.track (trackIndex).mode.load (std::memory_order_relaxed)
            == (int) Track::Mode::Midi;
    const auto& frozenStrip = engine.getChannelStrip (trackIndex);
    const int insertMode = frozenStrip.insertMode.load (std::memory_order_relaxed);
    const int insertLatency = insertMode == ChannelStrip::kInsertHardware
        ? frozenStrip.getHardwareInsertSlot().getLatencySamples()
        : (! isMidiTrack && insertMode == ChannelStrip::kInsertPlugin
            ? frozenStrip.getInsertPluginLatencySamples() : 0);
    const std::int64_t leadIn = (std::int64_t) insertLatency
                            + (std::int64_t) frozenStrip.getOversamplingLatencySamples()
                            + (std::int64_t) engine.getStripCompLatencySamples()
                            + (std::int64_t) frozenStrip.getFreezeCaptureDelaySamples();
    const std::int64_t toRender = lenSamples + leadIn;

    std::int64_t done = 0, written = 0, dropped = 0;
    bool ok = true;
    while (done < toRender && ! cancelRequested.load (std::memory_order_relaxed))
    {
        const int remaining = (int) std::min ((std::int64_t) renderBlockSize, toRender - done);
        for (auto& o : outputs) std::fill (o.begin(), o.end(), 0.0f);
        std::fill (capL.begin(), capL.end(), 0.0f);
        std::fill (capR.begin(), capR.end(), 0.0f);

        if (! processOfflineBlock (inputPtrs.data(), kNumIn,
                                    outputPtrs.data(), kNumChannels,
                                    remaining, ctx))
        {
            ok = false;
            break;
        }

        int writeStart = 0;
        if (dropped < leadIn)
        {
            writeStart = (int) std::min ((std::int64_t) remaining, leadIn - dropped);
            dropped += writeStart;
        }
        const int writeCount = remaining - writeStart;
        if (writeCount > 0)
        {
            const float* srcL = capL.data() + writeStart;
            const float* srcR = capR.data() + writeStart;
            for (int i = 0; i < writeCount; ++i)
            {
                interleaved[(size_t) i * 2]     = srcL[i];
                interleaved[(size_t) i * 2 + 1] = srcR[i];
            }
            if (! writer->writeInterleaved (interleaved.data(), writeCount))
            {
                const std::lock_guard<std::mutex> lock (lastErrorLock);
                lastError = "Writer failed mid-freeze at " + std::to_string (written) + " samples";
                ok = false;
                break;
            }
            written += writeCount;
        }

        done += remaining;
        renderedSamples.store (written, std::memory_order_relaxed);
        const float p = (float) ((double) written / (double) lenSamples);
        progress.store (std::clamp (p, 0.0f, 1.0f), std::memory_order_relaxed);
        if (onProgressUpdated) onProgressUpdated (progress.load (std::memory_order_relaxed));
    }

    // Drop the capture tap BEFORE re-preparing / re-attaching the live device.
    engine.getChannelStrip (trackIndex).setFreezeCapture (nullptr, nullptr);
    engine.getPlaybackEngine().stopPlayback();
    if (! writer->flush() && ok)
    {
        ok = false;
        const std::lock_guard<std::mutex> lock (lastErrorLock);
        lastError = "Writer flush failed during freeze";
    }
    writer.reset();   // flush + close before any deleteFile

    // Restore everything - solo, transport, stage, oversampling, device callback.
    for (int t = 0; t < Session::kNumTracks; ++t)
        session.setTrackSoloed (t, savedSolo[(size_t) t]);
    transport.setState (savedTransportState);
    transport.setPlayhead (savedPlayhead);
    engine.setStage (savedStage);
    offlineGuard.restore();
    // Reattach on the message thread (addAudioCallback re-prepares the engine,
    // reaching plugin (de)activate - must not run on this worker).
    runOnMessageThread ([this]
    {
        engine.setRenderOversamplingOverride (0);
        engine.reattachAudioCallback();
    });

    if (! ok || cancelRequested.load (std::memory_order_relaxed))
    {
        std::error_code ignored;
        std::filesystem::remove (outFile, ignored);
        if (cancelRequested.load (std::memory_order_relaxed))
        {
            const std::lock_guard<std::mutex> lock (lastErrorLock);
            lastError = kCancelledError;
        }
        return false;
    }
    return true;
}
} // namespace duskstudio
