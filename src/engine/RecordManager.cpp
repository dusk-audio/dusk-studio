#include "RecordManager.h"
#include "FileImporter.h"
#include "audiofile/FileReader.h"
#include "audiofile/FileWriter.h"
#include "../session/TakeComp.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

namespace duskstudio
{
namespace
{
// How often a recording asks its MIDI journal to bring its checkpoints up to date.
constexpr auto kMidiCheckpointInterval = std::chrono::seconds (1);

class RecordingSink final : public dusk::audio::IFileWriteSink
{
public:
    RecordingSink (std::unique_ptr<dusk::audio::IFileWriteSink> sinkIn,
                   std::atomic<bool>& failedIn)
        : sink (std::move (sinkIn)), failed (failedIn) {}

    int numChannels() const noexcept override { return sink->numChannels(); }

    bool writeInterleaved (const float* data, std::int64_t frames) noexcept override
    {
        const bool okay = sink->writeInterleaved (data, frames);
        if (! okay) failed.store (true, std::memory_order_release);
        return okay;
    }

    bool flush() override
    {
        const bool okay = sink->flush();
        if (! okay) failed.store (true, std::memory_order_release);
        return okay;
    }

private:
    std::unique_ptr<dusk::audio::IFileWriteSink> sink;
    std::atomic<bool>& failed;
};

// MIDI regions still carry their own take history. Repeated punch-recording
// in one spot would otherwise grow it without bound; the oldest entries go.
constexpr int kMaxMidiTakesPerRegion = 8;
std::atomic<std::uint64_t> nextMidiCaptureGestureId { 1 };

void trimMidiTakeHistory (MidiRegion& region) noexcept
{
    if ((int) region.previousTakes.size() > kMaxMidiTakesPerRegion)
        region.previousTakes.resize ((size_t) kMaxMidiTakesPerRegion);
}

bool sameProvenance (const TakeProvenance& a, const TakeProvenance& b) noexcept
{
    return a.capturedAtMs == b.capturedAtMs
        && a.loopPassOrdinal == b.loopPassOrdinal
        && a.partialPass == b.partialPass
        && a.printed == b.printed
        && a.stripSettings == b.stripSettings;
}

bool sameMidiNote (const MidiNote& a, const MidiNote& b) noexcept
{
    return a.channel == b.channel && a.noteNumber == b.noteNumber
        && a.velocity == b.velocity && a.startTick == b.startTick
        && a.lengthInTicks == b.lengthInTicks;
}

bool sameMidiCc (const MidiCc& a, const MidiCc& b) noexcept
{
    return a.channel == b.channel && a.controller == b.controller
        && a.value == b.value && a.atTick == b.atTick && a.kind == b.kind;
}

bool sameMidiTake (const MidiTakeRef& a, const MidiTakeRef& b) noexcept
{
    return a.lengthInTicks == b.lengthInTicks
        && sameProvenance (a.provenance, b.provenance)
        && a.notes.size() == b.notes.size()
        && a.ccs.size() == b.ccs.size()
        && std::equal (a.notes.begin(), a.notes.end(), b.notes.begin(), sameMidiNote)
        && std::equal (a.ccs.begin(), a.ccs.end(), b.ccs.begin(), sameMidiCc);
}

bool sameAudioRegion (const AudioRegion& a, const AudioRegion& b) noexcept
{
    return a.file == b.file && a.timelineStart == b.timelineStart
        && a.lengthInSamples == b.lengthInSamples && a.sourceOffset == b.sourceOffset
        && a.takeId == b.takeId
        && sameProvenance (a.provenance, b.provenance);
}

bool sameTakeIds (const std::vector<AudioTake>& a, const std::vector<AudioTake>& b) noexcept
{
    return a.size() == b.size()
        && std::equal (a.begin(), a.end(), b.begin(),
                       [] (const AudioTake& x, const AudioTake& y) { return x.id == y.id; });
}

bool sameMidiRegion (const MidiRegion& a, const MidiRegion& b) noexcept
{
    return a.timelineStart == b.timelineStart
        && a.lengthInSamples == b.lengthInSamples
        && a.lengthInTicks == b.lengthInTicks
        && sameProvenance (a.provenance, b.provenance)
        && a.notes.size() == b.notes.size() && a.ccs.size() == b.ccs.size()
        && a.previousTakes.size() == b.previousTakes.size()
        && std::equal (a.notes.begin(), a.notes.end(), b.notes.begin(), sameMidiNote)
        && std::equal (a.ccs.begin(), a.ccs.end(), b.ccs.begin(), sameMidiCc)
        && std::equal (a.previousTakes.begin(), a.previousTakes.end(),
                       b.previousTakes.begin(), sameMidiTake);
}

bool sliceMidiTake (const MidiTakeRef& source,
                    std::int64_t containingSamples,
                    std::int64_t sliceOffsetSamples,
                    std::int64_t sliceLengthSamples,
                    MidiTakeRef& result)
{
    if (containingSamples <= 0 || source.lengthInTicks <= 0
        || sliceOffsetSamples < 0 || sliceLengthSamples <= 0
        || sliceOffsetSamples + sliceLengthSamples > containingSamples)
        return false;

    const auto sampleToTick = [&source, containingSamples] (std::int64_t sample)
    {
        return (std::int64_t) std::llround (
            (double) sample * (double) source.lengthInTicks
            / (double) containingSamples);
    };
    const auto firstTick = std::clamp<std::int64_t> (
        sampleToTick (sliceOffsetSamples), 0, source.lengthInTicks);
    const auto lastTick = std::clamp<std::int64_t> (
        sampleToTick (sliceOffsetSamples + sliceLengthSamples),
        firstTick, source.lengthInTicks);
    if (lastTick <= firstTick)
        return false;

    result = {};
    result.lengthInTicks = lastTick - firstTick;
    result.provenance = source.provenance;
    for (const auto& note : source.notes)
    {
        const auto noteStart = note.startTick;
        const auto noteEnd = note.startTick + note.lengthInTicks;
        const auto overlapStart = std::max (noteStart, firstTick);
        const auto overlapEnd = std::min (noteEnd, lastTick);
        if (overlapEnd <= overlapStart) continue;
        auto sliced = note;
        sliced.startTick = overlapStart - firstTick;
        sliced.lengthInTicks = std::max<std::int64_t> (
            1, overlapEnd - overlapStart);
        result.notes.push_back (sliced);
    }
    for (const auto& cc : source.ccs)
    {
        if (cc.atTick < firstTick || cc.atTick >= lastTick) continue;
        auto sliced = cc;
        sliced.atTick -= firstTick;
        result.ccs.push_back (sliced);
    }
    return true;
}
} // namespace

RecordManager::RecordManager (Session& s) : RecordManager (s, {}) {}

RecordManager::RecordManager (Session& s, WriteSinkFactory factory, PersistedFrameProbe probe)
    : session (s), writeSinkFactory (std::move (factory)), persistedFrameProbe (std::move (probe))
{
    if (! writeSinkFactory)
        writeSinkFactory = [] (const std::filesystem::path& path,
                               const dusk::audio::WriteSpec& spec)
            -> std::unique_ptr<dusk::audio::IFileWriteSink>
        {
            return dusk::audio::FileWriter::create (path, spec);
        };
    if (! persistedFrameProbe)
        persistedFrameProbe = [] (const std::filesystem::path& path) -> std::optional<std::int64_t>
        {
            auto reader = dusk::audio::FileReader::open (path);
            if (reader == nullptr) return std::nullopt;
            return std::max<std::int64_t> (0, reader->info().numFrames);
        };
}

std::string RecordManager::describeRecordErrors (const std::vector<RecordError>& errors)
{
    static_assert (kMaxLoopPassesPerGesture == 1024, "the loop pass limit message quotes the limit");
    std::string text = "The last take captured with errors. Listed tracks may be partial "
                       "or missing audio / MIDI data:\n";
    for (const auto& e : errors)
    {
        const char* kind = e.kind == RecordErrorKind::WavWrite
                               ? "WAV write failed (disk full / I/O error)"
                         : e.kind == RecordErrorKind::OffsetConsumedTake
                               ? "take discarded (recording offset exceeds its length)"
                         : e.kind == RecordErrorKind::LoopPassLimit
                               ? "loop passes not recorded (past 1,024 in one take)"
                               : "MIDI events dropped (capture buffer full)";
        text += "\n    Track " + std::to_string (e.trackIndex + 1) + " - " + kind + " ("
              + std::to_string (e.count) + ")";
    }
    if (std::any_of (errors.begin(), errors.end(),
                     [] (const RecordError& e) { return e.kind == RecordErrorKind::WavWrite; }))
        text += "\n\nCheck the session's audio folder for free space and the "
                "session log for I/O details before continuing.";
    return text;
}

RecordManager::~RecordManager()
{
    // Destruction is an abnormal take end: prevent new writes, wait for any
    // audio-thread caller that already entered, then discard the uncommitted
    // capture. The normal stopRecording path mutates the session by creating
    // regions, which must only happen through an explicit engine stop.
    active.store (false, std::memory_order_seq_cst);
    waitForAudioThreadToLeave();
    discardUncommittedTake();
}

void RecordManager::discardUncommittedTake()
{
    for (auto& cap : midiCaptures)
        cap.reset();

    // The drain pool's disk thread holds a raw pointer to every registered
    // writer, so each one leaves the pool before it is freed.
    for (auto& slot : writers)
    {
        if (slot == nullptr) continue;
        drainPool.remove (slot->writer.get());
        const auto file = slot->file;
        slot.reset();
        file.deleteFile();
    }
}

void RecordManager::waitForAudioThreadToLeave() const
{
    // A call that passed its active check before active went false copies at
    // most one block into a ring or FIFO and returns; nothing in it waits on
    // another thread, so it leaves as soon as its thread runs again. There is
    // no giving up: the writers cannot be torn down under that call, and a
    // take that is not torn down cannot be committed, so a stop that stopped
    // waiting would lose the take. AudioEngine::stop raises the process gate
    // first, which drains the whole callback, so on that path this is zero at
    // once; the other stop paths wait out the rest of one call.
    static constexpr int kYieldPasses = 1000;
    using Clock = std::chrono::steady_clock;
    auto nextReport = Clock::now() + std::chrono::seconds (1);
    int waitedSeconds = 0;
    for (int pass = 0; audioInFlight.load (std::memory_order_seq_cst) > 0; ++pass)
    {
        if (audioWaitObserver != nullptr)
        {
            audioWaitObserver (audioWaitContext);
            continue;
        }
        if (pass < kYieldPasses)
            std::this_thread::yield();
        else
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
        if (Clock::now() >= nextReport)
        {
            nextReport += std::chrono::seconds (1);
            std::fprintf (stderr,
                          "[Dusk Studio/RecordManager] waited %d s for an audio-thread "
                          "call to leave the recorder (audioInFlight=%d)\n",
                          ++waitedSeconds, audioInFlight.load (std::memory_order_relaxed));
        }
    }
}

RecordManager::PreparedMidiCapture::PreparedMidiCapture() = default;
RecordManager::PreparedMidiCapture::~PreparedMidiCapture() = default;
RecordManager::PreparedMidiCapture::PreparedMidiCapture (PreparedMidiCapture&&) noexcept = default;
RecordManager::PreparedMidiCapture& RecordManager::PreparedMidiCapture::operator= (PreparedMidiCapture&&) noexcept = default;

bool RecordManager::PreparedMidiCapture::hasTracks() const noexcept
{
    return std::any_of (captures.begin(), captures.end(), [] (const auto& capture) { return capture != nullptr; });
}

RecordManager::PreparedMidiCapture RecordManager::prepareMidiCapture (bool loopCapture)
{
    PreparedMidiCapture prepared;
    prepared.merge = session.midiMergeEnabled.load (std::memory_order_relaxed);
    prepared.loop = loopCapture;
    if (active.load (std::memory_order_acquire)) return prepared;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto& track = session.track (t);
        if (! track.recordArmed.load (std::memory_order_relaxed)
            || track.frozen.load (std::memory_order_relaxed)
            || track.mode.load (std::memory_order_relaxed) != (int) Track::Mode::Midi)
            continue;
        auto& cap = prepared.captures[(std::size_t) t];
        cap = std::make_unique<PerTrackMidi> (prepared.merge);
        if (prepared.merge && prepared.loop)
            cap->pendingPlayback = std::make_unique<MidiMergePlayback>();
    }
    return prepared;
}

