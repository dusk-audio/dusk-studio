#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <vector>
#include "audiofile/BufferedFileReader.h"
#include "audiofile/ReaderFillPool.h"
#include "../foundation/PlanarBuffer.h"
#include "../session/Session.h"

namespace duskstudio
{
class Transport;

// Shared workers keep immutable sample windows near the playhead resident.
// The audio thread reads those windows and returns silence on a miss.
class PlaybackEngine
{
public:
    explicit PlaybackEngine (Session& s, bool startFillWorkers = true);
    ~PlaybackEngine();

    // Pre-allocate scratch for the largest block. Must run before any
    // audio-thread readForTrack so the RT path never allocates.
    void prepare (int maxBlockSize, double sampleRate = 48000.0);
    void primeAt (std::int64_t playhead);
    bool locateReadyRt (std::int64_t target, int numSamples,
                        std::int64_t loopStart, std::int64_t loopEnd) noexcept;
    void finishLocateBlockRt (std::int64_t committedPosition, bool keepSeek) noexcept;
    void beginAudioBlock (std::int64_t playhead, std::int64_t loopStart,
                           std::int64_t loopEnd) noexcept;
    dusk::audio::ReaderFillPool::Stats readerStats() const { return fillPool.stats(); }

    // Lets preparePlayback read the loop range so it can pre-cache the
    // loop-start samples. Called once at AudioEngine construction.
    void bindTransport (const Transport& t) noexcept { transport = &t; }

    // Open readers for every region. Regions sorted by timelineStart so
    // the audio thread can early-out past blocks. Honour plays the session's
    // take audition in place of that track's regions; renders never pass it.
    enum class Audition { Ignore, Honour };
    void preparePlayback (Audition audition = Audition::Ignore);
    void stopPlayback();
    // How many times streams have been built: every track's by preparePlayback,
    // or one track's by refreshTrackPlayback. Message thread; lets a check prove
    // that an edit over many regions rebuilt once.
    std::uint64_t rebuildCount() const noexcept { return rebuilds; }
    // How many rebuilds service() has handed to the audio thread. Message
    // thread; lets a check prove that an edit of several actions swapped a
    // track's streams once.
    std::uint64_t swapCount() const noexcept { return swaps; }

    // The take the streams play in place of its track's regions, as the last
    // preparePlayback left them; none when they play no audition. Message thread.
    Session::TakeAudition playingAudition() const noexcept
    {
        return { auditionedTrack.load (std::memory_order_relaxed),
                 auditionedTake.load (std::memory_order_relaxed) };
    }

    // Rebuilds one track's streams while the transport rolls, so a comp edit or a
    // take solo is heard at once: the new streams are built and warmed here, and
    // service() hands them to the audio thread once their readers hold the audio
    // at the playhead, however long that takes, except that a reader whose file
    // has stopped reading holds it back for 300 ms at most. The audio thread then
    // crossfades from the old streams to the new ones. A newer rebuild of the
    // same track replaces one still waiting, so nothing built here reaches the
    // audio thread before service() runs: an edit of several actions, each
    // rebuilding the track, is heard as its last rebuild and never as one made
    // part-way through. Message thread; does nothing unless the streams are live.
    void refreshTrackPlayback (int trackIndex, Audition audition);

    // Hands warmed rebuilds to the audio thread and frees the streams it has
    // finished with. Message thread, called often while the transport rolls,
    // and never inside an edit.
    void service();

    // Whether a rebuild is waiting to be handed over or the audio thread has
    // handed streams back, so service() still has something to do.
    bool hasPendingWork() const noexcept;

    // Tests only: open every reader without its background thread and fill it
    // at once, so a rebuild is warm the moment it is built.
    void setSynchronousReadersForTest (bool synchronous) noexcept { synchronousReaders = synchronous; }
    bool pumpReadersForTest() { return fillPool.pumpOnce(); }
    void settleReadersForTest() { fillPool.settleForTest(); }
    void holdLocateReadyForTest (bool hold) noexcept
    {
        locateReadyHeld.store (hold, std::memory_order_relaxed);
    }
    // Tests only: how many frames a locate waits for warm readers before it
    // commits regardless. prepare() sets it from the sample rate.
    void setLocateWaitForTest (std::int64_t frames) noexcept { locateWaitLimit = frames; }
    // Tests only: how long a rebuild waits for a reader whose file stopped reading.
    void setRebuildFailureGraceForTest (std::chrono::milliseconds grace) noexcept { rebuildFailureGrace = grace; }
    // How many track stream sets exist, for tests that prove none leak.
    static int liveStreamCountForTest() noexcept;
    // Tests only: hold the audio thread in flight, as a callback stuck mid-read does.
    void holdAudioReadForTest (bool hold) noexcept
    {
        audioInFlight.fetch_add (hold ? 1 : -1, std::memory_order_seq_cst);
    }

