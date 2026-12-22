#pragma once

#include <juce_core/juce_core.h>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "../foundation/MidiBuffer.h"
#include "../foundation/SpscIndexFifo.h"
#include "../session/Session.h"
#include "audiofile/ThreadedFileWriter.h"
#include "audiofile/WriterDrainPool.h"
#include "MidiCaptureStream.h"
#include "../session/MidiRecoveryWriter.h"
#include "MidiMergePlayback.h"

namespace dusk::audio { struct WriteSpec; }

namespace duskstudio
{
// Per-track threaded WAV writer. Created on the message thread at
// startRecording, written from the audio thread (lock-free ring),
// drained by a shared WriterDrainPool disk thread, finalized on the
// message thread at stopRecording.
class RecordManager
{
    struct PerTrackMidi;

public:
    using WriteSinkFactory = std::function<std::unique_ptr<dusk::audio::IFileWriteSink> (
        const std::filesystem::path&, const dusk::audio::WriteSpec&)>;
    // One attempt at reading back how many frames a finished take's file holds;
    // nullopt when the file could not be opened.
    using PersistedFrameProbe = std::function<std::optional<std::int64_t> (
        const std::filesystem::path&)>;
    explicit RecordManager (Session& s);
    RecordManager (Session& s, WriteSinkFactory factory, PersistedFrameProbe probe = {});
    ~RecordManager();

    // Immutable message-thread snapshot supplied when a loop-record gesture
    // starts. capture is the already punch-intersected portion of the loop;
    // an enabled plan must satisfy loopStart <= captureStart < captureEnd <= loopEnd.
    struct LoopCapturePlan
    {
        bool enabled = false;
        std::int64_t loopStartSample = 0;
        std::int64_t loopEndSample = 0;
        std::int64_t captureStartSample = 0;
        std::int64_t captureEndSample = 0;
    };

    class PreparedMidiCapture
    {
    public:
        ~PreparedMidiCapture();
        PreparedMidiCapture (PreparedMidiCapture&&) noexcept;
        PreparedMidiCapture& operator= (PreparedMidiCapture&&) noexcept;
        bool hasTracks() const noexcept;

    private:
        friend class RecordManager;
        PreparedMidiCapture();
        std::array<std::unique_ptr<PerTrackMidi>, Session::kNumTracks> captures;
        bool merge = false;
        bool loop = false;
    };

    // Owns unpublished storage. Keep the handle alive until processing resumes
    // so rejected or displaced buffers are also reclaimed outside suspension.
    PreparedMidiCapture prepareMidiCapture (bool loopCapture);

    // Fixed-size coordinate handed to all armed-track writes for one split
    // device callback span. transportStart passed to the coordinate method is
    // the timeline position at callbackBaseOffset; inputOffset returned here is
    // absolute in the original callback. Audio advances its channel pointers by
    // inputOffset, while MIDI keeps passing the unsliced original buffer.
    struct LoopCaptureSpan
    {
        int passOrdinal = 0;              // 1-based; 0 is legacy/non-loop
        std::int64_t timelineStart = 0;   // absolute captured position
        int callbackBaseOffset = 0;
        int inputOffset = 0;              // absolute in original callback
        int numSamples = 0;
        bool startsPass = false;
        bool endsPass = false;
    };

    // Message thread. False if no tracks armed. latencyOffsetSamples is
    // subtracted from committed AUDIO region starts (see stopRecording) to
    // compensate for input round-trip delay; the write gate and MIDI
    // placement are unaffected.
    bool startRecording (double sampleRate, std::int64_t startSample,
                          int latencyOffsetSamples = 0);
    bool startRecording (double sampleRate, std::int64_t startSample,
                          int latencyOffsetSamples,
                          const LoopCapturePlan& loopCapturePlan);
    bool startRecording (double sampleRate, std::int64_t startSample,
                          int latencyOffsetSamples,
                          const LoopCapturePlan& loopCapturePlan,
                          PreparedMidiCapture&& prepared,
                          std::optional<std::int64_t> linearMidiEndSample = std::nullopt);