bool RecordManager::startRecording (double sampleRate, std::int64_t startSample,
                                    int latencyOffsetSamples)
{
    return startRecording (sampleRate, startSample, latencyOffsetSamples,
                           LoopCapturePlan {});
}

bool RecordManager::startRecording (double sampleRate, std::int64_t startSample,
                                    int latencyOffsetSamples,
                                    const LoopCapturePlan& loopCapturePlan)
{
    auto prepared = prepareMidiCapture (loopCapturePlan.enabled);
    return startRecording (sampleRate, startSample, latencyOffsetSamples,
                           loopCapturePlan, std::move (prepared));
}

bool RecordManager::startRecording (double sampleRate, std::int64_t startSample,
                                    int latencyOffsetSamples,
                                    const LoopCapturePlan& loopCapturePlan,
                                    PreparedMidiCapture&& prepared,
                                    std::optional<std::int64_t> linearMidiEndSample)
{
    if (active.load (std::memory_order_relaxed))
        return true;

    if (! session.anyTrackArmed())
    {
        std::fprintf (stderr, "[Dusk Studio/RecordManager] startRecording: anyTrackArmed=false; aborting.\n");
        return false;
    }

    if (loopCapturePlan.enabled
        && (loopCapturePlan.loopStartSample >= loopCapturePlan.loopEndSample
            || loopCapturePlan.captureStartSample < loopCapturePlan.loopStartSample
            || loopCapturePlan.captureStartSample >= loopCapturePlan.captureEndSample
            || loopCapturePlan.captureEndSample > loopCapturePlan.loopEndSample))
    {
        std::fprintf (stderr,
                      "[Dusk Studio/RecordManager] startRecording: enabled loop plan has "
                      "an empty or out-of-loop effective capture; refusing to arm.\n");
        return false;
    }

    const bool merge = session.midiMergeEnabled.load (std::memory_order_relaxed);
    if (prepared.merge != merge || prepared.loop != loopCapturePlan.enabled) return false;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto& track = session.track (t);
        const bool needsMidi = track.recordArmed.load (std::memory_order_relaxed)
            && ! track.frozen.load (std::memory_order_relaxed)
            && track.mode.load (std::memory_order_relaxed) == (int) Track::Mode::Midi;
        if (needsMidi != (prepared.captures[(std::size_t) t] != nullptr)) return false;
    }

    auto audioDir = session.getAudioDirectory();
    if (! audioDir.exists())
        audioDir.createDirectory();

    recordStartSample = startSample;
    linearMidiCaptureLength.store (! loopCapturePlan.enabled && linearMidiEndSample
        ? std::max<std::int64_t> (0, *linearMidiEndSample - startSample) : -1,
        std::memory_order_relaxed);
    recordSampleRate  = sampleRate;
    recordTempoBpm = session.tempoBpm.load (std::memory_order_relaxed);
    captureTicksBpm = recordTempoBpm;
    stopTempoFromPass = std::numeric_limits<int>::max();
    recordTempoMap = session.tempoMap;
    midiMergeCapture = merge;
    capturedMidiTrackMask = 0;
    nextMidiGroupOrdinal = 1;
    midiCaptureGestureId = nextMidiCaptureGestureId.fetch_add (1, std::memory_order_relaxed);
    midiCompletedOrdinals = {};
    midiJournalHandles = {};
    midiJournal = nullptr;
    for (auto& pending : pendingMidiPasses) pending.clear();
    for (auto& preview : lastMidiPreviews) preview.reset();
    recordedMidiPasses.clear();
    recordLatencyOffsetSamples = latencyOffsetSamples;
    loopPlan = loopCapturePlan;
    recordStartTick = recordTempoMap.samplesToTicks (midiCaptureTimelineStart(), sampleRate);
    currentLoopSpan = {};
    lastCapturedLoopSpan = {};
    midiLoopPassCount = 0;
    gestureCapturedAtMs = std::chrono::duration_cast<std::chrono::milliseconds> (
        std::chrono::system_clock::now().time_since_epoch()).count();

    lastSetupFailures.clear();
    lastRecordErrors.clear();
    activeCaptureTrackMask.store (0, std::memory_order_relaxed);
    activeMidiCaptureTrackMask.store (0, std::memory_order_relaxed);
    activeStereoCaptureTrackMask.store (0, std::memory_order_relaxed);
    activePrintCaptureTrackMask.store (0, std::memory_order_relaxed);

    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");

    // Tracks whether any track actually got a writer / MIDI capture. If every
    // armed track is skipped (e.g. all frozen), starting would arm a no-op
    // recording that captures nothing - fail instead so the caller can surface it.
    std::uint32_t captureTrackMask = 0;
    std::uint32_t midiCaptureTrackMask = 0;
    std::uint32_t stereoCaptureTrackMask = 0;
    std::uint32_t printCaptureTrackMask = 0;

    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        if (! session.track (t).recordArmed.load (std::memory_order_relaxed))
            continue;

        // Frozen tracks never record: their playback is the baked WAV, so
        // captured MIDI/audio would be silent on playback and silently desync
        // the rendered audio from midiRegions. The arm UI also blocks this, but
        // this is the engine-side backstop for any other arm path (MCU, MIDI
        // bindings). Unfreeze to record.
        if (session.track (t).frozen.load (std::memory_order_relaxed))
            continue;

        const int trackMode = session.track (t).mode.load (std::memory_order_relaxed);

        if (trackMode == (int) Track::Mode::Midi)
        {
            auto& cap = prepared.captures[(std::size_t) t];
            cap->fifo.reset();
            cap->stream.configure ([this] (std::int64_t sample)
            {
                return midiCaptureTicksAt (sample);
            }, loopPlan.enabled ? loopPlan.captureEndSample - loopPlan.captureStartSample : 0);
            if (midiMergeCapture && loopPlan.enabled)
            {
                cap->pendingPlayback->configure (midiCaptureGestureId,
                    loopPlan.captureEndSample - loopPlan.captureStartSample,
                    [this] (std::int64_t sample)
                    { return midiCaptureTicksAt (sample); });
            }
            captureTrackMask |= std::uint32_t { 1 } << t;
            midiCaptureTrackMask |= std::uint32_t { 1 } << t;
            continue;
        }

        // No %s through String::formatted: MSVC's wide printf reads a char* as
        // wchar_t* and garbles the name into invalid filename characters - the
        // writer then fails to open and the take is silently dropped.
        auto trackName = "track" + juce::String (t + 1).paddedLeft ('0', 2)
                           + "_" + stamp + ".wav";
        // The stamp has one-second resolution: a stop + re-arm within the
        // same second would collide with the just-committed take, and
        // deleting here would destroy the WAV its region references.
        // getNonexistentChildFile suffixes (2), (3), ... instead.
        juce::File outFile = audioDir.getChildFile (trackName);
        if (outFile.exists())
            outFile = audioDir.getNonexistentChildFile (
                trackName.upToLastOccurrenceOf (".wav", false, true), ".wav");

        // 24-bit WAV per the spec. Channel count follows the track's mode:
        // 1 for Mono / Midi (MIDI tracks don't audio-record yet), 2 for
        // Stereo. The writer's channel count is captured here so writeInput-
        // Block builds a matching channel-pointer array on the audio thread.
        const int trackChannels =
            trackMode == (int) Track::Mode::Stereo ? 2 : 1;

        dusk::audio::WriteSpec spec;
        spec.sampleRate    = sampleRate;
        spec.numChannels   = trackChannels;
        spec.bitsPerSample = 24;
        spec.format        = dusk::audio::WriteSpec::Format::Wav;
        auto fileWriter = writeSinkFactory (
            std::filesystem::u8path (outFile.getFullPathName().toStdString()), spec);
        if (fileWriter == nullptr)
        {
            std::fprintf (stderr,
                          "[Dusk Studio/RecordManager] startRecording: track %d "
                          "FileWriter::create failed for \"%s\" - take will be silently "
                          "dropped without this surface.\n",
                          t + 1, outFile.getFullPathName().toRawUTF8());
            lastSetupFailures.push_back (t);
            continue;
        }

        // Four seconds at the active rate tolerates brief disk stalls without
        // reserving high-rate capacity for low-rate sessions.
        const int kRingFrames = std::max (65536, (int) (sampleRate * 4.0));

        // The ThreadedFileWriter ctor allocates a multi-MB ring per track, the
        // realistic bad_alloc site in this loop on a memory-starved system.
        // Unwind the whole take and return false so record() surfaces the
        // failure; active is still false, so nothing here is visible to the
        // audio thread and the writers built so far can be unregistered and
        // destroyed safely.
        std::unique_ptr<PerTrackWriter> perTrack;
        try
        {
            perTrack = std::make_unique<PerTrackWriter>();
            perTrack->file = outFile;
            perTrack->numChannels = trackChannels;
            perTrack->writer = std::make_unique<dusk::audio::ThreadedFileWriter> (
                std::make_unique<RecordingSink> (std::move (fileWriter), perTrack->sinkWriteFailed), kRingFrames,
                dusk::audio::ThreadedFileWriter::Drain::External);
        }
        catch (const std::bad_alloc&)
        {
            std::fprintf (stderr,
                          "[Dusk Studio/RecordManager] startRecording: track %d "
                          "writer ring allocation failed; aborting the take.\n", t + 1);
            lastSetupFailures.push_back (t);
            for (auto& w : writers)
                if (w != nullptr)
                {
                    drainPool.remove (w->writer.get());
                    w.reset();
                }
            activeCaptureTrackMask.store (0, std::memory_order_relaxed);
            activeMidiCaptureTrackMask.store (0, std::memory_order_relaxed);
            activeStereoCaptureTrackMask.store (0, std::memory_order_relaxed);
            activePrintCaptureTrackMask.store (0, std::memory_order_relaxed);
            return false;
        }

        // Registry sized to kNumTracks (never full here); a false return would
        // leave a writer whose ring nothing drains, so drop the take instead.
        if (! drainPool.add (perTrack->writer.get()))
        {
            std::fprintf (stderr,
                          "[Dusk Studio/RecordManager] startRecording: track %d "
                          "drain pool full; take dropped.\n", t + 1);
            lastSetupFailures.push_back (t);
            continue;
        }
        auto& track = session.track (t);
        if (track.stripSettingsId == 0)
            track.stripSettingsId = newStripSettingsId();
        perTrack->printed = track.printEffects.load (std::memory_order_relaxed);
        perTrack->stripSettings = track.stripSettingsId;
        if (perTrack->printed)
            printCaptureTrackMask |= std::uint32_t { 1 } << t;
        writers[(size_t) t] = std::move (perTrack);
        captureTrackMask |= std::uint32_t { 1 } << t;
        if (trackMode == (int) Track::Mode::Stereo)
            stereoCaptureTrackMask |= std::uint32_t { 1 } << t;
    }

    if (captureTrackMask == 0)
    {
        std::fprintf (stderr, "[Dusk Studio/RecordManager] startRecording: every armed track "
                              "was skipped (frozen, or setup failed); nothing to record.\n");
        return false;
    }

    midiCaptures.swap (prepared.captures);
    activeCaptureTrackMask.store (captureTrackMask, std::memory_order_relaxed);
    capturedMidiTrackMask = midiCaptureTrackMask;
    activeMidiCaptureTrackMask.store (midiCaptureTrackMask, std::memory_order_relaxed);
    activeStereoCaptureTrackMask.store (stereoCaptureTrackMask, std::memory_order_relaxed);
    activePrintCaptureTrackMask.store (printCaptureTrackMask, std::memory_order_relaxed);
    active.store (true, std::memory_order_release);
    return true;
}