    // Hot-update region gain + mute on the live snapshot without
    // rebuilding readers. Matches streams to AudioRegion entries by
    // (file, timelineStart, lengthInSamples) - structural changes
    // (split / join / move) fall through to the next preparePlayback.
    void refreshLiveRegionParams();

    // Where a track's regions, sounding now or not, meet its strip: at the top
    // of its chain, or on its tape return for a take printed through that
    // chain. A track playing its frozen file has the chain's route only.
    struct Routes
    {
        bool chain = false;
        bool tape = false;
    };

    // Sums every active region for `trackIndex` at `playheadSamples`
    // into outL (always written) and outR (nullptr for mono). Regions
    // sum additively for punch crossfades.
    //
    // When loopEnd > loopStart the read is LOOP-AWARE: a block that
    // crosses loopEnd is split at the boundary and the remainder reads
    // from loopStart, matching the transport's post-block wrap, so the
    // seam never plays material past the loop point or skips the loop
    // downbeat. A short raised-cosine declick ramp is applied around
    // each in-block seam. Pass -1/-1 for a plain linear read.
    //
    // With a tape pair (tapeR nullptr for mono), the regions the strip printed
    // go there instead of into outL / outR. The pair is written only when the
    // result says tape.
    //
    // cutShort says the block has silence where a region holds audio: its file
    // could not be opened or read, or was too slow. A render stops at one.
    struct BlockRead : Routes
    {
        bool cutShort = false;
    };
    BlockRead readForTrack (int trackIndex, std::int64_t playheadSamples,
                            float* outL, float* outR, int numSamples,
                            std::int64_t loopStart = -1,
                            std::int64_t loopEnd   = -1,
                            float* tapeL = nullptr,
                            float* tapeR = nullptr) noexcept;

    // The routes the track's streams take, for a block that may read none of
    // them. Where the block plays nothing of the track, unheard or with nothing
    // to play, a rebuild that waits is taken at once. Audio thread.
    Routes routesRt (int trackIndex, bool heard) noexcept;

    // Whether playback that starts at `position` cuts into one of the track's
    // regions, rather than starting on its first sample or ahead of it. Audio
    // thread.
    bool cutsIntoRegionRt (int trackIndex, std::int64_t position) noexcept;

    // Whether the track's streams had a route to its strip's chain in the last
    // block that ran, a rebuild still fading out included. Message thread.
    bool feedsChain (int trackIndex) const noexcept
    {
        return slots[(size_t) trackIndex].feedsChain.load (std::memory_order_relaxed);
    }

private:
    Session& session;
    const Transport* transport = nullptr;
    std::uint64_t rebuilds = 0;
    std::uint64_t swaps = 0;
    dusk::audio::ReaderFillPool fillPool;
    struct ReaderDeleter
    {
        dusk::audio::ReaderFillPool* pool = nullptr;
        void operator() (dusk::audio::BufferedFileReader* reader) const noexcept
        {
            if (reader == nullptr) return;
            if (pool != nullptr) pool->remove (*reader);
            delete reader;
        }
    };

    // A field refreshLiveRegionParams changes while the audio thread reads it.
    // Copying one, which only building a stream does, reads it relaxed too.
    template <typename T>
    class LiveField
    {
    public:
        LiveField (T v) noexcept : value (v) {}
        LiveField (const LiveField& o) noexcept : value (o.load()) {}
        LiveField& operator= (const LiveField& o) noexcept { store (o.load()); return *this; }

        T    load() const noexcept { return value.load (std::memory_order_relaxed); }
        void store (T v) noexcept  { value.store (v, std::memory_order_relaxed); }

    private:
        std::atomic<T> value;
    };