    LoopCaptureSpan coordinateLoopCaptureSpan (int passOrdinal,
                                                std::int64_t transportStartSample,
                                                int callbackBaseOffset,
                                                int remainingSamples) const noexcept;
    void beginLoopCaptureSpan (const LoopCaptureSpan& span) noexcept;
    const LoopCapturePlan& getLoopCapturePlan() const noexcept { return loopPlan; }
    std::uint32_t getActiveCaptureTrackMask() const noexcept
    {
        return activeCaptureTrackMask.load (std::memory_order_acquire);
    }
    std::uint32_t getActiveMidiCaptureTrackMask() const noexcept
    {
        return activeMidiCaptureTrackMask.load (std::memory_order_acquire);
    }
    std::uint32_t getActiveStereoCaptureTrackMask() const noexcept
    {
        return activeStereoCaptureTrackMask.load (std::memory_order_acquire);
    }
    // The audio tracks whose PRINT was on when the recording started.
    std::uint32_t getActivePrintCaptureTrackMask() const noexcept
    {
        return activePrintCaptureTrackMask.load (std::memory_order_acquire);
    }

    // Message thread. Closes writers, finalizes WAV, adds each pass as a take
    // on its track and places the newest on the timeline. Waits for any
    // audio-thread call already inside the recorder to leave first, however
    // long that takes, so a stop always commits its take.
    void stopRecording (std::int64_t endSample);

    // Audio thread. R == nullptr for mono. numSamples == 0 early-returns.
    void writeInputBlock (int trackIndex,
                            const float* L,
                            const float* R,
                            int numSamples,
                            const LoopCaptureSpan* explicitLoopSpan = nullptr) noexcept;

    // Audio thread. A null end removes the linear punch-out boundary.
    void setLinearMidiCaptureEndSample (std::optional<std::int64_t> endSample) noexcept;

    // Audio thread. blockStartFromRecord can be negative during count-in
    // pre-roll; events with negative sample positions are dropped at
    // drain time. Lock-free push into a pre-sized ring.
    void writeMidiBlock (int trackIndex,
                          const dusk::MidiBuffer& events,
                          std::int64_t blockStartFromRecord,
                          const LoopCaptureSpan* explicitLoopSpan = nullptr,
                          int numSamples = 0) noexcept;

    // The callback must not retain the pointer: its guard keeps capture
    // teardown out until reclamation and scheduling have both finished.
    template <typename Fn>
    void withPendingMidiPlayback (int trackIndex, Fn&& fn) noexcept
    {
        const AudioInFlightScope reading (audioInFlight);
        MidiMergePlayback* pending = nullptr;
        if (active.load (std::memory_order_seq_cst)
            && trackIndex >= 0 && trackIndex < Session::kNumTracks)
        {
            const auto& capture = midiCaptures[(std::size_t) trackIndex];
            if (capture) pending = capture->pendingPlayback.get();
        }
        fn (pending);
    }

    // The mode is fixed for a gesture and remains available after stop.
    bool isMidiMergeCapture() const noexcept { return midiMergeCapture; }
    // Message-thread snapshots; serviceMidiCapture refreshes unfinished notes.
    std::int64_t midiCaptureTimelineStart() const noexcept
    {
        return loopPlan.enabled ? loopPlan.captureStartSample : recordStartSample;
    }
    const MidiCapturePreview* midiCapturePreview (int trackIndex) const noexcept;
    void serviceMidiCapture();
    void beginMidiJournals (midirecovery::Journal& journal, const std::filesystem::path& folder);

    struct CapturedMidiTrackPass
    {
        int trackIndex = -1;
        MidiCapturedPass pass;
        std::uint64_t journalId = 0;
    };
    struct CapturedMidiPassGroup
    {
        std::uint64_t gestureId = 0;
        int passOrdinal = 1;
        std::int64_t timelineStart = 0;
        double capturedSampleRate = 0.0;
        float capturedBpm = 0.0f;
        std::vector<CapturedMidiTrackPass> tracks;

