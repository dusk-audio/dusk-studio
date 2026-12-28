#pragma once

#include <juce_core/juce_core.h>
#include "OfflineRenderQuality.h"
#include "RenderDestination.h"
#include "../session/Session.h"
#include "../foundation/Text.h"
#include "audiofile/IFileWriteSink.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace duskstudio
{
class AudioEngine;
namespace device { struct CallbackContext; }

// Offline bounce. Detaches the engine from AudioDeviceManager and drives
// audioDeviceIOCallbackWithContext in a tight loop on its own worker
// thread. Real-time playback pauses for the duration. Render-in-place
// is still a follow-up.
class BounceEngine final : private juce::Thread
{
public:
    // MasterMix   : full track / aux / master path. Length = longest
    //               region end + tail.
    // Stems       : single offline pass, one WAV per stem target. A track
    //               stem is the track's post-fader / post-pan output (its
    //               full wet contribution, before the master-vs-bus routing
    //               split); bus groups and aux lanes with anything routed /
    //               sent print as additional stems of their own processed
    //               output. Mute / solo state prints as heard. Stems carry
    //               no master-strip processing, so track+bus+aux stems sum
    //               to the PRE-master mix; a bus-routed track appears both
    //               in its own stem and (processed) in the bus stem. Track
    //               files: `<base>_<NN>_<name>.wav`; units:
    //               `<base>_bus<N>_<name>.wav` / `<base>_aux<N>_<name>.wav`.
    // MasteringChain : MasteringPlayer -> MasteringChain. Length =
    //               player's source file + tail. Engine stage forced
    //               to Mastering for the render.
    enum class Mode { MasterMix, Stems, MasteringChain, FreezeTrack };

    // Output container. Wav = stereo 24-bit (always available). Mp3 = CBR via
    // libmp3lame; only usable when the build found LAME (else start() fails with
    // a clear error). The caller picks the matching file extension.
    enum class Format { Wav, Mp3 };

    // The mastering stage's export presets, numbered as its Export menu lists
    // them: 1 WAV 24-bit at the session rate, 2 WAV 16-bit 44.1 kHz dithered
    // (CD), 3 MP3 320 kbps. A sample rate of 0 renders at the session rate.
    struct MasterExportPreset
    {
        Format format = Format::Wav;
        double sampleRate = 0.0;
        int wavBitDepth = 24;
        int mp3Kbps = 320;
        const char* extension = "wav";
    };
    static MasterExportPreset masterExportPreset (int preset) noexcept
    {
        MasterExportPreset p;
        if (preset == 2)
        {
            p.sampleRate = 44100.0;
            p.wavBitDepth = 16;
        }
        else if (preset == 3)
        {
            p.format = Format::Mp3;
            p.extension = "mp3";
        }
        return p;
    }

    // lastError value set when a render is cancelled. Shared so the dialog can
    // tell a user cancel from a real failure without a string literal that
    // silently drifts out of sync with run().
    static constexpr const char* kCancelledError = "Cancelled";
    static constexpr const char* kDeviceChangedError = "Audio device changed during the realtime bounce";

    // <dir>/<base>_<NN>_<safe>.wav. Empty / default ("5") track names
    // fall back to "track" so the user doesn't open 24 files called
    // mix_05_5.wav. Inline so the unit test links without dragging in
    // AudioEngine + Session + the bounce loop.
    static juce::File stemOutputFile (const juce::File& base,
                                        int trackIndexZeroBased,
                                        const std::string& trackName)
    {
        auto dir  = base.getParentDirectory();
        auto stem = base.getFileNameWithoutExtension();
        if (stem.isEmpty()) stem = "bounce";

        const auto safeName = trackStemName (trackIndexZeroBased, trackName);

        // Stems are always WAV regardless of the base file's extension: start()
        // forces Format::Wav for Stems mode (MP3 encoder delay + frame padding
        // would shift each stem and break the sample-accurate alignment a
        // re-import needs).
        const auto idx = dusk::text::paddedLeft (std::to_string (trackIndexZeroBased + 1), '0', 2);
        return dir.getChildFile (stem + "_" + idx + "_" + safeName + ".wav");
    }

    // <dir>/<base>_<tag>_<safe>.wav for bus / aux stems (tag = "bus1".."aux4").
    // Falls back to the tag alone when the unit has no usable name.
    static juce::File namedStemOutputFile (const juce::File& base,
                                             const std::string& tag,
                                             const std::string& unitName)
    {
        auto dir  = base.getParentDirectory();
        auto stem = base.getFileNameWithoutExtension();
        if (stem.isEmpty()) stem = "bounce";

        const auto safeName = legalStemName (dusk::text::trim (unitName));
        return dir.getChildFile (safeName.empty()
                                    ? stem + "_" + tag + ".wav"
                                    : stem + "_" + tag + "_" + safeName + ".wav");
    }

    static std::filesystem::path stemOutputFile (const std::filesystem::path& base,
                                                 int trackIndexZeroBased,
                                                 const std::string& trackName)
    {
        const auto idx = dusk::text::paddedLeft (std::to_string (trackIndexZeroBased + 1), '0', 2);
        return stemPathWithSuffix (base, "_" + idx + "_" + trackStemName (trackIndexZeroBased, trackName) + ".wav");
    }

    static std::filesystem::path namedStemOutputFile (const std::filesystem::path& base,
                                                      const std::string& tag,
                                                      const std::string& unitName)
    {
        const auto safeName = legalStemName (dusk::text::trim (unitName));
        return stemPathWithSuffix (base, safeName.empty() ? "_" + tag + ".wav"
                                                          : "_" + tag + "_" + safeName + ".wav");
    }

    // The stem files a Stems bounce against `base` would write, in render
    // order: tracks with content or armed, then buses any of those tracks
    // route into, then aux lanes any of them send to. Message thread: it reads
    // the regions, names and automation lanes edits replace. The UI asks about
    // the existing files in this list and hands the same list to start().
    struct StemTarget
    {
        // Mix is never produced by collectStemTargets; the realtime
        // master-mix bounce uses it so its sink is not mistaken for a track.
        enum class Kind { Track, Bus, Aux, Mix };
        Kind kind;
        int  index;        // track / bus / aux index, zero-based (-1 for Mix)
        juce::File file;
    };
    static std::vector<StemTarget> collectStemTargets (const Session& session,
                                                         const juce::File& base)
    {
        std::vector<StemTarget> targets;

        visitStemRoutes (session, [&] (StemTarget::Kind kind, int index, const std::string& tag, const std::string& name)
        {
            targets.push_back ({ kind, index, kind == StemTarget::Kind::Track
                                                ? stemOutputFile (base, index, name)
                                                : namedStemOutputFile (base, tag, name) });
        });
        return targets;
    }

    struct StemDestination : RenderDestination
    {
        StemTarget::Kind kind;
        int index;
    };

    static std::vector<StemDestination> collectStemTargets (const Session& session,
                                                             const std::filesystem::path& base);

    // True when any rendered track's strip or any aux lane has a hardware
    // insert routed. Offline renders can't run the external loop (the device
    // callback is detached), so the insert returns dry or silence - the UI
    // warns before an offline bounce of such a session.
    static bool anyHardwareInsertActive (const AudioEngine& engine);

    // Without the live strip selections, count all enabled loops. Their
    // settings survive a switch back to the plug-in in the same slot.
    static bool anyHardwareInsertActive (const Session& session,
                                         const std::function<bool (int)>& trackSelected = {},
                                         const std::function<bool (int, int)>& auxSelected = {})
    {
        for (int t = 0; t < Session::kNumTracks; ++t)
        {
            const auto& tr = session.track (t);
            const bool hasContent = ! tr.regions.empty()
                                  || ! tr.midiRegions.current().empty();
            const bool armed = tr.recordArmed.load (std::memory_order_relaxed);
            if ((hasContent || armed)
                && tr.hardwareInsert.enabled.load (std::memory_order_relaxed)
                && (! trackSelected || trackSelected (t)))
                return true;
        }
        for (int a = 0; a < Session::kNumAuxLanes; ++a)
            for (int slot = 0; slot < AuxLaneParams::kMaxLanePlugins; ++slot)
                if (session.auxLane (a).hardwareInserts[(size_t) slot].enabled.load (std::memory_order_relaxed)
                    && (! auxSelected || auxSelected (a, slot)))
                    return true;
        return false;
    }

    // Quality is captured before the worker starts; changing preferences applies
    // to the next job. Realtime captures always use the live playback settings.
    BounceEngine (AudioEngine& engine, Session& session,
                  OfflineRenderQuality quality = OfflineRenderQuality::High) noexcept;
    ~BounceEngine() override;

    // False if a render is already in flight, here or in another BounceEngine
    // on the same engine. sampleRate <= 0 uses
    // engine's current rate. blockSize 1024 amortises overhead vs
    // realtime. tail = silence appended so reverb/comp tails decay.
    // wavBitDepth: 24 (default) or 16 - 16 gets TPDF dither at ±1 LSB
    // before the truncation (CD / distribution target).
    //
    // The render writes to a temporary file beside its target and takes the
    // target's place once it is complete, a stem set all together. Cancelled or
    // failed, it leaves what was there. It replaces only the file its
    // destination was made with, or a stem was collected with.
    //
    // realtimeCapture (MasterMix / Stems only): instead of detaching the
    // engine, the session PLAYS live and the callback streams the capture
    // taps to disk - the only path that prints hardware inserts, since the
    // external loop needs the device rolling. Renders at the device rate,
    // always WAV, at the user's live oversampling (it prints what you hear,
    // minus the monitoring click). The transport must be stopped to start.
    //
    // stems (Stems only): the files to write, as the user was asked about them.
    // Left out, they are collected from the session here.
    bool start (RenderDestination destination,
                double sampleRate = 0.0,
                int blockSize = 1024,
                double tailSeconds = 5.0,
                Mode mode = Mode::MasterMix,
                Format format = Format::Wav,
                int mp3BitrateKbps = 320,
                int wavBitDepth = 24,
                bool realtimeCapture = false,
                std::optional<std::vector<StemDestination>> stems = std::nullopt);

    // Refuses to write over the mix it renders from.
    bool startMasterExport (RenderDestination destination,
                            double sampleRate, int blockSize, double tailSeconds,
                            Format format, int mp3BitrateKbps, int wavBitDepth);

    void cancel() noexcept { cancelRequested.store (true, std::memory_order_relaxed); }

    // Synchronous single-track FREEZE render (message thread; transport must be
    // stopped). Bakes trackIndex's PRE-FADER signal - instrument + EQ + comp,
    // before fader/pan/sends - to a 24-bit stereo WAV at outFile, lenSamples
    // long at sampleRate. Reuses the offline drive (detach device, selected oversampling,
    // PDC lead-in trim) like the stem path, but captures the strip's pre-fader
    // tap (ChannelStrip::setFreezeCapture) instead of the master mix. Blocks
    // until done; unlike start() it does NOT spin the worker thread. Returns
    // false on failure (getLastError set); deletes a partial file on failure.
    bool renderFreezeTrack (int trackIndex, const std::filesystem::path& outFile,
                            std::int64_t lenSamples, double sampleRate,
                            int blockSize = 1024);

    // Async wrapper around renderFreezeTrack: spins the worker thread (like
    // start()) so the message thread isn't wedged during a long render. Poll
    // isRendering()/getProgress(), cancel() to abort, onFinished fires on the
    // worker thread when done. False if a render is already in flight.
    bool startFreeze (int trackIndex, const std::filesystem::path& outFile,
                      std::int64_t lenSamples, double sampleRate, int blockSize = 1024);

    bool         isRendering() const noexcept { return rendering.load (std::memory_order_acquire); }
    float        getProgress() const noexcept { return progress.load (std::memory_order_relaxed); }
    int          getTotalStemsToRender() const noexcept
        { return totalStemsToRender.load (std::memory_order_relaxed); }
    std::string getLastError() const
    {
        // A std::string copy concurrent with a writer is UB; the lock is
        // load-bearing.
        const std::lock_guard<std::mutex> lock (lastErrorLock);
        return lastError;
    }
    std::int64_t  getRenderedSamples() const noexcept { return renderedSamples.load (std::memory_order_relaxed); }

    // Runs on the caller's thread after the request passes validation and
    // before the worker opens any output file. The engine is this render's alone
    // by then, so it may close a file the render is about to replace.
    std::function<void()>                  onAccepted;

    // Called on the worker thread. Use dusk::callAsync for UI.
    std::function<void()>                  onStarted;
    std::function<void(float)>             onProgressUpdated;
    std::function<void(bool, std::string)> onFinished;

private:
    static std::string legalStemName (std::string name)
    {
        name.resize (std::min (name.find ('\0'), name.size()));
        static constexpr std::string_view illegal = "\"#@,;:<>*^|?\\/";
        name.erase (std::remove_if (name.begin(), name.end(), [] (char c)
        {
            return illegal.find (c) != std::string_view::npos;
        }), name.end());

        // Count UTF-8 characters so the cut cannot split a multi-byte name.
        const auto startsCharacter = [] (char c) { return (static_cast<unsigned char> (c) & 0xc0u) != 0x80u; };
        static constexpr auto maxLength = 128;
        if (std::count_if (name.begin(), name.end(), startsCharacter) <= maxLength)
            return name;

        const auto suffix = name.rfind ('.');
        const auto suffixLength = suffix == std::string::npos
            ? 0 : std::count_if (name.begin() + static_cast<std::ptrdiff_t> (suffix), name.end(), startsCharacter);
        const bool keepSuffix = suffixLength > 0 && suffixLength <= 11;
        auto headLength = maxLength - (keepSuffix ? suffixLength : 0);
        const auto cut = std::find_if (name.begin(), name.end(), [&] (char c)
        {
            return startsCharacter (c) && headLength-- == 0;
        });
        name.erase (cut, keepSuffix ? name.begin() + static_cast<std::ptrdiff_t> (suffix) : name.end());
        return name;
    }

    static std::string trackStemName (int trackIndex, const std::string& trackName)
    {
        auto safeName = dusk::text::trim (trackName);
        if (safeName == std::to_string (trackIndex + 1))
            return "track";
        safeName = legalStemName (std::move (safeName));
        return safeName.empty() ? "track" : safeName;
    }

    static std::filesystem::path stemPathWithSuffix (const std::filesystem::path& base, const std::string& suffix)
    {
        auto stem = base.stem().u8string();
        if (stem.empty()) stem = "bounce";
        return base.parent_path() / std::filesystem::u8path (stem + suffix);
    }

    template <typename Visitor>
    static void visitStemRoutes (const Session& session, Visitor&& add)
    {
        // The per-track send fan-out indexes the per-lane array below.
        static_assert (ChannelStripParams::kNumAuxSends == Session::kNumAuxLanes,
                       "aux-send count must match the aux-lane count");

        std::array<bool, (size_t) Session::kNumBuses>    busActive {};
        std::array<bool, (size_t) Session::kNumAuxLanes> auxActive {};

        for (int t = 0; t < Session::kNumTracks; ++t)
        {
            const auto& tr = session.track (t);
            const bool hasContent = ! tr.regions.empty()
                                  || ! tr.midiRegions.current().empty();
            const bool armed = tr.recordArmed.load (std::memory_order_relaxed);
            if (! (hasContent || armed)) continue;

            add (StemTarget::Kind::Track, t, "", tr.name);

            for (int a = 0; a < Session::kNumBuses; ++a)
                if (tr.strip.busAssign[(size_t) a].load (std::memory_order_relaxed))
                    busActive[(size_t) a] = true;
            for (int a = 0; a < ChannelStripParams::kNumAuxSends; ++a)
            {
                // The audio thread follows liveAuxSendDb, which automation
                // can raise even when the knob rests at the off sentinel -
                // a send lane with points makes the aux potentially audible.
                const bool manualOn =
                    tr.strip.auxSendDb[(size_t) a].load (std::memory_order_relaxed)
                        > ChannelStripParams::kAuxSendOffDb;
                const auto param = (AutomationParam) ((int) AutomationParam::AuxSend1 + a);
                const bool automated =
                    ! tr.automationLanes[(size_t) param].pointsConst().empty();
                if (manualOn || automated)
                    auxActive[(size_t) a] = true;
            }
        }

        for (int a = 0; a < Session::kNumBuses; ++a)
            if (busActive[(size_t) a])
                add (StemTarget::Kind::Bus, a, "bus" + std::to_string (a + 1), session.bus (a).name);
        for (int a = 0; a < Session::kNumAuxLanes; ++a)
            if (auxActive[(size_t) a])
                add (StemTarget::Kind::Aux, a, "aux" + std::to_string (a + 1), session.auxLane (a).name);
    }

    void run() override;
    void holdAssetRenderPause() noexcept;
    void releaseAssetRenderPause() noexcept;

    // The engine's render claim (AudioEngine::claimRender), refused with a
    // start error while another BounceEngine has it.
    bool claimEngine();
    void releaseEngine() noexcept;

    // Detaches the engine from the device and prepares it for an offline render,
    // through runOnMessageThread, whose result it returns.
    bool takeEngineOffline();

    // Whether something the render plays has gone missing since it began: a
    // sample of a soundfont or a track's audio that could not be read, or a
    // plug-in that stopped. Sets the error, naming the track or aux.
    bool audioLost();

    // Last step of run(): the claim goes first, so that whoever sees
    // isRendering() turn false can start the next render at once.
    void finishRun (bool succeeded);

    // Run fn on the message thread and block the worker until it completes.
    // The offline render detaches the audio device and re-prepares the engine,
    // which reaches every hosted plugin's activate/deactivate - CLAP (and the
    // VST3/LV2 contracts) require those on the MAIN thread, and a live plugin
    // editor keeps pumping its GUI on the real message thread during the bounce,
    // so the (de)activate must be serialised there, not run on this worker.
    // Runs fn inline when already on the message thread (the synchronous freeze
    // path) or when no MessageManager exists (headless tests). Polls so app
    // shutdown (stopThread -> signalThreadShouldExit) can't deadlock the worker
    // against ~BounceEngine's join.
    // Returns true iff fn ran to completion. Returns false when the call is
    // abandoned - the message queue rejected the post (message manager quitting)
    // or shutdown asked the worker to exit before fn ran. A false return means
    // the engine was NOT detached/re-prepared (or re-attached), so the caller
    // must unwind without touching engine state.
    bool runOnMessageThread (std::function<void()> fn);

    // Drive one offline callback block. A concurrent process-gate early-out
    // does not advance engine state, so wait for the gate and retry instead of
    // committing its silent output. Returns false when cancelled, when the
    // process gate stays raised past the bounded retry window, or when
    // something other than the render moved or stopped what it plays.
    bool processOfflineBlock (const float* const* inputChannelData,
                              int numInputChannels,
                              float* const* outputChannelData,
                              int numOutputChannels,
                              int numSamples,
                              const device::CallbackContext& context);

    // The render owns the stage, the transport and the mastering player. A block
    // played after someone else stopped or moved them would go into the file as
    // if it belonged there. watchPlayback notes where a render that has just been
    // set in motion stands; playbackUndisturbed compares after each block.
    void watchPlayback() noexcept;
    bool playbackUndisturbed() const noexcept;

    AudioEngine& engine;
    Session&     session;
    const int    renderOversamplingFactor;

    RenderDestination output;
    std::filesystem::path masteringSource;   // Mode::MasteringChain: the mix it reads
    std::set<std::filesystem::path> trackAudio;   // what the session's tracks play
    std::filesystem::path freezeOutput;
    // Mode::Stems: what collectStemTargets found when start() ran on the
    // message thread, before the worker exists. The worker only reads it.
    std::vector<StemDestination> stemTargets;
    double       renderSampleRate = 0.0;
    int          renderBlockSize  = 1024;
    std::int64_t  totalSamples     = 0;
    Mode         renderMode       = Mode::MasterMix;
    Format       renderFormat     = Format::Wav;
    bool         renderRealtime   = false;
    int          renderBitrateKbps = 320;
    int          renderWavBitDepth = 24;
    int          freezeTrackIndex = -1;   // Mode::FreezeTrack target
    std::int64_t  freezeLenSamples = 0;
    std::int64_t  playedUpTo       = 0;   // transport position after the last block
    std::uint64_t playerRevision   = 0;

    std::atomic<bool>  rendering        { false };
    std::atomic<bool>  cancelRequested  { false };
    std::atomic<bool>  pauseHeld        { false };
    std::atomic<bool>  engineClaimed    { false };
    std::atomic<float> progress         { 0.0f };
    std::atomic<std::int64_t> renderedSamples { 0 };
    std::atomic<int>   totalStemsToRender { 0 };
    std::string lastError;
    mutable std::mutex lastErrorLock;

    void setError (std::string message);
    bool prepareRender (double sampleRate, int blockSize, double tailSeconds, Mode mode,
                        Format format, int mp3BitrateKbps, int wavBitDepth, bool realtimeCapture);
    bool setOutput (RenderDestination destination, const char* unresolved);
    bool launchRender();
    std::int64_t computeBounceLength (double sampleRate, double tail) const;

    struct StagedRender;
    // Opens renders[index]. The ones before it are open already.
    std::unique_ptr<dusk::audio::IFileWriteSink>
        makeStagedWriter (const RenderDestination& destination, std::string& errOut,
                          std::vector<StagedRender>& renders, std::size_t index) const;

    // Puts finished renders in place of their targets, all of them or none.
    // Returns what went wrong, empty when they are all in place.
    std::string publish (std::vector<StagedRender>& renders);

    // Ends a render whose files are closed: publishes them when it succeeded
    // and nobody cancelled, and removes the temporary files either way. Reads
    // the cancel once, so a set already in place is never reported cancelled.
    bool finishRenders (std::vector<StagedRender>& renders, bool succeeded);

    // A failed sink open cleans up a path this call created or truncated.
    std::unique_ptr<dusk::audio::IFileWriteSink>
        makeWriter (const std::filesystem::path& path, std::string& errOut) const;

    // Stem-tap registry plumbing shared by the offline and realtime stem
    // renders. Arm and clear must cover the same tap set or a render leaves
    // the audio thread accumulating into a freed scratch.
    void armStemTap (const StemDestination& target, float* l, float* r);
    void clearAllStemTaps();

    // Per-kind lead-in: how far behind the timeline that kind's tap runs (see
    // AudioEngine::getTrackOutputLatencySamples and its siblings).
    std::int64_t leadInFor (StemTarget::Kind kind) const;

    bool runStemsMode();
    bool letMixerRest (double seconds);
    bool runRealtimeMode();
};
} // namespace duskstudio