    struct RegionStream
    {
        std::unique_ptr<dusk::audio::BufferedFileReader, ReaderDeleter> reader { nullptr, ReaderDeleter {} };
        std::filesystem::path sourcePath;
        std::int64_t timelineStart   = 0;
        std::int64_t lengthInSamples = 0;
        std::int64_t sourceOffset    = 0;
        std::int64_t fadeInSamples   = 0;
        std::int64_t fadeOutSamples  = 0;
        FadeShape   fadeInShape     = FadeShape::Linear;
        FadeShape   fadeOutShape    = FadeShape::Linear;
        // Implicit-crossfade overlap windows in TIMELINE samples. Set
        // after sort: head fades in over overlapPrevLen, tail fades
        // out over overlapNextLen, both EqualPower so summed power
        // stays ~unity. Explicit per-region fades take precedence in
        // their window.
        std::int64_t overlapPrevLen  = 0;
        std::int64_t overlapNextLen  = 0;
        int         numChannels     = 1;
        bool        onTape          = false;
        // refreshLiveRegionParams overwrites these while the audio thread
        // reads them; a block that reads one a block stale is benign.
        LiveField<float> gainLinear { 1.0f };
        LiveField<bool>  muted      { false };

        // Loop-start pre-cache. The reader's window follows playback
        // forward, so the backward seek at every loop wrap misses and
        // returns silence until the prefetch thread catches up - an
        // audible dropout at the top of every cycle. These hold
        // the region's raw source samples for the timeline window
        // [loopCacheTimelineStart, +loopCacheLen), filled on the message
        // thread before publication. The audio thread serves reads from here
        // while the reader re-warms. Its absolute timeline samples remain
        // valid when the loop range changes.
        std::vector<float> loopCacheL, loopCacheR;
        std::int64_t        loopCacheTimelineStart = -1;
        int                loopCacheLen           = 0;
    };

    struct PerTrackStream
    {
        PerTrackStream() noexcept;
        ~PerTrackStream();
        PerTrackStream (const PerTrackStream&) = delete;
        PerTrackStream& operator= (const PerTrackStream&) = delete;

        std::vector<RegionStream> regions;  // sorted by timelineStart
        // Where the timeline has a region that is not muted, but whose file
        // would not open.
        struct Gap { std::int64_t start = 0, end = 0; };
        std::vector<Gap> unreadable;
        // Audio thread: whether the last read of these streams lost audio.
        bool cutShort = false;
        Routes routes;
        bool loopCacheReady = true;
        std::int64_t loopCacheStart = -1;
        std::int64_t warmStart = 0, warmEnd = 0;
        std::uint32_t warmLocateSerial = 0;
        // Set at build time and read only by the message thread: an auditioned
        // take plays whole, so its regions' gain and mute never apply.
        TakeId auditioned = 0;
    };

    // One track's streams. While they are live, the audio thread owns `current`
    // and the crossfade state; the message thread only publishes to `incoming`
    // and takes back what the audio thread leaves in `retired`. While they are
    // not, the message thread owns everything.
    struct TrackSlot
    {
        std::atomic<PerTrackStream*> current { nullptr };
        std::atomic<PerTrackStream*> incoming { nullptr };
        std::array<std::atomic<PerTrackStream*>, 4> retired {};
        // The streams being faded out, and how far the fade has run; -1 when
        // none is running. A fade that has run its course but whose streams
        // found no free retired entry holds here until one frees.
        PerTrackStream* fadingFrom = nullptr;
        int             fadePos    = -1;
        std::atomic<bool> feedsChain { false };
    };
    std::array<TrackSlot, Session::kNumTracks> slots;

    // A rebuild built and warming, not yet handed to the audio thread.
    struct PendingSwap
    {
        std::unique_ptr<PerTrackStream> stream;
        TakeId auditioned = 0;
        std::chrono::steady_clock::time_point builtAt {};
    };
    std::array<PendingSwap, Session::kNumTracks> pending;
    std::array<Audition, Session::kNumTracks> requestedAudition {};
    // A capture plan keeps its loop head even when the live brackets move.
    std::atomic<std::int64_t> effectiveLoopStart { -1 };
    std::int64_t cachedLoopStart = -1;
    std::chrono::steady_clock::time_point nextLoopCacheAttempt {};
    bool synchronousReaders = false;
    bool pinStreamsForLocateBlock = false;
    std::atomic<bool> locateReadyHeld { false };
    // Audio thread: the locate target being waited on and the frames waited so far.
    std::int64_t locateWaitTarget = std::numeric_limits<std::int64_t>::min();
    std::int64_t locateWaited = 0;
    std::int64_t locateWaitLimit = 14400;
    std::chrono::milliseconds rebuildFailureGrace { 300 };
    std::atomic<std::uint32_t> refreshRequests { 0 };