        // One track's pass as played: a region where the pass started, before
        // any merge.
        MidiRegion regionOf (const CapturedMidiTrackPass& captured) const;
    };
    std::vector<CapturedMidiPassGroup> takeMidiPassGroups();

    struct RecordedMidiPass
    {
        int trackIndex = -1;
        MidiRegion pass;
        std::uint64_t journalId = 0;
        int passOrdinal = 1;
    };
    // Message thread. Each pass with notes or controls the last stopRecording
    // took with Merge off, oldest first on each track, as a region where it was
    // played: a linear take's new region without the regions it covered, and
    // each pass of a loop take, those too old to stay among a region's previous
    // takes included when they hold events of their own. Taking them leaves
    // none. Merge passes come through takeMidiPassGroups instead.
    std::vector<RecordedMidiPass> takeRecordedMidiPasses();

    // True from startRecording until stopRecording, which is also exactly how
    // long a take's WAV has no region pointing at it.
    bool isActive() const noexcept { return active.load (std::memory_order_acquire); }

    bool isLoopCaptureActive() const noexcept
    {
        // startRecording writes loopPlan before its release-store to active.
        // The short-circuit keeps the non-atomic immutable plan behind the
        // acquire load on the message-thread status path.
        return active.load (std::memory_order_acquire) && loopPlan.enabled;
    }

    // The armed tracks whose take file or writer the last start could not
    // create (disk full, permission denied, folder missing). TransportBar
    // names them, so that no take is lost silently.
    const std::vector<int>& getLastSetupFailures() const noexcept
    {
        return lastSetupFailures;
    }

    // For a Record that is refused before it gets to startRecording, which
    // would leave the list of an earlier one standing.
    void clearSetupFailures() noexcept { lastSetupFailures.clear(); }

    // Loop passes one gesture can keep per audio track. The pass bounds are
    // sized with the writer at startRecording; a pass past the limit is not
    // written and is reported as LoopPassLimit, and no earlier pass is dropped.
    static constexpr int kMaxLoopPassesPerGesture = 1024;

    // Mid-take errors latched at stopRecording. LoopPassLimit counts passes.
    enum class RecordErrorKind { WavWrite, MidiOverflow, OffsetConsumedTake, LoopPassLimit };
    struct RecordError
    {
        int trackIndex;
        RecordErrorKind kind;
        std::uint64_t    count;
    };
    const std::vector<RecordError>& getLastRecordErrors() const noexcept
    {
        return lastRecordErrors;
    }
    void clearLastRecordErrors() noexcept { lastRecordErrors.clear(); }
    // The body of the alert that lists them at Stop.
    static std::string describeRecordErrors (const std::vector<RecordError>& errors);

    // BEFORE / AFTER snapshots so AudioEngine can wrap stopRecording
    // in an UndoableAction (Ctrl+Z reverts the take).
    struct TrackCommitDiff
    {
        int                       trackIndex = -1;
        std::vector<AudioRegion>  audioBefore;
        std::vector<AudioRegion>  audioAfter;
        std::vector<MidiRegion>   midiBefore;
        std::vector<MidiRegion>   midiAfter;
        std::vector<AudioTake>    takesBefore;
        std::vector<AudioTake>    takesAfter;
    };
    const std::vector<TrackCommitDiff>& getLastCommitDiff() const noexcept
    {
        return lastCommitDiff;
    }
    void clearLastCommitDiff() noexcept { lastCommitDiff.clear(); }

    // Tests only. Holds audioInFlight up the way an audio-thread call still
    // inside writeInputBlock would, which is what a stop has to wait out.
    void holdAudioInFlightForTest (bool held) noexcept
    {
        if (held) audioInFlight.fetch_add (1, std::memory_order_seq_cst);
        else      audioInFlight.fetch_sub (1, std::memory_order_release);
    }