RecordManager::LoopCaptureSpan RecordManager::coordinateLoopCaptureSpan (
    int passOrdinal, std::int64_t transportStartSample,
    int callbackBaseOffset, int remainingSamples) const noexcept
{
    LoopCaptureSpan span;
    // startRecording publishes the immutable plan before its active release;
    // this acquire is the audio-thread half of that handoff.
    if (! active.load (std::memory_order_acquire))
        return span;
    if (! loopPlan.enabled || passOrdinal < 1
        || callbackBaseOffset < 0 || remainingSamples <= 0)
        return span;

    const auto inputOffset64 = std::max<std::int64_t> (
        0, loopPlan.captureStartSample - transportStartSample);
    if (inputOffset64 >= remainingSamples)
        return span;

    const auto capturedStart = transportStartSample + inputOffset64;
    if (capturedStart < loopPlan.captureStartSample
        || capturedStart >= loopPlan.captureEndSample)
        return span;

    const auto available = std::min<std::int64_t> (
        remainingSamples - inputOffset64,
        loopPlan.captureEndSample - capturedStart);
    if (available <= 0)
        return span;

    span.passOrdinal = passOrdinal;
    span.timelineStart = capturedStart;
    span.callbackBaseOffset = callbackBaseOffset;
    span.inputOffset = callbackBaseOffset + (int) inputOffset64;
    span.numSamples = (int) available;
    span.startsPass = capturedStart == loopPlan.captureStartSample;
    span.endsPass = capturedStart + available == loopPlan.captureEndSample;
    return span;
}

void RecordManager::beginLoopCaptureSpan (const LoopCaptureSpan& span) noexcept
{
    AudioInFlightScope guard (audioInFlight);
    if (! active.load (std::memory_order_seq_cst) || ! loopPlan.enabled)
        return;

    currentLoopSpan = span;
    if (span.passOrdinal < 1 || span.numSamples <= 0)
        return;
    lastCapturedLoopSpan = span;

    PassDescriptor* descriptor = nullptr;
    if (midiLoopPassCount > 0
        && midiLoopPasses[(size_t) (midiLoopPassCount - 1)].passOrdinal == span.passOrdinal)
    {
        descriptor = &midiLoopPasses[(size_t) (midiLoopPassCount - 1)];
    }
    else
    {
        if (midiLoopPassCount == kMidiLoopPassWindow)
        {
            std::move (midiLoopPasses.begin() + 1, midiLoopPasses.end(),
                       midiLoopPasses.begin());
            --midiLoopPassCount;
        }
        descriptor = &midiLoopPasses[(size_t) midiLoopPassCount++];
        *descriptor = {};
        descriptor->passOrdinal = span.passOrdinal;
    }
    descriptor->lengthInSamples += span.numSamples;
    descriptor->endsPass = descriptor->endsPass || span.endsPass;
}