    // One track's streams, readers opened and warmed at `warmAt`, loop cache
    // primed. `auditioned` is set to the take played in place of its regions,
    // or 0. Null when the track has nothing to play.
    std::unique_ptr<PerTrackStream> buildTrackStream (int trackIndex, Audition audition,
                                                      std::int64_t warmAt, TakeId& auditioned);
    void publish (int trackIndex, std::int64_t playhead, std::uint32_t locateSerial);
    // Whether every reader holds the audio from `playhead` a short way on, or with
    // `passFailing`, has at least stopped reading, so cannot do better than silence.
    std::int64_t swapWarmFrames() const noexcept;
    bool readersHoldFrom (const PerTrackStream& stream, std::int64_t playhead,
                          bool passFailing = false) const noexcept;
    static bool canAdopt (const PerTrackStream&, std::int64_t playhead, int numSamples,
                          std::int64_t loopStart, std::int64_t loopEnd,
                          std::uint32_t locateSerial) noexcept;
    void freeSlot (TrackSlot& slot);
    bool locateWarmRt (std::int64_t target, int numSamples, int warmFrames, bool looping,
                       std::int64_t loopStart, std::int64_t loopEnd) const noexcept;
    void resetLocateWait() noexcept;

    // Where a read sums: the chain's pair and the tape return's, which is null
    // when every region goes to the chain's. A null right is a mono read.
    struct Outputs
    {
        float* left = nullptr;
        float* right = nullptr;
        float* tapeLeft = nullptr;
        float* tapeRight = nullptr;

        std::array<float*, 4> channels() const noexcept { return { left, right, tapeLeft, tapeRight }; }
    };

    static Routes routesOf (const TrackSlot& slot) noexcept;
    // Hands streams that have faded out back to the message thread to be freed.
    // With every retired entry still taken they wait here, and so does the next
    // rebuild.
    static void retireFadedRt (TrackSlot& slot) noexcept;

    // One track's streams summed into the outputs, loop-aware as readForTrack
    // describes. Returns the first incomplete span's offset, or numSamples, and
    // notes in the stream whether anything was lost. The outputs must be cleared
    // first.
    int readStream (PerTrackStream& stream, std::int64_t playheadSamples, const Outputs& out,
                     int numSamples, std::int64_t loopStart, std::int64_t loopEnd) noexcept;

    // The track whose streams play an auditioned take, which
    // refreshLiveRegionParams must leave alone, and that take. Written on the
    // same threads as streams (the message thread, or a render's worker with
    // the device detached), so the editor can read them while a render runs;
    // never read by the audio thread.
    std::atomic<int> auditionedTrack { -1 };
    std::atomic<TakeId> auditionedTake { 0 };

    // One linear (non-wrapping) read span summed into the outputs at
    // outOffset. The public readForTrack handles clearing, the in-flight
    // guard and loop splitting, then delegates here per span.
    int readSpanForTrack (PerTrackStream& slot, std::int64_t spanStart,
                           const Outputs& out, int outOffset,
                           int numSamples) noexcept;

    // Fill one track's loop-start caches for the given head. Message
    // thread, before the audio thread can see the streams.
    static bool primeLoopCache (PerTrackStream& stream, std::int64_t loopStart);

    // Audio thread bumps audioInFlight BEFORE inspecting streamsActive /
    // the live streams and decrements on exit. stopPlayback clears streamsActive
    // then spins until zero before destroying the readers. Closes the UAF
    // window where a callback that latched Playing is still summing
    // regions while the message thread tears the streams down.
    //
    // The stop's store to streamsActive then load of audioInFlight, against
    // readForTrack's bump then load of streamsActive, is Dekker's pattern, as
    // in RecordManager and MasteringPlayer: all four are seq_cst. With
    // release/acquire each side's load may pass its own store (store
    // buffering), so the stop can read zero while a lane still reads
    // streamsActive true and sums a stream that is being freed.
    std::atomic<bool> streamsActive { false };
    std::atomic<int>  audioInFlight { 0 };

    struct AudioInFlightScope
    {
        std::atomic<int>& c;
        AudioInFlightScope (std::atomic<int>& a) noexcept : c (a)
            { c.fetch_add (1, std::memory_order_seq_cst); }
        ~AudioInFlightScope() noexcept
            { c.fetch_sub (1, std::memory_order_release); }
    };

    dusk::audio::PlanarBuffer readScratch;
    // Where the streams being faded out are read during a crossfade.
    dusk::audio::PlanarBuffer fadeScratch;
};
} // namespace duskstudio