    // Tests only. While audioInFlight is held, each pass of the wait for the
    // audio thread calls the observer instead of yielding or sleeping, so a
    // test can let go of the hold after a chosen number of passes.
    using AudioWaitObserverForTest = void (*) (void* context);
    void setAudioWaitObserverForTest (void* context, AudioWaitObserverForTest observer) noexcept
    {
        audioWaitContext = context;
        audioWaitObserver = observer;
    }

private:
    template <typename MidiEvents>
    void writeMidiBlockImpl (int trackIndex,
                             const MidiEvents& events,
                             std::int64_t blockStartFromRecord,
                             const LoopCaptureSpan* explicitLoopSpan,
                             int numSamples) noexcept;
    void collectMidiPasses (int trackIndex);
    // Ticks from the capture's start, through the captured tempo map or, without
    // one, at captureTicksBpm.
    std::int64_t midiCaptureTicksAt (std::int64_t sample) const noexcept;

    // Message thread, with active false and audioInFlight at zero. Drops
    // whatever capture is still held without committing it.
    void discardUncommittedTake();

    // Message thread, after active went false. Returns once no audio-thread
    // call is inside the recorder.
    void waitForAudioThreadToLeave() const;

    Session& session;
    WriteSinkFactory writeSinkFactory;
    PersistedFrameProbe persistedFrameProbe;

    struct PassDescriptor
    {
        std::int64_t sourceOffset = 0;
        std::int64_t lengthInSamples = 0;
        int passOrdinal = 0;
        bool endsPass = false;
        bool writeFailed = false;
    };

    struct PerTrackWriter
    {
        // The destructor may reject a final flush; this status outlives it.
        std::atomic<bool> sinkWriteFailed { false };
        std::unique_ptr<dusk::audio::ThreadedFileWriter> writer;
        juce::File file;
        std::int64_t framesWritten = 0;
        int numChannels = 1;
        bool printed = false;
        StripSettingsId stripSettings = 0;
        std::atomic<std::uint64_t> writeFailures { 0 };
        std::array<PassDescriptor, kMaxLoopPassesPerGesture> loopPasses {};
        int loopPassCount = 0;
        // Audio thread only; stopRecording reads them after audioInFlight
        // drains, the same handoff that publishes loopPasses.
        std::uint64_t droppedLoopPasses = 0;
        int lastDroppedPassOrdinal = 0;
    };

    std::array<std::unique_ptr<PerTrackWriter>, Session::kNumTracks> writers;

    // Declared after the writers so it destructs FIRST: the pool's disk thread
    // joins before any ThreadedFileWriter is torn down, so nothing races the
    // per-writer drainOnce() the pool would otherwise be running.
    dusk::audio::WriterDrainPool drainPool { Session::kNumTracks };

    // ~30 min of busy controller stream (16 events/s × 1800 s = 28k).
    // RawEvent is POD so the FIFO pre-sizes without audio-thread heap.
    struct PerTrackMidi
    {
        struct RawEvent
        {
            std::int64_t samplePos = 0;
            std::uint8_t status = 0;
            std::uint8_t data1 = 0;
            std::uint8_t data2 = 0;
            int passOrdinal = 0;
        };
        // SpscIndexFifo keeps one sentinel slot, so 65,537 registered slots
        // provide a bounded usable capacity of 65,536 events.
        static constexpr int kCapacity = 65536 + 1;
        std::vector<RawEvent>  events;
        dusk::SpscIndexFifo    fifo { kCapacity };
        std::atomic<std::uint64_t> overflowCount { 0 };
        MidiCaptureStream stream;
        std::unique_ptr<MidiMergePlayback> pendingPlayback;
        int lastPassOrdinal = 0;
        std::int64_t lastEndSample = 0;
        explicit PerTrackMidi (bool merge) : events (merge ? 0 : (size_t) kCapacity) {}
    };

    std::array<std::unique_ptr<PerTrackMidi>, Session::kNumTracks> midiCaptures;
    std::array<std::deque<MidiCapturedPass>, Session::kNumTracks> pendingMidiPasses;
    std::array<std::optional<MidiCapturePreview>, Session::kNumTracks> lastMidiPreviews;
    std::array<int, Session::kNumTracks> midiCompletedOrdinals {};
    midirecovery::Journal* midiJournal = nullptr;
    std::array<midirecovery::Journal::Handle, Session::kNumTracks> midiJournalHandles {};
    std::chrono::steady_clock::time_point nextMidiCheckpoint {};
    std::uint32_t capturedMidiTrackMask = 0;
    int nextMidiGroupOrdinal = 1;
    std::uint64_t midiCaptureGestureId = 0;
    bool midiMergeCapture = false;