const MidiCapturePreview* RecordManager::midiCapturePreview (int trackIndex) const noexcept
{
    if (trackIndex < 0 || trackIndex >= Session::kNumTracks) return nullptr;
    const auto index = (size_t) trackIndex;
    if (midiCaptures[index] != nullptr) return &midiCaptures[index]->stream.preview();
    return lastMidiPreviews[index] ? &*lastMidiPreviews[index] : nullptr;
}

std::int64_t RecordManager::midiCaptureTicksAt (std::int64_t sample) const noexcept
{
    return recordTempoMap.empty() ? samplesToTicks (sample, recordSampleRate, captureTicksBpm)
        : recordTempoMap.samplesToTicks (midiCaptureTimelineStart() + sample, recordSampleRate)
            - recordStartTick;
}

void RecordManager::collectMidiPasses (int trackIndex)
{
    const auto index = (size_t) trackIndex;
    auto& cap = midiCaptures[index];
    if (cap == nullptr) return;
    for (auto& pass : cap->stream.takeCompleted())
    {
        midiCompletedOrdinals[index] = std::max (midiCompletedOrdinals[index], pass.passOrdinal);
        MidiCapturePreview preview;
        static_cast<MidiCapturedPass&> (preview) = pass;
        preview.generation = cap->stream.preview().generation;
        lastMidiPreviews[index] = std::move (preview);
        if (midiMergeCapture) pendingMidiPasses[index].push_back (std::move (pass));
    }
}

void RecordManager::beginMidiJournals (midirecovery::Journal& journal, const std::filesystem::path& folder)
{
    if (! isActive() || midiJournal != nullptr) return;
    midiJournal = &journal;
    nextMidiCheckpoint = std::chrono::steady_clock::now() + kMidiCheckpointInterval;
    auto timing = midirecovery::timingOf (session, recordSampleRate);
    timing.tempoMap = recordTempoMap;
    timing.bpm = recordTempoBpm;
    const auto made = std::chrono::system_clock::now();
    for (int track = 0; track < Session::kNumTracks; ++track)
        if (midiCaptures[(size_t) track])
        {
            midiJournalHandles[(size_t) track] = journal.begin ({ folder, made, track + 1,
                session.track (track).name, timing, midiCaptureTimelineStart(),
                loopPlan.enabled ? loopPlan.captureEndSample - loopPlan.captureStartSample : 0 });
            if (midiJournalHandles[(size_t) track].id == 0)
                std::fprintf (stderr, "[Dusk Studio/RecordManager] track %d: live MIDI recovery could not start.\n", track + 1);
        }
}

void RecordManager::serviceMidiCapture()
{
    const auto linearLength = linearMidiCaptureLength.load (std::memory_order_relaxed);
    for (int track = 0; track < Session::kNumTracks; ++track)
        if (auto& cap = midiCaptures[(size_t) track])
        {
            cap->stream.service (linearLength, [this, track] (const auto& drain)
            {
                if (midiJournal != nullptr)
                    midiJournal->append (midiJournalHandles[(size_t) track], drain);
            });
            collectMidiPasses (track);
        }
    // The journal's worker has no timer of its own: this tick, which runs
    // while recording, asks it for checkpoints.
    if (midiJournal != nullptr && isActive())
    {
        const auto now = std::chrono::steady_clock::now();
        if (now >= nextMidiCheckpoint)
        {
            nextMidiCheckpoint = now + kMidiCheckpointInterval;
            midiJournal->checkpoint();
        }
    }
}

MidiRegion RecordManager::CapturedMidiPassGroup::regionOf (const CapturedMidiTrackPass& captured) const
{
    MidiRegion region;
    region.timelineStart = timelineStart;
    region.lengthInSamples = captured.pass.lengthInSamples;
    region.lengthInTicks = captured.pass.lengthInTicks;
    region.notes = captured.pass.notes;
    region.ccs = captured.pass.ccs;
    return region;
}

std::vector<RecordManager::RecordedMidiPass> RecordManager::takeRecordedMidiPasses()
{
    return std::exchange (recordedMidiPasses, {});
}

std::vector<RecordManager::CapturedMidiPassGroup> RecordManager::takeMidiPassGroups()
{
    serviceMidiCapture();
    std::vector<CapturedMidiPassGroup> result;
    if (! midiMergeCapture || capturedMidiTrackMask == 0) return result;
    int minimumCompleted = std::numeric_limits<int>::max();
    for (int track = 0; track < Session::kNumTracks; ++track)
        if ((capturedMidiTrackMask & (std::uint32_t { 1 } << track)) != 0)
            minimumCompleted = std::min (minimumCompleted, midiCompletedOrdinals[(size_t) track]);

    while (nextMidiGroupOrdinal <= minimumCompleted)
    {
        CapturedMidiPassGroup group;
        group.gestureId = midiCaptureGestureId;
        group.passOrdinal = nextMidiGroupOrdinal++;
        group.timelineStart = midiCaptureTimelineStart();
        group.capturedSampleRate = recordSampleRate;
        group.capturedBpm = group.passOrdinal >= stopTempoFromPass ? captureTicksBpm : recordTempoBpm;
        for (int track = 0; track < Session::kNumTracks; ++track)
        {
            if ((capturedMidiTrackMask & (std::uint32_t { 1 } << track)) == 0) continue;
            auto& pending = pendingMidiPasses[(size_t) track];
            if (pending.empty() || pending.front().passOrdinal != group.passOrdinal) continue;
            auto pass = std::move (pending.front());
            pending.pop_front();
            if (! pass.notes.empty() || ! pass.ccs.empty())
                group.tracks.push_back ({ track, std::move (pass), midiJournalHandles[(size_t) track].id });
        }
        result.push_back (std::move (group));
    }
    return result;
}

void RecordManager::stopRecording (std::int64_t endSample)
{
    if (! active.load (std::memory_order_relaxed))
        return;

    active.store (false, std::memory_order_seq_cst);
    activeCaptureTrackMask.store (0, std::memory_order_release);
    activeMidiCaptureTrackMask.store (0, std::memory_order_release);
    activeStereoCaptureTrackMask.store (0, std::memory_order_release);
    activePrintCaptureTrackMask.store (0, std::memory_order_release);

    // Every audio-thread call bumps audioInFlight before it touches a writer or
    // a MIDI capture, so once it reads zero none of them is in use.
    waitForAudioThreadToLeave();

    int finalMidiOrdinal = 1;
    auto finalMidiEnd = std::max<std::int64_t> (0, endSample - recordStartSample);
    const auto linearLength = linearMidiCaptureLength.load (std::memory_order_relaxed);
    if (linearLength >= 0)
        finalMidiEnd = std::min (finalMidiEnd, linearLength);
    if (loopPlan.enabled)
    {
        finalMidiOrdinal = std::max (1, lastCapturedLoopSpan.passOrdinal);
        finalMidiEnd = lastCapturedLoopSpan.passOrdinal > 0
            ? lastCapturedLoopSpan.timelineStart - loopPlan.captureStartSample
                + lastCapturedLoopSpan.numSamples : 0;
        for (const auto& cap : midiCaptures)
            if (cap != nullptr && cap->lastPassOrdinal >= finalMidiOrdinal)
            {
                if (cap->lastPassOrdinal > finalMidiOrdinal) finalMidiEnd = 0;
                finalMidiOrdinal = cap->lastPassOrdinal;
                finalMidiEnd = std::max (finalMidiEnd, cap->lastEndSample);
            }
    }
    // Everything Stop commits is placed at the tempo in force at Stop, as in
    // 0.15, so a BPM edit or a followed MIDI clock during the take scales it.
    // MIDI Merge passes finished while recording went on keep the tempo they were
    // captured at, so they are drained first. A tempo map rules over both.
    serviceMidiCapture();
    for (int track = 0; track < Session::kNumTracks; ++track)
        if (midiCaptures[(size_t) track] != nullptr)
            stopTempoFromPass = std::min (stopTempoFromPass, midiCompletedOrdinals[(size_t) track] + 1);
    captureTicksBpm = session.tempoBpm.load (std::memory_order_relaxed);
    for (int track = 0; track < Session::kNumTracks; ++track)
        if (auto& cap = midiCaptures[(size_t) track])
        {
            const auto& journal = midiJournalHandles[(size_t) track];
            if (journal.id != 0 && ! midiJournal->finish (journal, finalMidiOrdinal, finalMidiEnd))
                std::fprintf (stderr, "[Dusk Studio/RecordManager] track %d: live MIDI recovery could not finish.\n", track + 1);
            cap->stream.sealFinal (finalMidiOrdinal, finalMidiEnd);
            collectMidiPasses (track);
        }

    // MIDI overflows and pass limits are stable once capture stops. Disk-write
    // errors are collected after each writer finishes its final drain and flush.
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        if (auto& w = writers[(size_t) t])
        {
            if (w->droppedLoopPasses > 0)
                lastRecordErrors.push_back ({ t, RecordErrorKind::LoopPassLimit,
                                              w->droppedLoopPasses });
        }
        if (auto& cap = midiCaptures[(size_t) t])
        {
            const auto over = midiMergeCapture ? cap->stream.overflowCount()
                : cap->overflowCount.load (std::memory_order_relaxed);
            if (over > 0)
                lastRecordErrors.push_back ({ t, RecordErrorKind::MidiOverflow, over });
        }
    }

    // Snapshot every track's regions + midiRegions BEFORE the commit so
    // the engine can wrap the diff in an undoable transaction. Per-track
    // entries are only emitted into lastCommitDiff at the END of this
    // method (after the after-snapshot pass) when something actually
    // changed; tracks untouched by the commit are dropped.
    lastCommitDiff.clear();
    recordedMidiPasses.clear();
    std::array<std::vector<AudioRegion>, Session::kNumTracks> beforeAudio;
    std::array<std::vector<MidiRegion>,  Session::kNumTracks> beforeMidi;
    std::array<std::vector<AudioTake>,   Session::kNumTracks> beforeTakes;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        beforeAudio[(size_t) t] = session.track (t).regions;
        beforeMidi[(size_t) t]  = session.track (t).midiRegions.current();
        beforeTakes[(size_t) t] = session.track (t).takes;
    }

    // Drain any per-track MIDI captures into MidiRegions BEFORE the writer
    // teardown loop below - audio + MIDI commit phases are independent so
    // ordering doesn't matter, but doing MIDI first keeps the two paths
    // visibly separate and the failure cases isolated.
    const float bpm = captureTicksBpm;
    const std::int64_t totalSamples = loopPlan.enabled
        ? std::max<std::int64_t> (0, endSample - recordStartSample) : finalMidiEnd;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& cap = midiCaptures[(size_t) t];
        if (cap == nullptr) continue;
        if (midiMergeCapture)
        {
            cap.reset();
            continue;
        }

        const int avail = cap->fifo.getNumReady();
        std::vector<PerTrackMidi::RawEvent> drained;
        drained.reserve ((size_t) avail);
        int s1 = 0, sz1 = 0, s2 = 0, sz2 = 0;
        cap->fifo.prepareToRead (avail, s1, sz1, s2, sz2);
        for (int i = 0; i < sz1; ++i) drained.push_back (cap->events[(size_t) (s1 + i)]);
        for (int i = 0; i < sz2; ++i) drained.push_back (cap->events[(size_t) (s2 + i)]);
        cap->fifo.finishedRead (sz1 + sz2);

        if (drained.empty())
        {
            if (! loopPlan.enabled)
            {
                cap.reset();
                continue;
            }
        }

        if (loopPlan.enabled)
        {
            struct ActiveNote
            {
                bool active = false;
                int velocity = 0;
                std::int64_t startSample = 0;
            };
            std::array<ActiveNote, 16 * 128> activeNotes {};
            std::array<MidiCc, MidiCc::kLaneCount> controllerState {};
            std::array<bool, MidiCc::kLaneCount> controllerValid {};
            static_assert (kMidiLoopPassWindow == kMaxMidiTakesPerRegion + 1,
                           "the MIDI pass window holds the current take plus the capped history");
            std::vector<MidiRegion> nonemptyPasses;
            nonemptyPasses.reserve ((size_t) kMidiLoopPassWindow);
            const auto captureLength = loopPlan.captureEndSample
                                     - loopPlan.captureStartSample;
            size_t drainedIndex = 0;

            auto seedState = [&] (const PerTrackMidi::RawEvent& ev) noexcept
            {
                const int channel = (ev.status & 0x0F) + 1;
                const int statusType = ev.status & 0xF0;
                const int noteKey = (channel - 1) * 128 + ev.data1;
                if (statusType == 0x90 && ev.data2 > 0)
                {
                    auto& note = activeNotes[(size_t) noteKey];
                    note.active = true;
                    note.velocity = ev.data2;
                    note.startSample = ev.samplePos;
                }
                else if (statusType == 0x80
                         || (statusType == 0x90 && ev.data2 == 0))
                {
                    activeNotes[(size_t) noteKey].active = false;
                }
                else
                {
                    const std::uint8_t bytes[] { ev.status, ev.data1, ev.data2 };
                    MidiCc control;
                    if (MidiCc::fromMessage (bytes, statusType == 0xc0 || statusType == 0xd0 ? 2 : 3,
                                             0, control))
                    {
                        const auto lane = (size_t) control.laneKey();
                        controllerState[lane] = control;
                        controllerValid[lane] = true;
                    }
                }
            };

            // One pass from its events in `drained`. A pass that carries state
            // starts with the notes still held and the controls in force, and
            // one that is followed lets its CCs go at its end.
            auto buildPass = [&] (const PassDescriptor& pass, bool carriesState, bool followed)
            {
                MidiRegion passRegion;
                passRegion.timelineStart = loopPlan.captureStartSample;
                passRegion.lengthInSamples = pass.lengthInSamples;
                passRegion.lengthInTicks = std::max<std::int64_t> (1, midiCaptureTicksAt (pass.lengthInSamples));
                passRegion.recordedAtBPM = (double) bpm;
                passRegion.provenance = {
                    gestureCapturedAtMs, pass.passOrdinal,
                    ! pass.endsPass || pass.lengthInSamples < captureLength
                };

                if (carriesState)
                {
                    for (int key = 0; key < (int) activeNotes.size(); ++key)
                        if (activeNotes[(size_t) key].active)
                            activeNotes[(size_t) key].startSample = 0;

                    for (int key = 0; key < (int) controllerState.size(); ++key)
                    {
                        if (! controllerValid[(size_t) key]) continue;
                        auto chased = controllerState[(size_t) key];
                        chased.atTick = 0;
                        passRegion.ccs.push_back (chased);
                    }
                }

                while (drainedIndex < drained.size()
                       && drained[drainedIndex].passOrdinal == pass.passOrdinal)
                {
                    const auto& ev = drained[drainedIndex++];
                    if (ev.passOrdinal != pass.passOrdinal
                        || ev.samplePos < 0
                        || ev.samplePos >= pass.lengthInSamples)
                        continue;

                    const int channel = (ev.status & 0x0F) + 1;
                    const int statusType = ev.status & 0xF0;
                    const int noteKey = (channel - 1) * 128 + ev.data1;
                    if (statusType == 0x90 && ev.data2 > 0)
                    {
                        auto& note = activeNotes[(size_t) noteKey];
                        note.active = true;
                        note.velocity = ev.data2;
                        note.startSample = ev.samplePos;
                    }
                    else if (statusType == 0x80
                             || (statusType == 0x90 && ev.data2 == 0))
                    {
                        auto& note = activeNotes[(size_t) noteKey];
                        if (! note.active) continue;
                        MidiNote committed;
                        committed.channel = channel;
                        committed.noteNumber = ev.data1;
                        committed.velocity = note.velocity;
                        committed.startTick = std::clamp<std::int64_t> (midiCaptureTicksAt (
                            note.startSample), 0, passRegion.lengthInTicks - 1);
                        const auto offTick = midiCaptureTicksAt (ev.samplePos);
                        committed.lengthInTicks = std::clamp<std::int64_t> (
                            offTick - committed.startTick, 1, passRegion.lengthInTicks - committed.startTick);
                        passRegion.notes.push_back (committed);
                        note.active = false;
                    }
                    else
                    {
                        const std::uint8_t bytes[] { ev.status, ev.data1, ev.data2 };
                        MidiCc committed;
                        if (MidiCc::fromMessage (bytes,
                            statusType == 0xc0 || statusType == 0xd0 ? 2 : 3,
                            std::clamp<std::int64_t> (midiCaptureTicksAt (ev.samplePos),
                                                     0, passRegion.lengthInTicks - 1), committed))
                        {
                            passRegion.ccs.push_back (committed);
                            const auto lane = (size_t) committed.laneKey();
                            controllerState[lane] = committed;
                            controllerValid[lane] = true;
                        }
                    }
                }

                // A held note is closed at every seam and remains active so
                // the following pass begins with an implicit tick-zero
                // retrigger. This keeps each take independently playable.
                for (int key = 0; key < (int) activeNotes.size(); ++key)
                {
                    const auto& note = activeNotes[(size_t) key];
                    if (! note.active) continue;
                    MidiNote committed;
                    committed.channel = key / 128 + 1;
                    committed.noteNumber = key % 128;
                    committed.velocity = note.velocity;
                    committed.startTick = std::clamp<std::int64_t> (midiCaptureTicksAt (
                        note.startSample), 0, passRegion.lengthInTicks - 1);
                    committed.lengthInTicks = std::max<std::int64_t> (
                        1, passRegion.lengthInTicks - committed.startTick);
                    passRegion.notes.push_back (committed);
                }

                if (followed)
                {
                    for (int key = 0; key < (int) controllerState.size(); ++key)
                    {
                        if (! controllerValid[(size_t) key]) continue;
                        const auto& value = controllerState[(size_t) key];
                        if (value.kind != MidiCc::Kind::ControlChange || value.value <= 0) continue;
                        auto reset = value;
                        reset.value = 0;
                        reset.atTick = std::max<std::int64_t> (
                            0, passRegion.lengthInTicks - 1);
                        passRegion.ccs.push_back (reset);
                    }
                }
                return passRegion;
            };

            // The window keeps the bounds of the newest passes only. A seek
            // waits for the loop take to end, so every older pass covered the
            // whole capture range, and the events it left in the queue are
            // what was played in it. Building those passes, rather than only
            // reading their events, leaves the notes and controls the first
            // kept pass starts from unchanged.
            if (midiLoopPassCount > 0)
                while (drainedIndex < drained.size()
                       && drained[drainedIndex].passOrdinal < midiLoopPasses[0].passOrdinal)
                {
                    PassDescriptor evicted;
                    evicted.passOrdinal = drained[drainedIndex].passOrdinal;
                    evicted.lengthInSamples = captureLength;
                    evicted.endsPass = true;
                    auto passRegion = buildPass (evicted, evicted.passOrdinal > 1, true);
                    if (! passRegion.notes.empty() || ! passRegion.ccs.empty())
                        recordedMidiPasses.push_back ({ t, std::move (passRegion), midiJournalHandles[(size_t) t].id, evicted.passOrdinal });
                }

            for (int passIndex = 0; passIndex < midiLoopPassCount; ++passIndex)
            {
                const auto& pass = midiLoopPasses[(size_t) passIndex];
                if (pass.lengthInSamples <= 0) continue;

                // An ordinal the window holds no bounds for only carries its
                // held notes and controls on.
                while (drainedIndex < drained.size()
                       && drained[drainedIndex].passOrdinal < pass.passOrdinal)
                    seedState (drained[drainedIndex++]);

                auto passRegion = buildPass (pass, passIndex > 0 || pass.passOrdinal > 1,
                                             passIndex + 1 < midiLoopPassCount);
                if (! passRegion.notes.empty() || ! passRegion.ccs.empty())
                    nonemptyPasses.push_back (std::move (passRegion));
            }

            if (nonemptyPasses.empty())
            {
                cap.reset();
                continue;
            }
            for (const auto& pass : nonemptyPasses)
                recordedMidiPasses.push_back ({ t, pass, midiJournalHandles[(size_t) t].id, pass.provenance.loopPassOrdinal });

            MidiRegion region = std::move (nonemptyPasses.back());
            for (auto it = nonemptyPasses.rbegin() + 1;
                 it != nonemptyPasses.rend(); ++it)
            {
                region.previousTakes.push_back (makeMidiTakeRef (*it));
                trimMidiTakeHistory (region);
            }

            const auto newStart = region.timelineStart;
            const auto newEnd = newStart + region.lengthInSamples;
            session.track (t).midiRegions.mutate (
                [&region, newStart, newEnd] (std::vector<MidiRegion>& regions)
                {
                    for (auto it = regions.begin(); it != regions.end(); )
                    {
                        const auto existingStart = it->timelineStart;
                        const auto existingEnd = existingStart + it->lengthInSamples;
                        const bool fullyContained = existingStart >= newStart
                                                 && existingEnd <= newEnd;
                        if (fullyContained)
                        {
                            region.previousTakes.push_back (makeMidiTakeRef (*it));
                            for (auto& deeper : it->previousTakes)
                                region.previousTakes.push_back (std::move (deeper));
                            trimMidiTakeHistory (region);
                            it = regions.erase (it);
                            continue;
                        }

                        // A final partial pass may sit inside a longer MIDI
                        // region. Preserve the longer region on the timeline,
                        // but add compatible, range-sliced payloads after the
                        // loop-pass history so cycling remains aligned.
                        if (existingStart <= newStart && existingEnd >= newEnd)
                        {
                            const auto sliceOffset = newStart - existingStart;
                            const auto sliceLength = newEnd - newStart;
                            MidiTakeRef sliced;
                            if (sliceMidiTake (makeMidiTakeRef (*it),
                                               it->lengthInSamples,
                                               sliceOffset, sliceLength, sliced))
                                region.previousTakes.push_back (std::move (sliced));
                            for (const auto& deeper : it->previousTakes)
                                if (sliceMidiTake (deeper, it->lengthInSamples,
                                                   sliceOffset, sliceLength, sliced))
                                    region.previousTakes.push_back (std::move (sliced));
                            trimMidiTakeHistory (region);
                        }
                        ++it;
                    }
                    regions.push_back (std::move (region));
                });

            cap.reset();
            continue;
        }

        MidiRegion region;
        region.timelineStart   = recordStartSample;
        region.lengthInSamples = totalSamples;
        region.lengthInTicks   = totalSamples > 0 ? std::max<std::int64_t> (1,
            midiCaptureTicksAt (totalSamples)) : 0;
        region.recordedAtBPM   = (double) bpm;

        // Pair Note On / Note Off into MidiNote entries. Pending map keyed
        // on (channel, noteNumber) so concurrent notes on different keys
        // don't collide. Vel-0 Note On counts as Note Off (running-status
        // controllers use this convention to save bandwidth).
        struct PendingNote { std::int64_t startSample; int velocity; };
        std::unordered_map<int, PendingNote> pending;
        auto noteKey = [] (int ch, int note) { return ch * 256 + note; };

        for (const auto& ev : drained)
        {
            // Drop events captured before the take's logical start (count-in
            // pre-roll fires the audio callback but the take begins at
            // recordStartSample = activeRecordStart).
            if (ev.samplePos < 0) continue;
            if (ev.samplePos >= totalSamples) continue;

            const int channel = (ev.status & 0x0F) + 1;     // 1..16
            const int statusType = ev.status & 0xF0;

            if (statusType == 0x90 && ev.data2 > 0)         // Note On
            {
                pending[noteKey (channel, ev.data1)] = { ev.samplePos, ev.data2 };
            }
            else if (statusType == 0x80                      // Note Off
                     || (statusType == 0x90 && ev.data2 == 0))
            {
                const auto k = noteKey (channel, ev.data1);
                auto it = pending.find (k);
                if (it == pending.end()) continue;
                MidiNote n;
                n.channel    = channel;
                n.noteNumber = ev.data1;
                n.velocity   = it->second.velocity;
                n.startTick  = std::clamp<std::int64_t> (midiCaptureTicksAt (
                    it->second.startSample), 0, region.lengthInTicks - 1);
                const auto offTick = midiCaptureTicksAt (ev.samplePos);
                n.lengthInTicks = std::clamp<std::int64_t> (
                    offTick - n.startTick, 1, region.lengthInTicks - n.startTick);
                region.notes.push_back (n);
                pending.erase (it);
            }
            else
            {
                const std::uint8_t bytes[] { ev.status, ev.data1, ev.data2 };
                MidiCc c;
                if (MidiCc::fromMessage (bytes, statusType == 0xc0 || statusType == 0xd0 ? 2 : 3,
                    std::clamp<std::int64_t> (midiCaptureTicksAt (ev.samplePos),
                                             0, region.lengthInTicks - 1), c))
                    region.ccs.push_back (c);
            }
        }

        // Hanging notes - any Note On still in `pending` had no matching
        // Note Off in the captured stream. Truncate them to the end of
        // the region so the saved data has no dangling state. Real DAWs
        // also do this on punch-out / stop.
        for (const auto& [key, pn] : pending)
        {
            MidiNote n;
            n.channel    = (key / 256);
            n.noteNumber = (key % 256);
            n.velocity   = pn.velocity;
            n.startTick  = std::clamp<std::int64_t> (midiCaptureTicksAt (
                pn.startSample), 0, region.lengthInTicks - 1);
            n.lengthInTicks = std::max ((std::int64_t) 1,
                region.lengthInTicks - n.startTick);
            region.notes.push_back (n);
        }

        if (region.notes.empty() && region.ccs.empty())
        {
            cap.reset();
            continue;
        }

        // Take-history capture. Any existing MIDI region whose
        // timeline range sits fully inside the new take's range gets
        // moved into the new region's previousTakes (with its own
        // deeper history forwarded so an overdub-of-an-overdub doesn't
        // lose grandparent takes). Partial overlaps are intentionally
        // NOT absorbed - the user can still see / cycle to the older
        // takes via the badge UI; partial-overlap merging would need
        // a tick-domain split routine that's out of scope here.
        recordedMidiPasses.push_back ({ t, region, midiJournalHandles[(size_t) t].id, 1 });
        const std::int64_t newStart = region.timelineStart;
        const std::int64_t newEnd   = newStart + region.lengthInSamples;
        session.track (t).midiRegions.mutate (
            [&region, newStart, newEnd] (std::vector<MidiRegion>& mregs)
            {
                for (auto it = mregs.begin(); it != mregs.end(); )
                {
                    const auto exStart = it->timelineStart;
                    const auto exEnd   = it->timelineStart + it->lengthInSamples;
                    const bool fullyContained = exStart >= newStart && exEnd <= newEnd;
                    if (! fullyContained) { ++it; continue; }

                    region.previousTakes.push_back (makeMidiTakeRef (*it));

                    for (auto& deeper : it->previousTakes)
                        region.previousTakes.push_back (std::move (deeper));

                    trimMidiTakeHistory (region);

                    it = mregs.erase (it);
                }

                mregs.push_back (std::move (region));
            });

        cap.reset();
    }

    // Retries wait on the message thread, so a Stop gets one budget of them for
    // all its takes: a mount that has gone away fails every take's check, and
    // past the budget each take gets a single look.
    int reopenRetriesLeft = fileimport::detail::kTransientFileAttempts - 1;

    // Tear down writers (this flushes the threaded queues and closes the
    // WAV files), then commit a Region for each.
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& slot = writers[(size_t) t];
        if (slot == nullptr) continue;

        const auto acceptedFrames = slot->framesWritten;
        // Producer stopped (active false + audioInFlight drained above): the
        // pool drains this writer's ring to empty and flushes it on this thread,
        // then unregisters it, so the file is complete before reset() closes it.
        drainPool.remove (slot->writer.get());
        slot->writer.reset();  // flush + close

        const auto path = std::filesystem::u8path (slot->file.getFullPathName().toStdString());
        auto persistedFrames = persistedFrameProbe (path);
        for (; ! persistedFrames && reopenRetriesLeft > 0; --reopenRetriesLeft)
        {
            std::this_thread::sleep_for (std::chrono::milliseconds (20));
            persistedFrames = persistedFrameProbe (path);
        }
        // A file that cannot be reopened has not been shown to be short, so it
        // stays, and the take stands unless the sink itself reported a failure.
        const bool sinkFailed = slot->sinkWriteFailed.load (std::memory_order_acquire);
        const auto frames = persistedFrames ? std::min (acceptedFrames, *persistedFrames)
                          : sinkFailed      ? std::int64_t { 0 }
                                            : acceptedFrames;
        if (! persistedFrames)
            std::fprintf (stderr,
                          "[Dusk Studio/RecordManager] stopRecording: track %d could not "
                          "reopen \"%s\" to count its frames; the file is kept.\n",
                          t + 1, slot->file.getFullPathName().toRawUTF8());
        auto fails = slot->writeFailures.load (std::memory_order_relaxed);
        if (sinkFailed || frames < acceptedFrames)
        {
            fails = std::max<std::uint64_t> (1, fails);
            std::fprintf (stderr,
                          "[Dusk Studio/RecordManager] stopRecording: track %d WAV write "
                          "failed; %lld of %lld accepted frames are readable in \"%s\".\n",
                          t + 1, (long long) frames, (long long) acceptedFrames,
                          slot->file.getFullPathName().toRawUTF8());
        }
        if (fails > 0)
            lastRecordErrors.push_back ({ t, RecordErrorKind::WavWrite, fails });

        // Latency compensation is applied independently to every loop pass.
        // The writer remains one continuous spool; only each take reference's
        // source offset and length are head-trimmed at commit.
        const std::int64_t shifted = (loopPlan.enabled
                                          ? loopPlan.captureStartSample
                                          : recordStartSample)
                                   - recordLatencyOffsetSamples;
        const std::int64_t trim = shifted < 0 ? -shifted : 0;
        std::vector<AudioTake> passTakes;

        if (loopPlan.enabled)
        {
            passTakes.reserve ((size_t) slot->loopPassCount);
            const auto captureLength = loopPlan.captureEndSample
                                     - loopPlan.captureStartSample;
            for (int i = 0; i < slot->loopPassCount; ++i)
            {
                const auto& pass = slot->loopPasses[(size_t) i];
                if (pass.writeFailed || pass.lengthInSamples <= 0
                    || trim >= pass.lengthInSamples || pass.sourceOffset > frames
                    || pass.lengthInSamples > frames - pass.sourceOffset)
                    continue;
                AudioTake passTake;
                passTake.file = slot->file;
                passTake.timelineStart = std::max<std::int64_t> (0, shifted);
                passTake.lengthInSamples = pass.lengthInSamples - trim;
                passTake.sourceOffset = pass.sourceOffset + trim;
                passTake.numChannels = slot->numChannels;
                passTake.provenance = {
                    gestureCapturedAtMs, pass.passOrdinal,
                    ! pass.endsPass || pass.lengthInSamples < captureLength,
                    slot->printed, slot->stripSettings
                };
                passTakes.push_back (std::move (passTake));
            }
        }
        else if (frames > 0 && trim < frames)
        {
            AudioTake take;
            take.file = slot->file;
            take.timelineStart = std::max<std::int64_t> (0, shifted);
            take.lengthInSamples = frames - trim;
            take.sourceOffset = trim;
            take.numChannels = slot->numChannels;
            take.provenance.printed = slot->printed;
            take.provenance.stripSettings = slot->stripSettings;
            passTakes.push_back (std::move (take));
        }

        if (! passTakes.empty())
        {
            auto& track = session.track (t);
            for (auto& take : passTakes)
                take.id = session.allocateTakeId();

            // Only the newest pass goes on the timeline. What it covers is
            // carved out of the regions under it; their takes stay whole, and
            // one naming no take becomes a take ahead of this recording's.
            const auto& newest = passTakes.back();
            promoteTakeRange (session, track, newest, newest.timelineStart,
                              newest.timelineStart + newest.lengthInSamples);
            for (auto& take : passTakes)
            {
                take.name = nextTakeName (track);
                track.takes.push_back (std::move (take));
            }
        }
        else
        {
            if (frames > 0 && trim >= frames)
            {
                std::fprintf (stderr,
                              "[Dusk Studio/RecordManager] stopRecording: track %d take "
                              "discarded - latency offset head-trim (%lld) consumed all "
                              "%lld recorded frames.\n",
                              t + 1, (long long) trim, (long long) frames);
                lastRecordErrors.push_back (
                    { t, RecordErrorKind::OffsetConsumedTake, (std::uint64_t) frames });
            }
            if (persistedFrames)
                slot->file.deleteFile();
        }
        slot.reset();
    }

    // Build the per-track diff: only emit an entry for tracks whose
    // regions OR midiRegions actually changed during the commit. The
    // engine reads lastCommitDiff right after this method returns and
    // wraps it in an UndoableAction so Ctrl+Z reverts the take.
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& afterA = session.track (t).regions;
        auto  afterM = session.track (t).midiRegions.current();
        const bool audioChanged = ! (afterA.size() == beforeAudio[(size_t) t].size()
                                      && std::equal (afterA.begin(), afterA.end(),
                                                      beforeAudio[(size_t) t].begin(),
                                                      sameAudioRegion));
        // Deep-compare like the audio path: an overdub that replaces exactly
        // one region keeps the count equal, so size alone misses it and the
        // take becomes un-undoable. Event contents matter too - with
        // previousTakes at its cap, a same-length redo with the same note
        // count would otherwise compare equal.
        const bool midiChanged  = ! midiMergeCapture
                                && ! (afterM.size() == beforeMidi[(size_t) t].size()
                                      && std::equal (afterM.begin(), afterM.end(),
                                                      beforeMidi[(size_t) t].begin(),
                                                      sameMidiRegion));
        const bool takesChanged = ! sameTakeIds (session.track (t).takes,
                                                 beforeTakes[(size_t) t]);
        if (! audioChanged && ! midiChanged && ! takesChanged) continue;

        TrackCommitDiff diff;
        diff.trackIndex  = t;
        diff.audioBefore = std::move (beforeAudio[(size_t) t]);
        diff.audioAfter  = afterA;
        diff.midiBefore  = std::move (beforeMidi[(size_t) t]);
        diff.midiAfter   = std::move (afterM);
        diff.takesBefore = std::move (beforeTakes[(size_t) t]);
        diff.takesAfter  = session.track (t).takes;
        lastCommitDiff.push_back (std::move (diff));
    }
}