    std::atomic<bool> active { false };
    static_assert (Session::kNumTracks <= 32,
                   "RecordManager capture masks require at most 32 tracks");
    std::atomic<std::uint32_t> activeCaptureTrackMask { 0 };
    std::atomic<std::uint32_t> activeMidiCaptureTrackMask { 0 };
    std::atomic<std::uint32_t> activeStereoCaptureTrackMask { 0 };
    std::atomic<std::uint32_t> activePrintCaptureTrackMask { 0 };

    // Audio thread bumps BEFORE inspecting active / writer / midiCapture
    // and decrements on exit. stopRecording clears active then waits here
    // until zero before destroying writers, so the audio thread is never
    // mid-write while the message thread tears down.
    //
    // The stop's store to active then load of audioInFlight, against the
    // audio thread's bump then load of active, is Dekker's pattern: all four
    // are seq_cst, because release/acquire lets each side's load pass its
    // own store (x86 store buffering), and then the stop reads zero while
    // the audio thread still reads active true and writes into a writer
    // being freed. The audio side costs nothing measurable: the bump is the
    // same locked RMW on x86 and LDADDAL on ARM either way, and the seq_cst
    // load is a plain load on x86 and LDAR on ARM.
    std::atomic<int> audioInFlight { 0 };

    struct AudioInFlightScope
    {
        std::atomic<int>& c;
        AudioInFlightScope (std::atomic<int>& a) noexcept : c (a)
            { c.fetch_add (1, std::memory_order_seq_cst); }
        ~AudioInFlightScope() noexcept
            { c.fetch_sub (1, std::memory_order_release); }
    };

    void* audioWaitContext = nullptr;
    AudioWaitObserverForTest audioWaitObserver = nullptr;

    std::vector<int> lastSetupFailures;
    std::vector<RecordError> lastRecordErrors;

    std::int64_t recordStartSample = 0;
    std::atomic<std::int64_t> linearMidiCaptureLength { -1 };
    double      recordSampleRate  = 0.0;
    float       recordTempoBpm = 0.0f;
    // The constant tempo capture converts at: recordTempoBpm while recording,
    // and the tempo in force at Stop for everything Stop commits. MIDI Merge
    // passes from stopTempoFromPass on were converted at Stop.
    float       captureTicksBpm = 0.0f;
    int         stopTempoFromPass = 0;
    // Immutable until active is false and audioInFlight has drained: the
    // message-thread preview and audio-thread loop replay share this clock.
    TempoMap    recordTempoMap;
    std::int64_t recordStartTick = 0;

    LoopCapturePlan loopPlan;
    LoopCaptureSpan currentLoopSpan;
    LoopCaptureSpan lastCapturedLoopSpan;
    // MIDI regions keep at most eight previous takes, so only the newest nine
    // passes of a gesture can survive as MIDI takes. Older bounds are evicted
    // here; their events still seed held notes and controllers at the first
    // kept boundary.
    static constexpr int kMidiLoopPassWindow = 9;
    std::array<PassDescriptor, kMidiLoopPassWindow> midiLoopPasses {};
    int midiLoopPassCount = 0;
    std::int64_t gestureCapturedAtMs = 0;

    // Subtracted from committed audio region starts; may be negative. The
    // derived region.timelineStart (not the offset) is clamped >= 0 in
    // stopRecording, head-trimming the take. Applied at commit only -
    // count-in and the write gate use recordStartSample.
    int recordLatencyOffsetSamples = 0;

    std::vector<TrackCommitDiff> lastCommitDiff;
    // Needs no synchronisation: stopRecording fills it only after the audio
    // thread has left the recorder, and the audio thread never reaches it.
    std::vector<RecordedMidiPass> recordedMidiPasses;
};
} // namespace duskstudio