void RecordManager::setLinearMidiCaptureEndSample (std::optional<std::int64_t> endSample) noexcept
{
    AudioInFlightScope guard (audioInFlight);
    if (! active.load (std::memory_order_seq_cst) || loopPlan.enabled) return;
    linearMidiCaptureLength.store (endSample
        ? std::max<std::int64_t> (0, *endSample - recordStartSample) : -1,
        std::memory_order_relaxed);
}

template <typename MidiEvents>
void RecordManager::writeMidiBlockImpl (int trackIndex,
                                        const MidiEvents& events,
                                        std::int64_t blockStartFromRecord,
                                        const LoopCaptureSpan* explicitLoopSpan,
                                        int numSamples) noexcept
{
    AudioInFlightScope guard (audioInFlight);
    if (! active.load (std::memory_order_seq_cst)) return;
    if (trackIndex < 0 || trackIndex >= Session::kNumTracks) return;
    auto& cap = midiCaptures[(size_t) trackIndex];
    if (cap == nullptr) return;
    const auto& selectedLoopSpan = explicitLoopSpan != nullptr
                                 ? *explicitLoopSpan : currentLoopSpan;
    if (loopPlan.enabled && (selectedLoopSpan.passOrdinal < 1 || selectedLoopSpan.numSamples <= 0))
        return;
    const int passOrdinal = loopPlan.enabled ? selectedLoopSpan.passOrdinal : 1;
    const auto linearLength = linearMidiCaptureLength.load (std::memory_order_relaxed);

    for (const auto meta : events)
    {
        const auto m = meta.getMessage();
        const auto* raw = m.getRawData();
        const int   sz  = m.getRawDataSize();
        if (raw == nullptr || sz < 1) continue;

        // Channel-voice messages we care about for 4b: Note On / Note Off
        // / CC / pitch bend / channel pressure / poly pressure / program.
        // System messages (sysex, clock, transport) are intentionally
        // dropped - they're not part of the per-track musical content.
        const auto status = (std::uint8_t) raw[0];
        if (status < 0x80 || status >= 0xF0) continue;
        const auto statusType = status & 0xF0;
        const int expectedSize = (statusType == 0xC0 || statusType == 0xD0)
                               ? 2 : 3;
        if (sz != expectedSize || raw[1] >= 0x80
            || (expectedSize == 3 && raw[2] >= 0x80))
            continue;

        // Loop spans accept the original callback buffer. inputOffset names
        // the first event position in the captured slice; normalize retained
        // events back to pass-relative coordinates before the FIFO write.
        if (loopPlan.enabled
            && (selectedLoopSpan.passOrdinal < 1
                || meta.samplePosition < selectedLoopSpan.inputOffset
                || meta.samplePosition
                     >= selectedLoopSpan.inputOffset + selectedLoopSpan.numSamples))
            continue;
        auto samplePos = loopPlan.enabled
            ? (selectedLoopSpan.timelineStart - loopPlan.captureStartSample
               + meta.samplePosition - selectedLoopSpan.inputOffset)
            : (blockStartFromRecord + meta.samplePosition);
        if (samplePos < 0) continue;
        if (linearLength >= 0 && samplePos >= linearLength)
        {
            if (statusType != 0x80 && ! (statusType == 0x90 && raw[2] == 0)) continue;
            samplePos = linearLength;
        }
        const auto second = sz == 3 ? (std::uint8_t) raw[2] : std::uint8_t { 0 };
        const bool retained = cap->stream.pushEvent (passOrdinal, samplePos, status,
                                                      (std::uint8_t) raw[1], second);
        if (cap->pendingPlayback)
        {
            if (retained)
                cap->pendingPlayback->pushEvent (passOrdinal, samplePos, status, (std::uint8_t) raw[1], second);
            else
                cap->pendingPlayback->recoverGap();
        }
        if (midiMergeCapture) continue;

        int needed = 1;
        if (cap->fifo.getFreeSpace() < needed)
        {
            cap->overflowCount.fetch_add (1, std::memory_order_relaxed);
            // stopRecording cannot consume until active is cleared and this
            // AudioInFlightScope exits, so the producer may safely retire the
            // oldest slot here. Keep the bounded capture biased toward the
            // newest events and loop passes.
            int r1 = 0, rsz1 = 0, r2 = 0, rsz2 = 0;
            cap->fifo.prepareToRead (needed, r1, rsz1, r2, rsz2);
            if (rsz1 + rsz2 < needed)
            {
                cap->fifo.finishedRead (0);
                continue;
            }
            cap->fifo.finishedRead (needed);
        }
        int s1 = 0, sz1 = 0, s2 = 0, sz2 = 0;
        cap->fifo.prepareToWrite (needed, s1, sz1, s2, sz2);
        if (sz1 + sz2 < needed)
        {
            cap->overflowCount.fetch_add (1, std::memory_order_relaxed);
            // Don't advance the write pointer when we didn't write - calling
            // finishedWrite(sz1+sz2) would expose stale/uninitialized slots
            // to the reader on drain. finishedWrite(0) matches the actual
            // bytes written. Rare today (the getFreeSpace guard above
            // usually catches the no-room case first) but not strictly
            // unreachable - getFreeSpace + prepareToWrite aren't atomic,
            // a concurrent drain could shrink the window in between.
            cap->fifo.finishedWrite (0);
            continue;
        }
        auto& slot = cap->events[(size_t) s1];
        slot.samplePos = samplePos;
        slot.status = status;
        slot.data1  = sz >= 2 ? (std::uint8_t) raw[1] : 0;
        slot.data2  = sz >= 3 ? (std::uint8_t) raw[2] : 0;
        slot.passOrdinal = loopPlan.enabled ? selectedLoopSpan.passOrdinal : 0;
        cap->fifo.finishedWrite (needed);
    }
    auto end = loopPlan.enabled
        ? selectedLoopSpan.timelineStart - loopPlan.captureStartSample + selectedLoopSpan.numSamples
        : blockStartFromRecord + std::max (0, numSamples);
    if (linearLength >= 0)
        end = std::min (end, linearLength);
    const bool complete = loopPlan.enabled && selectedLoopSpan.endsPass;
    cap->stream.publishProgress (passOrdinal, end, complete);
    if (cap->pendingPlayback)
        cap->pendingPlayback->publishProgress (passOrdinal, end, complete);
    cap->lastPassOrdinal = passOrdinal;
    cap->lastEndSample = std::max<std::int64_t> (0, end);
}

void RecordManager::writeMidiBlock (int trackIndex,
                                    const dusk::MidiBuffer& events,
                                    std::int64_t blockStartFromRecord,
                                    const LoopCaptureSpan* explicitLoopSpan,
                                    int numSamples) noexcept
{
    writeMidiBlockImpl (trackIndex, events, blockStartFromRecord, explicitLoopSpan, numSamples);
}

void RecordManager::writeInputBlock (int trackIndex,
                                     const float* L,
                                     const float* R,
                                     int numSamples,
                                     const LoopCaptureSpan* explicitLoopSpan) noexcept
{
    AudioInFlightScope guard (audioInFlight);
    if (! active.load (std::memory_order_seq_cst)) return;
    if (numSamples == 0) return;
    if (trackIndex < 0 || trackIndex >= Session::kNumTracks) return;
    auto& slot = writers[(size_t) trackIndex];
    if (slot == nullptr || slot->writer == nullptr || L == nullptr) return;
    const auto& selectedLoopSpan = explicitLoopSpan != nullptr
                                 ? *explicitLoopSpan : currentLoopSpan;

    // Build the channel-pointer array to match the writer's channel count.
    // push() reads numChannels pointers from the array, so each slot it
    // touches must be non-null.
    //   - Mono writer (numChannels == 1): only L is read; R is ignored even
    //     if the caller supplied it (mono-armed track + stereo input is a
    //     caller bug, asserted below).
    //   - Stereo writer (numChannels == 2): if R is null we duplicate L so
    //     the second channel is never a missing pointer.
    jassert (L != nullptr);
    if (loopPlan.enabled
        && (selectedLoopSpan.passOrdinal < 1 || selectedLoopSpan.numSamples <= 0))
        return;
    const int samplesToWrite = loopPlan.enabled
        ? std::min (numSamples, selectedLoopSpan.numSamples) : numSamples;
    if (samplesToWrite <= 0) return;

    const float* channels[2] = { L, (R != nullptr) ? R : L };
    jassert (channels[0] != nullptr
             && (slot->numChannels < 2 || channels[1] != nullptr));
    const auto sourceOffset = slot->framesWritten;
    PassDescriptor* descriptor = nullptr;
    if (loopPlan.enabled)
    {
        if (slot->loopPassCount > 0
            && slot->loopPasses[(size_t) (slot->loopPassCount - 1)].passOrdinal
                   == selectedLoopSpan.passOrdinal)
        {
            descriptor = &slot->loopPasses[(size_t) (slot->loopPassCount - 1)];
        }
        else if (slot->loopPassCount == kMaxLoopPassesPerGesture)
        {
            // Earlier passes are never evicted, so a pass with no room for its
            // bounds is left out whole: nothing spooled, counted once per pass.
            if (selectedLoopSpan.passOrdinal != slot->lastDroppedPassOrdinal)
            {
                slot->lastDroppedPassOrdinal = selectedLoopSpan.passOrdinal;
                ++slot->droppedLoopPasses;
            }
            return;
        }
        else
        {
            descriptor = &slot->loopPasses[(size_t) slot->loopPassCount++];
            *descriptor = {};
            descriptor->passOrdinal = selectedLoopSpan.passOrdinal;
            descriptor->sourceOffset = sourceOffset;
        }
    }

    if (slot->writer->push (channels, slot->numChannels, samplesToWrite))
    {
        slot->framesWritten += samplesToWrite;
        if (descriptor != nullptr)
        {
            descriptor->lengthInSamples += samplesToWrite;
            descriptor->endsPass = descriptor->endsPass || selectedLoopSpan.endsPass;
        }
    }
    else
    {
        slot->writeFailures.fetch_add (1, std::memory_order_relaxed);
        if (descriptor != nullptr)
            descriptor->writeFailed = true;
    }
}
} // namespace duskstudio
