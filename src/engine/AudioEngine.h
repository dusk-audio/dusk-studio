#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <utility>
#include "../dsp/AuxLaneStrip.h"
#include "../dsp/BusStrip.h"
#include "../dsp/ChannelStrip.h"
#include "../dsp/CompStageAlign.h"
#include "../dsp/MasterBus.h"
#include "../dsp/MasteringChain.h"
#include "../dsp/Metronome.h"
#include "../dsp/PitchDetector.h"
#include "../foundation/IntDelayLine.h"
#include "../foundation/AtomicTransportPosition.h"
#include "../foundation/MessageThread.h"
#include "../foundation/RtAttributes.h"
#include "../foundation/SmoothedValue.h"
#include "../foundation/TransportPosition.h"
#include "../foundation/UndoManager.h"
#include "KeyRouting.h"
#include "MidiButtonEdges.h"
#include "MidiSyncReceiver.h"
#include "MidiTimeCodeReceiver.h"
#include "MidiClockEmitter.h"
#include "MidiTimeCodeEmitter.h"
#include "MidiAudition.h"
#include "MidiPanic.h"
#include "midi/MidiDevices.h"
#include "midi/MidiSort.h"
#include "device/DeviceManager.h"
#include "device/IODevice.h"
#include "device/IODeviceCallback.h"
#include "device/MicrophoneAccess.h"
#include "../session/Session.h"
#include "../session/RegionEditActions.h"
#include "../session/MidiRecoveryWriter.h"
#include "MidiTimelineSchedule.h"
#include "AudioWorkerPool.h"
#include "CaptureSchedule.h"
#include "MasteringPlayer.h"
#include "OwnTakeWindow.h"
#include "PlaybackEngine.h"
#include "PluginManager.h"
#include "PluginStateManifest.h"
#include "RecordManager.h"
#include "TimelineSampleRate.h"
#include "Transport.h"

namespace dusk::audio { class ThreadedFileWriter; }
namespace duskstudio::sfz { class LibraryService; }

namespace duskstudio
{
class DuskStudioPlayHead;

class SessionUndoManager final : private dusk::UndoManager
{
public:
    using Actions = UndoManager::Actions;

    explicit SessionUndoManager (std::function<bool (const Actions&, bool)> guard = {})
        : canReplay (std::move (guard)) {}

    using UndoManager::addChangeListener;
    using UndoManager::removeChangeListener;
    using UndoManager::dispatchPendingMessages;
    using UndoManager::beginNewTransaction;
    using UndoManager::perform;
    using UndoManager::clearUndoHistory;
    using UndoManager::canUndo;
    using UndoManager::canRedo;
    using UndoManager::getUndoDescription;
    using UndoManager::getRedoDescription;
    using UndoManager::getUndoDescriptions;
    using UndoManager::getRedoDescriptions;
    using UndoManager::getNumberOfUnitsTakenUpByStoredCommands;
    using UndoManager::setMaxNumberOfStoredUnits;

    Actions actionsForReplay (bool redo) const { return redo ? getRedoActions() : getUndoActions(); }

    // False when the guard refuses, and also when an action refuses its replay:
    // the history is gone then, though the underlying manager reports a replay.
    bool undo() { return replay (false); }
    bool redo() { return replay (true); }

private:
    bool replay (bool redo)
    {
        const auto actions = actionsForReplay (redo);
        if (actions.empty() || (canReplay && ! canReplay (actions, redo))) return false;
        if (! (redo ? UndoManager::redo() : UndoManager::undo())) return false;
        return canUndo() || canRedo();
    }

    std::function<bool (const Actions&, bool)> canReplay;
};

// input -> channel strip (live or playback source) -> aux/master.
// Owns Transport, recording, playback, plugin host.
class AudioEngine final : public device::IODeviceCallback
{
public:
    // Recording / Mixing / Aux share the live track-to-master path; only
    // UI changes between them. Mastering swaps signal flow to stereo
    // file -> MasteringChain -> output.
    enum class Stage { Recording, Mixing, Aux, Mastering };

    // initialWorkers seeds the parallel strip-DSP worker count applied at the
    // first prepare (so Auto takes effect at startup without a re-prepare). The
    // UI layer resolves it from per-machine AppConfig; headless callers default
    // to 0 (serial). DUSKSTUDIO_AUDIO_WORKERS overrides it at every prepare.
    explicit AudioEngine (Session& sessionToBindTo, int initialWorkers = 0);
    ~AudioEngine() override;

    // Message thread. Target worker count for the next prepare; clamped to the
    // host cap. Does NOT re-prepare - caller drives a device-callback detach/
    // reattach (as the Audio Settings panel does) to apply it live. Ignored
    // while DUSKSTUDIO_AUDIO_WORKERS pins the count.
    void setDesiredWorkers (int n) noexcept { desiredWorkers = std::max (0, n); }

    // Largest worker count the engine can use: the strips fan out across at most
    // kMaxDspLanes - 1 worker lanes (the audio callback runs the last lane
    // itself). Single source of truth for AppConfig's settings/manual cap.
    static constexpr int getMaxWorkerCount() noexcept { return kMaxDspLanes - 1; }

    // Message thread. CALLER MUST have removed this engine as the audio callback
    // first (so no audio thread is inside the worker pool's runBlock) - the
    // Audio Settings panel detaches around the change. Stops+restarts the pool
    // to the current desired count. This is the ONLY live-reconfigure path;
    // routine device re-opens (buffer-size/rate changes) must NOT touch the pool
    // because their prepare runs while the callback is still attached.
    void applyDesiredWorkers();

    // Process gate. suspendProcessing (message thread) raises a flag the audio
    // callback checks at entry, then blocks until in-flight callbacks drain;
    // until resumeProcessing the callback emits silent buffers. Used to make
    // re-prepare provably exclusive of processing (Ardour's process-lock
    // pattern). prepareForSelfTest brackets itself with these automatically.
    void suspendProcessing();
    void resumeProcessing() noexcept;

    // Count of callbacks the process gate turned into silent early-outs.
    // BounceEngine compares it around each offline-render callback: a gated
    // block wrote silence without advancing engine state and must be re-run,
    // not committed to the file.
    std::int64_t getGatedBlockCount() const noexcept
    {
        return earlyOutBlocks.load (std::memory_order_relaxed);
    }

    std::uint64_t getProcessingSuspendCount() const noexcept
    {
        return processingSuspends.load (std::memory_order_relaxed);
    }

    // True between suspendProcessing() and resumeProcessing(). Acquire pairs
    // with the release in resumeProcessing so a reader that sees "running"
    // also sees the state the resume published.
    bool isProcessingSuspended() const noexcept
    {
        return processingSuspended.load (std::memory_order_acquire);
    }

    // Test-only. Immediately stop+start the pool to `n` workers. Safe only when
    // no audio callback is concurrently in runBlock() - the offline self-test
    // drives the callback synchronously, so the A/B harness can flip the count
    // between captures.
    void setWorkerCountForTest (int n);

    // Test-only, Linux: the kernel thread id of every DSP worker, in lane order.
    std::vector<std::int64_t> dspWorkerThreadIdsForTest() const { return workerPool.workerThreadIdsForTest(); }

    // Blocks whose strip pass the worker pool ran since the engine was made.
    // The audio thread counts them; any thread may read.
    std::uint64_t getPoolDispatchCount() const noexcept
    {
        return poolDispatches.load (std::memory_order_relaxed);
    }

    // Test-only: the worker threads the pool runs now, 0 when it is off.
    int activeDspWorkersForTest() const noexcept
    {
        return workerPool.isActive() ? workerPool.laneCount() - 1 : 0;
    }

    // Test-only, between callbacks: whether the last block kept track t's strip
    // off the worker lanes for its hardware insert.
    bool stripHeldOnAudioThreadForTest (int t) const noexcept
    {
        return trackJobs[(size_t) t].hardwareInsert;
    }

    // Test-only. True hands every block to every lane of an active pool, each
    // lane running the tracks from its dspLaneFirstTrack to the next lane's,
    // however few strips have work; false puts the dispatch rule back.
    void setPoolDispatchForcedForTest (bool forced) noexcept
    {
        poolDispatchForced.store (forced, std::memory_order_relaxed);
    }

    // Test-only: the lanes the last block's strips ran on, the audio thread's
    // own included, or 0 when the audio thread ran them alone. Any thread.
    int getLastPoolLanesForTest() const noexcept
    {
        return lastPoolLanes.load (std::memory_order_relaxed);
    }

    // Test-only: how many times DSP worker `lane` has woken.
    std::uint32_t dspWorkerWakesForTest (int lane) const noexcept
    {
        return workerPool.workerWakeCountForTest (lane);
    }

    // The first track of DSP lane `lane` of `lanes` when a test forces every
    // lane to run (setPoolDispatchForcedForTest). Each lane runs the tracks up
    // to the next lane's first.
    static constexpr int dspLaneFirstTrack (int lane, int lanes) noexcept
    {
        return keyrouting::fixedLaneFirstTrack (lane, lanes);
    }

    // The audio-device orchestrator. The settings UI + self-test drive it through
    // the dusk API (IODevice / DeviceSetup / listener callbacks); no JUCE device
    // type crosses this boundary.
    device::DeviceManager& getDeviceManager() noexcept { return deviceManager; }

    // Detach / reattach the engine from the audio device. Offline render + self-
    // test detach, then drive audioDeviceIOCallback directly. Reattach re-prepares
    // the engine (the device manager fires audioDeviceAboutToStart). Message thread.
    void detachAudioCallback();
    void reattachAudioCallback();
    bool isAudioCallbackRegistered() const { return deviceManager.containsCallback (this); }
    void observeAudioRegistrationForScenario (std::function<void (bool)> observer)
    { audioRegistrationObserver = std::move (observer); }
    void servicePlaybackForScenario() { servicePlayback(); }
    bool playbackServiceIdleForScenario() const
    { return ! playbackServiceTimer.isTimerRunning() && ! playbackServicePosted; }

    // Track FREEZE (message thread). The render is ASYNC (BounceEngine::
    // startFreeze on a worker thread) so a long render never wedges the UI, so
    // the engine exposes the two message-thread halves the dialog drives:
    //   freezePrepare - validate the track (not already frozen, has content, no
    //     hardware insert its takes were printed through) and compute the output
    //     WAV path, a new one for every render, and the render length. Returns
    //     false + getLastFreezeError() on reject; renders nothing.
    //   commitFreeze  - after the worker render lands, point frozenRegion at the
    //     WAV, bypass the instrument, flag the track frozen (release), and
    //     reopen the readers so the audio thread plays the WAV with the plugin +
    //     EQ/comp skipped.
    // unfreezeTrack reverts (live instrument, WAV deleted) - it's cheap, no
    // render, so it stays synchronous.
    bool freezePrepare (int trackIndex, std::filesystem::path& outFile, std::int64_t& lenSamples);
    void commitFreeze  (int trackIndex, const std::filesystem::path& outFile, std::int64_t lenSamples);
    void unfreezeTrack (int trackIndex);
    const std::string& getLastFreezeError() const noexcept { return lastFreezeError; }

    // After a session load, bypass the instrument on every track restored as
    // frozen so the engine-side state matches a same-session freeze (the
    // serializer rebuilds frozenRegion but can't reach the strips). The atomic
    // store survives the async plugin load. Call after plugin restore.
    void reapplyFreezeState() noexcept;

    // Puts every track where plan says. A track's session data and its strip,
    // with the plug-in the strip hosts, move together and nothing reloads, so
    // each plug-in keeps its live state. refollow is Session::permuteTracks's.
    // Refused (false, nothing moved, no hook called) while canMoveTracks says
    // no, when plan does not map the slots one to one, or when a frozen track
    // would change slot. Message thread.
    bool moveTracks (const TrackMovePlan& plan, const TrackSlotMask& refollow = {});
    // The transport is stopped, no offline render drives the engine, and the
    // process gate is not already held.
    bool canMoveTracks() const noexcept;

    // Called around every moveTracks, an undo or redo of one included: before,
    // for whatever shows one of the tracks that move; after, to follow them to
    // their new slots. Either may be empty. Message thread.
    std::function<void (const TrackMovePlan&)> onBeforeTracksMove;
    std::function<void (const TrackMovePlan&)> onTracksMoved;

    // Called by stop() just before the recorder commits, with the mask of tracks
    // it captured, so an edit held half done on one of them is put back first:
    // the commit stores the regions as it finds them as the take's undo state.
    // Message thread.
    std::function<void (std::uint32_t capturedTracks)> onBeforeRecordCommit;
    std::function<void (int trackIndex, int regionIndex)> onMidiPassCommitted;
    // Message thread: resolves a safe recovery folder before each batch is queued.
    std::function<std::filesystem::path()> recoveryFolderForMidi;
    std::function<std::filesystem::path()> journalFolderForMidi;
    void serviceMidiRecording();
    sfz::LibraryService& getSfzLibrary() noexcept { return *sfzLibrary; }
    bool changeSfzLibraryLocation (std::filesystem::path destination, bool moveExisting, std::string& error);
    std::vector<sfz::ManagedSfzLocator> managedSfzInUse() const;
    void setAssetRenderActive (bool active) noexcept;

    // One render at a time drives the engine: a bounce, stems, a freeze or a
    // master export each move the transport, the stage and the mastering player.
    // BounceEngine claims it before anything else of a render happens and lets
    // go once the live engine is back. While it is claimed the transport is the
    // render's alone, so transport input from the user has to be left out.
    bool claimRender() noexcept
    {
        bool expected = false;
        return renderClaimed.compare_exchange_strong (expected, true, std::memory_order_acq_rel);
    }
    void releaseRender() noexcept;
    bool isRenderClaimed() const noexcept { return renderClaimed.load (std::memory_order_acquire); }
    // A plug-in of some track or aux lane is still being loaded. Message thread.
    bool hasPendingPluginLoads() const;
#if DUSKSTUDIO_HAS_MULTISAMPLE
    bool requestNativeMultisampleLoad (
        int trackIndex, std::filesystem::path path,
        std::optional<sfz::ManagedSfzLocator> locator = {},
        std::function<void (bool, std::string)> onDone = {}, int presetIndex = -1,
        bool restoring = false, std::vector<std::uint8_t> state = {},
        std::function<void()> beforeCommit = {}, bool preserveSavedState = false);
    bool replaceNativeMultisample (int trackIndex, std::filesystem::path path, int presetIndex,
                                   std::function<void (bool, std::string)> onDone);
    bool requestManagedSfzRelink (int trackIndex, sfz::ManagedSfzLocator replacement,
        std::function<void (bool, std::string)> onDone = {}, std::function<void()> beforeCommit = {});
    void cancelNativeMultisampleLoad (int trackIndex);
    void serviceMultisampleLoads();
    bool hasPendingMultisampleLoads() const;
    bool hasPendingMultisampleLoad (int trackIndex) const;
    std::string pendingMultisampleName (int trackIndex) const;
    bool multisampleLoadsAwaitDevice() const;
#endif

    Session&          getSession()        noexcept { return session; }
    const Session&    getSession() const   noexcept { return session; }
    Transport&        getTransport()      noexcept { return transport; }
    const Transport&  getTransport() const noexcept { return transport; }
    RecordManager&    getRecordManager()   noexcept { return recordManager; }
    bool              isLoopRecordingActive() const noexcept
        { return recordManager.isLoopCaptureActive(); }
    PlaybackEngine&   getPlaybackEngine()  noexcept { return playbackEngine; }
    using PlaybackReadObserver = void (*) (void*, int, std::int64_t, std::int64_t, std::int64_t,
                                           const float*, const float*, int) noexcept;
    // Install and clear only with the owning callback detached and drained.
    void setPlaybackReadObserver (PlaybackReadObserver observer, void* context) noexcept
    {
        playbackReadObserver = observer;
        playbackReadContext = context;
    }
    PluginManager&    getPluginManager()   noexcept { return pluginManager; }
    MasteringPlayer&  getMasteringPlayer() noexcept { return masteringPlayer; }
    MasteringChain&   getMasteringChain()  noexcept { return masteringChain; }
    bool getMasteringMonoMonitor() const noexcept { return masteringMonoMonitor.load (std::memory_order_relaxed); }
    void setMasteringMonoMonitor (bool mono) noexcept { masteringMonoMonitor.store (mono, std::memory_order_relaxed); }
    MasterBus&        getMasterBus()       noexcept { return master; }
    Metronome&        getMetronome()       noexcept { return metronome; }

    // What a value of one of the mixer's compressor parameters reads as, from
    // a Multi-Comp 2 of that kind (MultiCompStage::valueText, valueFromText
    // and stepsText): the first channel strip's stereo stage for a Strip
    // parameter, the first bus's for a Bus one, the master's included. The
    // plug-in's formatter is a pure function of the value, so every stage of a
    // kind prints alike, and the one asked can be running. Message thread
    // only; empty, or false, in a build without the donor DSP.
    std::string compValueText (CompStage kind, CompParamId id, float value);
    bool        compValueFromText (CompStage kind, CompParamId id, const std::string& text, float& value);
    std::string compStepsText (CompStage kind, CompParamId id, const char* separator);

    // Message thread. Puts a loudness measurement taken before a re-prepare
    // back on the mastering chain, with the process gate held.
    void restoreMasteringLoudness (const LoudnessMeter::History& history);

    // Message thread: replace the session tempo map and republish the lock-free
    // snapshot the audio thread reads. Call setTempoPoints for edits; call
    // publishTempoMap after a session load (or any other mutation of
    // session.tempoMap) to sync the audio-thread copy.
    void setTempoPoints (std::vector<TempoPoint> pts);
    void publishTempoMap();

   #if DUSKSTUDIO_HAS_NATIVE_LV2
    // Where the session keeps the files of the LV2 plug-in on a track.
    std::filesystem::path lv2TrackStateDirectory (int track) const;
   #endif
    Stage getStage() const noexcept { return stage.load (std::memory_order_relaxed); }
    void  setStage (Stage s) noexcept;

    // Re-enumerate MIDI banks with input detached and audio gated, preserving
    // callback registration. Deferred during renders. Message-thread only.
    void refreshMidiInputs();

    // Engine-changed fanout (MIDI device banks rebuilt). Subscribers are keyed
    // by an opaque owner token so a component can register without the engine
    // knowing its type; re-registering the same token replaces its callback.
    // Message thread only, both sides.
    void addChangeCallback (void* token, std::function<void()> fn);
    void removeChangeCallback (void* token);

    // Scenario-only, message thread. How many MIDI hot-plug notices have come
    // in, and whether every one of them is covered by a refresh whose change
    // callbacks have run, with no further pass armed or broadcast queued.
    int midiHotplugNoticesForScenario() const noexcept { return midiHotplugNotices; }
    bool midiHotplugSettledForScenario() const
    {
        return ! midiHotplugTimer.isTimerRunning()
            && ! changeBroadcastPending.load (std::memory_order_acquire)
            && midiHotplugNoticesSettled == midiHotplugNotices;
    }

    // Lightweight: re-map the loaded session's saved per-track MIDI in/out
    // IDENTIFIERS to runtime INDICES against the EXISTING device banks. No
    // bank rebuild / callback detach (the physical devices are unchanged since
    // startup), so it doesn't reconfigure the audio device or churn MIDI
    // handles. Used on session load; MCU + sync re-resolve runs in
    // openConfiguredMidiOutputs. Message-thread only.
    void reresolveTrackMidiFromSession();

    const std::vector<duskstudio::midi::MidiDeviceInfo>& getMidiInputDevices() const noexcept
    {
        return midiIn.getDevices();
    }
    const std::vector<duskstudio::midi::MidiDeviceInfo>& getMidiOutputDevices() const noexcept
    {
        return midiOut.getDevices();
    }

    // Feed the synthetic "Virtual Keyboard (Dusk Studio)" input slot with a
    // complete MIDI message. No-op until the input bank has been built.
    void postVirtualKeyboardMidi (const std::uint8_t* bytes, int numBytes) noexcept
    {
        midiIn.postVirtualKeyboardMidi (bytes, numBytes);
    }

    // Index of the virtual keyboard inside the input bank, or -1 if the bank
    // hasn't been built yet. Used by UI flows that auto-route the on-screen
    // keyboard to a freshly loaded instrument track.
    int getVirtualKeyboardInputIndex() const noexcept { return midiIn.getVirtualKeyboardIndex(); }

    // Message thread. The piano roll's keyboard: a note straight into one MIDI
    // track's MIDI at the start of the next processed block, whatever that
    // track's input, arm and IN, and heard through its strip with the transport
    // stopped as well as rolling. Never recorded. A block that is not processed
    // (suspended, stopped device, offline render, the Mastering stage) leaves
    // the queue as it is for the next one, so a note-on is refused in
    // Mastering, and until the callback has taken the last one in: notes
    // played meanwhile would otherwise all sound at once later. Also false
    // when the note is already held or there is no room to end it. A taken
    // note always ends, through auditionNoteOff or releaseAuditions, whose
    // note-offs are always queued.
    bool auditionNoteOn (int track, int channel, int note, int velocity) noexcept
    {
        const auto drains = auditionDrains.load (std::memory_order_relaxed);
        if (track < 0 || track >= Session::kNumTracks || getStage() == Stage::Mastering
            || drains == auditionOnAtDrain || ! auditionQueue.noteOn (track, channel, note, velocity))
            return false;
        auditionOnAtDrain = drains;
        return true;
    }
    void auditionNoteOff (int track, int channel, int note) noexcept { auditionQueue.noteOff (track, channel, note); }
    void releaseAuditions() noexcept { auditionQueue.releaseAll(); }
    bool isAuditionHeld (int track, int channel, int note) const noexcept
    {
        return auditionQueue.isHeld (track, channel, note);
    }
    // Scenario-only: how many audition messages the callback has taken in.
    std::uint64_t auditionMessagesDelivered() const noexcept
    {
        return auditionDelivered.load (std::memory_order_relaxed);
    }

    // Lazy-open + start delivery thread. Opening every available output
    // at startup blocks the main thread (snd_seq_connect_to is sync).
    // Message-thread only.
    bool ensureMidiOutputOpen (int index) { return midiOut.ensureOpen (index); }

    // Test seam: swap the MIDI output backend so a harness sees every block the
    // bank would deliver. Message-thread only, audio callback detached.
    void installMidiOutputBackend (std::unique_ptr<duskstudio::midi::IMidiOutputBackend> backend)
    {
        midiOut.installBackend (std::move (backend));
    }

    // Open restored track, sync and MCU output ports. Message-thread only;
    // output availability is published atomically to the audio thread.
    void openConfiguredMidiOutputs();

    SessionUndoManager& getUndoManager() noexcept { return undoManager; }

    // MIDI soft takeover (pickup) for continuous absolute bindings - see the
    // member block below. Pushed from the UI at startup and on toggle.
    void setMidiSoftTakeover (bool on) noexcept
    {
        midiSoftTakeover.store (on, std::memory_order_relaxed);
    }
    bool getMidiSoftTakeover() const noexcept
    {
        return midiSoftTakeover.load (std::memory_order_relaxed);
    }

    // Manual recording latency offset (samples), subtracted from a take's
    // committed audio region start. Pushed from the UI at startup and on
    // change. Message-thread only - read in record(), never on the audio
    // thread - so a plain int is sufficient.
    void setRecordingLatencyOffsetSamples (int samples) noexcept
    {
        recordingLatencyOffsetSamples_ = samples;
    }
    int getRecordingLatencyOffsetSamples() const noexcept
    {
        return recordingLatencyOffsetSamples_;
    }

    struct RegionClipboard
    {
        bool        hasContent = false;
        int         sourceTrack = -1;
        AudioRegion region;
    };
    RegionClipboard& getRegionClipboard() noexcept { return regionClipboard; }

    ChannelStrip& getChannelStrip (int idx) noexcept
    {
        jassert (idx >= 0 && idx < (int) strips.size());
        return *strips[(size_t) idx];
    }
    const ChannelStrip& getChannelStrip (int idx) const noexcept
    {
        jassert (idx >= 0 && idx < (int) strips.size());
        return *strips[(size_t) idx];
    }
    // Legacy alias kept so RegionEditActions / ConsoleView compile.
    ChannelStrip&       getStrip (int idx)       noexcept { return getChannelStrip (idx); }
    const ChannelStrip& getStrip (int idx) const noexcept { return getChannelStrip (idx); }

    BusStrip& getBusStrip (int idx) noexcept
    {
        jassert (idx >= 0 && idx < (int) busStrips.size());
        return busStrips[(size_t) idx];
    }
    const BusStrip& getBusStrip (int idx) const noexcept
    {
        jassert (idx >= 0 && idx < (int) busStrips.size());
        return busStrips[(size_t) idx];
    }
    AuxLaneStrip& getAuxLaneStrip (int idx) noexcept
    {
        jassert (idx >= 0 && idx < (int) auxLaneStrips.size());
        return auxLaneStrips[(size_t) idx];
    }
    const AuxLaneStrip& getAuxLaneStrip (int idx) const noexcept
    {
        jassert (idx >= 0 && idx < (int) auxLaneStrips.size());
        return auxLaneStrips[(size_t) idx];
    }

    // A realtime bounce plays with Audition::Ignore, so it prints the
    // track's regions and not a take being auditioned.
    void play (PlaybackEngine::Audition audition = PlaybackEngine::Audition::Honour);

    // Plays one take alone on its track in place of the track's regions,
    // until cleared, heard at once whether stopped or rolling. Bounce and
    // freeze renders never hear it. Naming a take the track does not hold
    // clears the audition instead. Message thread only.
    void setTakeAudition (int trackIndex, TakeId takeId);
    void clearTakeAudition();

    // Brings playback up to date after the regions or takes of `tracks`
    // changed. Stopped, every track's streams are rebuilt. Rolling, the tracks
    // named are rebuilt live and crossfaded in once the message thread is done
    // with the edit, so an edit of several actions is heard whole; the rest
    // pick up gain and mute changes.
    // Does nothing while an offline render runs. Message thread only.
    void refreshPlayback (const TrackSlotMask& tracks);
    // Halts the transport and commits any take without moving the playhead.
    // For stops the user did not ask for as a transport press: session
    // switch, shutdown, bounce, external sync.
    void stop();
    // The Stop control. A rolling transport stops and the playhead goes where
    // the Playhead on Stop setting says; pressed while already stopped, the
    // playhead returns to zero.
    void pressStop();

    // Message-thread transport work the audio thread cannot do itself, run from
    // the UI's timer: the punch post-roll auto-stop, then a playhead a sync
    // chase asked for, then a queued transport action (a MIDI binding, or the
    // chased master starting or stopping). Says what the UI has to follow up.
    struct TransportService
    {
        bool stopped = false;
        bool recordRequested = false;
    };
    TransportService serviceTransportRequests();
    void record();

    // Puts on every channel strip the settings it is to have now. An audio
    // track armed with PRINT in the Recording stage has the ones it records
    // with, and so has one a take is being printed on; everything else the
    // ones it is mixed with, and every track while a render runs. Run by
    // serviceTransportRequests, by Play, Record and Stop, and by a render
    // before it starts. While the transport rolls, a take leaves the strip
    // before the settings it records with come onto it and returns after they
    // have gone. Message thread; does nothing on another one.
    void settleStripSettings() { settleStripSettings (false); }

    // Message thread. Detach + reattach the audio callback so DSP re-prepares
    // (oversampling factor, worker-pool size). Deferred until the transport is
    // next observed stopped while it is rolling so a live take or playback
    // isn't interrupted by the silence gap.
    void restartDspWhenIdle();

    // Message thread. Re-enables device-state persistence after the ALSA
    // startup fallback and immediately persists the user's explicit choice.
    void clearDeviceFallbackHold();

    // One line for the transport bar when the startup open could not use the
    // preferred backend. Empty when it did. Unlike consumeStartupDeviceMessage
    // this is not drained by reading: the bar polls it, and it stands until the
    // user picks a device, because the fallback stands until then too.
    const std::string& backendFallbackNotice() const noexcept
    {
        return backendFallbackNotice_;
    }
    void clearBackendFallbackNotice() noexcept { backendFallbackNotice_.clear(); }

    // One line for the transport bar while macOS keeps the microphone from the
    // app, because the prompt is unanswered or access was refused. Empty once
    // access is granted, and always on other platforms. Message thread.
    const std::string& microphoneNotice() const noexcept { return microphoneNotice_; }

    // Marker jumps clamp to known points - no overshoot past zero or
    // past the last marker. Message-thread only.
    void jumpToPrevMarker();
    void jumpToNextMarker();
    void jumpToZero();
    void jumpToLastRecordPoint();

    void audioDeviceIOCallback (const float* const* inputChannelData,
                                int numInputChannels,
                                float* const* outputChannelData,
                                int numOutputChannels,
                                int numSamples,
                                const device::CallbackContext& context) DUSK_RT_NONBLOCKING override;

    void audioDeviceAboutToStart (device::IODevice* device) override;
    void audioDeviceStopped() override;
    // Fires when the backend can no longer service I/O. A backend may not
    // guarantee a follow-up audioDeviceStopped, so we do the same
    // flush-record-and-stop dance to keep recordings recoverable.
    void audioDeviceError (const std::string& message) override;

    // Prepare without a real AudioIODevice. The self-test detaches the
    // engine and drives audioDeviceIOCallbackWithContext directly with
    // synthetic buffers.
    void prepareForSelfTest (double sampleRate, int blockSize);

    // Offline-render oversampling override. When > 0, the next prepare uses
    // this factor instead of session.oversamplingFactor, so an offline bounce
    // can render the saturating analog stages (console/comp/tube/tape) alias-
    // free at e.g. 4× while realtime monitoring stays at the user's lighter
    // factor. BounceEngine sets it around its render and clears it (0) before
    // the engine is re-prepared for live playback.
    void setRenderOversamplingOverride (int factor) noexcept
        { renderOversamplingOverride.store (std::max (0, factor), std::memory_order_relaxed); }

    // Offline-render latch. While an offline bounce/stem/freeze drives the audio
    // callback on its worker thread, the live MIDI-input path stays open (the
    // input devices are never closed) - so without this, live controller notes
    // arriving during a render would print into the deterministic file. Set true
    // for the full duration of every offline render loop, false otherwise. The
    // message-thread NativeParamDrain also reads it before a VST3 reactivation,
    // so publish/consume it across threads.
    void setOfflineRenderActive (bool active) noexcept;

    // Stem capture for bus groups and aux lanes (the per-track taps live on
    // ChannelStrip::setStemCapture). When set, the audio path accumulates the
    // named unit's processed output - the exact signal it sums into the mix -
    // into the given scratch each block. The caller clears the scratch per
    // block, so a skipped (silent) bus or aux leaves silence. Message thread;
    // atomic because a realtime bounce arms these against the live callback.
    void setBusStemCapture (int bus, float* l, float* r) noexcept
    {
        // R first: the audio thread gates on L, so L's release-store publishes R.
        stemBusCapR[(size_t) bus].store (r, std::memory_order_relaxed);
        stemBusCapL[(size_t) bus].store (l, std::memory_order_release);
    }
    void setAuxStemCapture (int lane, float* l, float* r) noexcept
    {
        stemAuxCapR[(size_t) lane].store (r, std::memory_order_relaxed);
        stemAuxCapL[(size_t) lane].store (l, std::memory_order_release);
    }

    // Realtime bounce: the live callback pushes each armed sink's source
    // block into its ThreadedFileWriter after the mix is complete (post-master,
    // pre-metronome, so the monitoring click never prints). srcL == nullptr
    // means "the master mix bus". leadRemaining samples are dropped from the
    // head on the audio thread (per-kind PDC trim); writing stops at cap so
    // every file ends up exactly cap samples long. The sink array is owned by
    // the caller and must stay alive until disarm + one poll interval after
    // the transport has stopped (the callback may be mid-block at disarm).
    struct RtBounceSink
    {
        dusk::audio::ThreadedFileWriter* writer = nullptr;
        const float* srcL = nullptr;
        const float* srcR = nullptr;
        // Stem taps ACCUMULATE into their scratch, so after consuming a block
        // the callback wipes it for the next one (offline renders clear from
        // their drive loop instead). Null for the master-mix sink.
        float* wipeL = nullptr;
        float* wipeR = nullptr;
        std::int64_t leadRemaining = 0;                 // audio thread only
        std::int64_t cap = 0;
        std::atomic<std::int64_t> written { 0 };
        // Set when the FIFO push fails (disk can't keep up); the bounce
        // worker fails the render instead of reporting dropped samples as
        // written.
        std::atomic<bool> writeFailed { false };
    };
    // A realtime bounce prints the mixer whatever stage is on screen, MASTERING too,
    // where nothing else runs it. The mixer takes on new plug-in and compressor delays
    // only in blocks that do not roll, so the bounce asks for it before it arms its
    // sinks, and arms them once the mixer has rested for a while. Returns the block
    // size its captures have to hold: from here on a re-prepare aborts the bounce.
    int beginRealtimeBounce()
    {
        const std::lock_guard<std::mutex> lock (rtBounceArming);
        rtBounceAborted.store (false, std::memory_order_relaxed);
        rtBounceRestedSamples.store (0, std::memory_order_relaxed);
        rtBounceHoldsMixer.store (true, std::memory_order_release);
        return getCurrentBlockSize();
    }
    // How long the mixer has run without rolling since beginRealtimeBounce().
    std::int64_t realtimeBounceRestedSamples() const noexcept
    {
        return rtBounceRestedSamples.load (std::memory_order_acquire);
    }
    void endRealtimeBounce() noexcept { rtBounceHoldsMixer.store (false, std::memory_order_release); }

    // setTaps points the strips, buses and lanes at the captures the sinks read. False,
    // with nothing armed, when a re-prepare aborted the bounce: a block may be longer
    // than the captures by now.
    template <typename SetTaps>
    [[nodiscard]] bool armRealtimeBounce (RtBounceSink* sinks, int count, SetTaps&& setTaps)
    {
        const std::lock_guard<std::mutex> lock (rtBounceArming);
        if (wasRealtimeBounceAborted()) return false;
        setTaps();
        rtBounceRolled.store (false, std::memory_order_relaxed);
        rtBounceSinks.store (sinks, std::memory_order_relaxed);
        rtBounceSinkCount.store (count, std::memory_order_release);
        return true;
    }
    // True when a re-prepare (device change, buffer-size renegotiation) killed
    // a realtime bounce: the capture scratches are sized as it begins, so a
    // grown block would overrun them - prepare disarms instead and the bounce
    // worker fails the render.
    bool wasRealtimeBounceAborted() const noexcept
    {
        return rtBounceAborted.load (std::memory_order_acquire);
    }
    // True once the armed sinks have a block to print. The strips are told that a
    // render starts (ChannelStrip::startRender) just before it.
    bool hasRealtimeBounceRolled() const noexcept
    {
        return rtBounceRolled.load (std::memory_order_acquire);
    }
    void disarmRealtimeBounce() noexcept
    {
        // Count alone is the gate; the pointer stays set so a callback that
        // read a stale nonzero count never pairs it with a null pointer (the
        // caller keeps the sink array alive past disarm - see above).
        rtBounceSinkCount.store (0, std::memory_order_release);
    }

    // Cross-track Plugin Delay Compensation. Reads each track's reported insert
    // latency (plugin OR hardware, gated by mode; MIDI tracks count 0 because
    // their instrument latency is already absorbed by the MIDI scheduling
    // pre-shift), finds the deepest, and sets every strip's compensation =
    // deepest − own so all tracks line up. Pure atomic loads/stores - no alloc,
    // lock, or I/O - so it runs once per audio block (auto-tracks any latency
    // change: plugin load/unload, HW measure, auto-bypass) and also at prepare.
    // aggregatePdcLatencySamples exposes the deepest track latency for bounce
    // lead-in trimming, with the delay compressor keys add to every strip
    // (keyrouting::extraLatency). The keys' delays (keyrouting::delaysFor) are
    // set here too, from the same pass over the session.
    void recomputePdc() noexcept;
    int  getAggregatePdcLatencySamples() const noexcept
    {
        return aggregatePdcLatencySamples.load (std::memory_order_relaxed);
    }

    // Deepest aux-lane latency the master-stage PDC delays the mix by. Bounce
    // adds it to the lead-in trim: the rendered mix starts this many samples
    // late once the master-stage delays are engaged.
    int getMasterDryPdcTargetSamples() const noexcept
    {
        return masterDryPdcTarget.load (std::memory_order_relaxed);
    }

    // The master tape's constant delay. Anything rendered through the master
    // carries it, so a bounce trims it alongside the other two.
    int getMasterTapeLatencySamples() const noexcept
    {
        return master.getTapeLatencySamples();
    }

    // How far behind the timeline each point a render can capture runs, in
    // samples; a bounce drops that many from the head of what it takes there.
    // A track's output carries its plugin compensation, its oversampler and the
    // strips' compressor stage; a bus adds the buses' compressor stage; an aux
    // return waits for the deepest lane and the buses' stage; the mix adds the
    // master's oversampler, its compressor stage and the tape.
    int getTrackOutputLatencySamples() const noexcept;
    int getBusOutputLatencySamples() const noexcept;
    int getAuxReturnLatencySamples() const noexcept;
    int getMixLatencySamples() const noexcept;

    // Each compressor stage's latency (see CompStageClock): the plug-in's
    // while any compressor of the stage keeps it, 0 otherwise. Any thread; the
    // audio thread decides it at the top of each block, and a prepare, an
    // offline render's start and snapCompStages set it from the session.
    int getStripCompLatencySamples() const noexcept  { return stripCompStage.reportedLatencySamples(); }
    int getBusCompLatencySamples() const noexcept    { return busCompStage.reportedLatencySamples(); }
    int getMasterCompLatencySamples() const noexcept { return masterCompStage.reportedLatencySamples(); }

    // Sets every compressor stage to what the session calls for at the next
    // block, with no fade: a stage whose compressors are all off drops its
    // latency even with the transport rolling. For a session just loaded.
    // Any thread, after the session's compressor switches are stored.
    void snapCompStages() noexcept;

    // Offline-render only - call with the audio callback DETACHED. The
    // in-callback relatch of the master-stage PDC is gated on a stopped
    // transport, which an offline drive never satisfies (it forces Playing
    // before the first driven block), so without this a bounce rendered with
    // wet returns misaligned against the dry mix whenever an aux lane
    // reported latency. Recomputes targets, then latches them directly.
    void applyMasterPdcTargetsNow() noexcept;

    // Test-only. Next callback merges `events` into perInputMidi[inputIdx]
    // AFTER collector drain. Cleared after one block.
    void stageTestMidiInjection (int inputIdx, dusk::MidiBuffer events);

    // Test-only. Staged injections that reached no input: dropped because the
    // previous one was still pending, or consumed against an index the input
    // bank no longer has, as after a hot-plug rebuild renumbers it.
    struct TestMidiInjectionMisses
    {
        std::uint64_t dropped = 0;
        std::uint64_t unrouted = 0;
    };
    TestMidiInjectionMisses getTestMidiInjectionMisses() const noexcept
    {
        return { testInjectDropped.load (std::memory_order_relaxed),
                 testInjectUnrouted.load (std::memory_order_relaxed) };
    }

    struct MidiRoutingTrace
    {
        midi::MidiOutputBank::QueueProgress output;
        std::size_t inputEvents, trackEvents;
        std::int64_t gatedBlocks;
        bool injectionPending;
    };

    // Observe a synchronously pumped block while the hardware callback is detached.
    MidiRoutingTrace midiRoutingTraceForScenario (int input, int track, int output) const noexcept
    {
        const auto count = [] (const auto& buffers, int index)
        {
            const auto slot = static_cast<std::size_t> (index);
            std::size_t events = 0;
            if (slot < buffers.size())
                for (auto it = buffers[slot].begin(); it != buffers[slot].end(); ++it) ++events;
            return events;
        };
        return { midiOut.queueProgressForScenario (output), count (perInputMidi, input),
                 count (perTrackMidi, track), getGatedBlockCount(),
                 testInjectReady.load (std::memory_order_acquire) };
    }

    // Scenario-only, stopped transport. Changes this engine's subscriptions
    // while retaining input indices, virtual keyboard and staged MIDI input.
    bool setHardwareMidiInputsEnabledForScenario (bool enabled)
    {
        const bool previous = midiIn.setHardwareInputsEnabledForTest (enabled);
        if (previous != enabled) refreshMidiInputs();
        return previous;
    }

    // Test-only, message thread; holds the callback out while it runs. Caps
    // the track's routing buffer at `bytes` so a block can overflow it, which
    // the real ceiling only allows with two busy inputs and a dense timeline
    // at once. dusk::kMidiRoutingBlockBytes puts it back.
    void setTrackMidiCapacityForTest (int trackIndex, std::size_t bytes);

    // Bookends around SessionSerializer save/load. publish copies each
    // PluginSlot's description + state into the Track fields; consume
    // restores in reverse.
    //
    // false refreshes safe built-in and multisample controls, retaining opaque
    // third-party state. true gates processing while reading that state; hosted
    // inserts may re-prepare and change latency. The engine remains attached to
    // the device, retaining its own meters, envelopes and delay lines.
    struct PreparedPluginState
    {
        struct Slot
        {
            std::optional<PluginDescriptor> descriptor;
            std::string legacyDescriptionXml;
            std::string stateBase64;
            PluginStateToken token;
            // The live capture failed; stateBase64 is the slot's last-known state.
            bool keptLastKnown = false;
            int owner = -1;
            std::string failure;
        };
        std::array<Slot, Session::kNumTracks> tracks;
        std::array<std::array<Slot, AuxLaneParams::kMaxLanePlugins>, Session::kNumAuxLanes> aux;
        // The slots of native plug-ins, by pluginStateIndex, that keep the state the
        // session holds: a link makes an LV2 plug-in's folder another session's, the
        // state could not be read, or the plug-in refused the changes queued for it.
        struct NativeSlot { std::size_t index = 0; std::string failure; };
        std::vector<NativeSlot> nativeKept;

        bool keepsNative (std::size_t index) const noexcept;
        // Every slot that keeps an earlier state, and why, one per line.
        std::string failures() const;
    };
    // Message thread only; consume the prepared snapshot before yielding to other edits.
    // Preparation changes no Session fields or native sidecar files. A slot whose
    // live capture fails keeps its last-known state, and error lists every such
    // slot, one per line. keepFrom, an earlier failed preparation: the slots it
    // could not capture keep what it fell back on, unread, and do not fail this
    // one. False when a slot failed here; the preparation still comes back, so it
    // can be offered to a later keepFrom. Kept slots stay unsaved in
    // pluginStateBaseline(). lv2StateRoot is the session folder the save will
    // put LV2 state files in, empty when it stages them for a new one.
    bool preparePluginStateForSave (PreparedPluginState&, std::string& error,
                                    const PreparedPluginState* keepFrom = nullptr,
                                    const std::filesystem::path& lv2StateRoot = {});
    // A capture reads the native plug-ins here. False when one could not be read or
    // refused the changes queued for it: it is one of prepared's kept slots then, all
    // of which error lists. The Session has the state of every plug-in that was read.
    bool publishPluginStateForSave (bool capturePluginState = false,
                                     PreparedPluginState* prepared = nullptr,
                                     std::string* error = nullptr,
                                     const std::filesystem::path& lv2StagingRoot = {});
    void setLv2StateSessionDirectory (const std::filesystem::path& sessionRoot);
    void consumePluginStateAfterLoad();
#if DUSKSTUDIO_HAS_NATIVE_AU
    void deferTrackAudioUnit (int trackIndex, std::vector<std::uint8_t> state);
#endif

    struct PluginNormalizationBaseline
    {
        std::uint64_t epoch = 0;
        std::size_t sequence = 0;
        std::size_t bindingSequence = 0;
        std::array<int, Session::kNumTracks> trackOwners {};
    };
    // Message thread; acknowledge only accepted restore identities, presets and bindings.
    PluginNormalizationBaseline capturePluginNormalizationBaseline() const;
    bool normalizePluginBaseline (PluginNormalizationBaseline&, std::string& json);

    // One token per insert slot of every hosting format, keyed like the
    // normalization receipts by the strip that owns it, so a track move leaves
    // them where they were.
    static constexpr std::size_t kPluginStateKinds = 5;
    static constexpr std::size_t kPluginStateSlots = kPluginStateKinds
        * static_cast<std::size_t> (Session::kNumTracks + Session::kNumAuxLanes * AuxLaneParams::kMaxLanePlugins);
    using PluginStateBaseline = PluginStateManifest<kPluginStateSlots>;
    // Message thread. The tokens of the opaque plug-in state the session model
    // took from its latest Save capture or session restore, for the caller to
    // adopt when that Save or load succeeds.
    const PluginStateBaseline& pluginStateBaseline() const noexcept { return pluginStateCapture; }
    // Message thread. A decision may cover edits made since the last Save.
    PluginStateBaseline livePluginStateBaseline() const noexcept
    {
        return { pluginNormalizationEpoch, pluginStateReceipts.size(), livePluginStates(), {} };
    }
    // Acknowledges native restores that the device prepare completed since.
    void normalizePluginStateBaseline (PluginStateBaseline&) const noexcept;
    // Whether any slot's live state has moved from the baseline. Reads only
    // counters, so it is safe with audio running and captures nothing.
    bool pluginStateChangedSince (const PluginStateBaseline&) const noexcept;
    // Message thread: what the native-parameter drain timer does on each tick -
    // MIDI-binding writes, CLAP flushes for idle inserts, LV2 patch reports -
    // run now, so a change still queued for the next tick counts.
    void serviceNativeParamQueues();

    struct PluginLoadFailure
    {
        std::string location;
        std::string pluginName;
        std::string format;
        std::string reason;
        // The plug-in runs with its saved settings; reason says what it lacks.
        bool loaded = false;
    };
    const std::vector<PluginLoadFailure>& getLastPluginLoadFailures() const noexcept
    {
        return lastPluginLoadFailures;
    }
    using PluginRestoreAlertSink =
        std::function<void (std::vector<PluginLoadFailure>)>;
    void setPluginRestoreAlertSink (PluginRestoreAlertSink sink) noexcept
    {
        onPluginRestoreAlert_ = std::move (sink);
    }

    // releaseResources on every loaded plugin. Diva's terminate()
    // attempts host callbacks; doing them on an already-inactive plugin
    // is safe, doing them while it believes it's rendering aborts with
    // __cxa_pure_virtual. Caller MUST have removed the audio callback.
    void releaseAllPluginResources();

    // Process-shutdown only. Drops ownership of every plugin instance
    // without destructing. See PluginSlot::leakInstanceForShutdown.
    void leakAllPluginInstancesForShutdown();

    void publishTransportStateForSave();
    void consumeTransportStateAfterLoad();

    double getCurrentSampleRate() const noexcept { return currentSampleRate.load (std::memory_order_relaxed); }
    int    getCurrentBlockSize() const noexcept  { return currentBlockSize.load  (std::memory_order_relaxed); }

    // The rate the audio device last started at, 0 until one has. Unlike
    // getCurrentSampleRate it is not cleared when the device stops, so a save
    // made with the callback detached, as the quit prompt's Save is, still
    // knows the rate the session's audio was made at. An offline render's own
    // rate never lands here.
    double getLastDeviceSampleRate() const noexcept { return lastDeviceSampleRate.load (std::memory_order_relaxed); }
    // Stands in for a device last opened at another rate; the next open writes over it.
    void setLastDeviceSampleRateForScenario (double rate) noexcept { lastDeviceSampleRate.store (rate, std::memory_order_relaxed); }

    // Message thread only: it reads the session's saved rate.
    double getTimelineSampleRate() const noexcept
    {
        return timelineSampleRate (getCurrentSampleRate(), getLastDeviceSampleRate(), session.sessionSampleRate);
    }

    // Message thread. Builds the playing and takes files of every MIDI track as
    // the session stands and queues them for its midi/tracks folder, where
    // each is written only when it differs from the newest of its kind. Take
    // files still waiting go first, unless processing is held out.
    void queueMidiTrackFiles();
    // Message thread. Queues the take files still waiting, even with
    // processing held out, and returns once every MIDI recovery file queued so
    // far is written or has failed. True means no take is still recording
    // into the requested source folders, so they can be copied while stopped.
    // A checkpoint that could not be written does not count against them.
    bool flushMidiRecoveryFiles (const std::filesystem::path& copiedFolder = {},
                                 const std::filesystem::path& copiedJournalFolder = {});
    // Message thread. See midirecovery::Journal::release.
    void releaseMidiJournalFolder (const std::filesystem::path& folder) noexcept
    {
        midiRecoveryJournal.release (folder);
    }
    // Shows a MIDI recovery file that could not be written: called on the
    // message thread with the first failure of each report. The disk workers
    // report a file once, and a checkpoint again only when it fails another
    // way. Any thread; empty to stop.
    using MidiRecoveryFailureSink =
        std::function<void (int trackNumber, const std::filesystem::path& path, std::error_code error)>;
    void setMidiRecoveryFailureSink (MidiRecoveryFailureSink sink);

    // Engine-side xrun: callback wall-clock exceeded the buffer's
    // audio time. Distinct from getBackendXRunCount.
    int    getXRunCount() const noexcept         { return xrunCount.load         (std::memory_order_relaxed); }

    // One engine-side overrun. The callback scores its own when its wall clock
    // ran past the block's audio time; the scenario suite uses it to put a
    // known count behind the status bar's dropout readout.
    void   noteEngineXRun() noexcept             { xrunCount.fetch_add (1, std::memory_order_relaxed); }

    // 0..1 fraction of buffer wall-clock consumed by the callback,
    // one-pole-LPF smoothed. xruns imminent above ~0.85.
    float  getCpuUsage() const noexcept          { return cpuUsage.load          (std::memory_order_relaxed); }

    // Backend xruns (e.g. ALSA snd_pcm_recover EPIPE). 0 if no device.
    int    getBackendXRunCount() const noexcept;

    // Zero both xrun readouts (status-bar double-click). The backend
    // counter is device-owned and can't be cleared, so it's offset
    // against a baseline instead. The realtime count below goes with them.
    // Message thread.
    void   resetXRunCounts() noexcept;

    // Linux: how often since resetXRunCounts() a thread computed past the
    // realtime CPU-time warning without blocking and was moved to normal
    // priority (RealtimeKit.h), warnings that found no realtime thread to move
    // included. 0 elsewhere. Any thread; one atomic load per counter.
    int    getRealtimeDemotionCount() const noexcept;

    // How many blocks since resetXRunCounts() a plug-in hung in its processing
    // held up: those that waited over 2 s for a Multicore DSP lane, and those
    // the diagnostics found still running on the audio thread 2 s after they
    // first saw them. Any thread.
    int    getStallCount() const noexcept;
    // Test-only: one lane stall, counted where the pool counts its own.
    void   noteDspLaneStallForTest() noexcept    { workerPool.noteJoinStallForTest(); }
    // Test-only, with processing suspended: true stands a callback in flight
    // that has not returned, false takes it away again. Message thread.
    void   holdCallbackInFlightForTest (bool held) noexcept
    {
        callbacksInFlight.fetch_add (held ? 1 : -1, std::memory_order_seq_cst);
        if (held) callbacksEntered.fetch_add (1, std::memory_order_relaxed);
    }
    // Test-only: how long the diagnostics watch a callback in flight before
    // they count it as stuck. Message thread.
    void   setStuckCallbackLimitForTest (int ms) noexcept { stuckWatch.limitMs = ms; }
    static constexpr int kStuckCallbackLimitMs = 2000;
    // Test-only: one tick of the engine's once-a-second diagnostics, which
    // print a stderr line for each counter that rose since the last tick.
    // Message thread.
    void   drainCallbackDiagnosticsForTest()      { drainCallbackDiagnostics(); }

    // Per-section callback timing (see PerfSections below). Capture is
    // normally enabled by DUSKSTUDIO_PERF=1 + a 2 s reporter timer; the
    // headless session-perf harness enables it directly and prints once
    // at the end of its run.
    void setPerfCaptureEnabled (bool b) noexcept { perf.enabled.store (b, std::memory_order_relaxed); }
    void printPerfTable();

    // False = PipeWire opened the per-device ALSA name with 0 output
    // channels and the user gets silent output with no error.
    bool   hasUsableOutputs() const noexcept { return usableOutputs.load (std::memory_order_relaxed); }

    // Forces a transport-LED edge without waiting for the next 30 Hz
    // tick. nullptr during selftest static-init.
    class McuController* getMcuController() noexcept { return mcuController.get(); }

    // UI sink invoked when the active audio device disappears
    // unexpectedly (hot-unplug, OS audio service restart). Sink runs
    // on the message thread - engine marshals via callAsync from the
    // ChangeListener path. UI typically surfaces a non-blocking
    // EmbeddedModal banner with a route to Audio Settings.
    //
    // Set at startup (MainComponent), nullable. Message-thread-only;
    // engine never invokes from the audio thread.
    using DeviceLostAlertSink = std::function<void (std::string)>;
    void setDeviceLostAlertSink (DeviceLostAlertSink sink) noexcept
    {
        onDeviceLostAlert_ = std::move (sink);
    }

    // UI sink invoked, on the message thread, after the engine followed the
    // audio device to a sample rate something outside the app moved it to (a
    // PipeWire graph forced to another rate). The message says what changed;
    // the transport has already stopped. Set at startup (MainComponent),
    // nullable.
    void setDeviceRateChangedSink (DeviceLostAlertSink sink) noexcept
    {
        onDeviceRateChanged_ = std::move (sink);
    }

    // One-shot startup device-open outcome. Empty = the saved device opened.
    // Non-empty when the saved device was busy and we fell back (or couldn't).
    // The UI reads it ONCE after construction - the alert sinks above are still
    // null while AudioEngine itself is being constructed, so the startup result
    // can't go through them.
    juce::String consumeStartupDeviceMessage()
    {
        auto m = startupDeviceMessage_;
        startupDeviceMessage_.clear();
        return m;
    }

    // Fired when record() refuses to start (no track armed, or no audio
    // device open) so the UI can show an in-window alert instead of the
    // failure only reaching stderr. Set at startup (MainComponent), nullable.
    // Message-thread-only - record() is never called from the audio thread.
    using RecordBlockedSink = std::function<void (juce::String)>;
    void setRecordBlockedSink (RecordBlockedSink sink) noexcept
    {
        onRecordBlocked_ = std::move (sink);
    }

    // Fires on the message thread when the device manager's device list /
    // current device changes. We use it to detect hot-unplug (current device
    // became nullptr while we had one). Message-thread-only.
    void onDeviceManagerChanged();

private:
    Session& session;
    device::DeviceManager deviceManager;

    // Last freezeTrack failure reason, surfaced via getLastFreezeError().
    // Message-thread-only.
    std::string lastFreezeError;

    Transport       transport;
    dusk::AtomicTransportPosition hostedTransport;
    std::unique_ptr<DuskStudioPlayHead> playHead;
    // The transport all inserts see for the current block. The audio thread
    // rewrites it before the strip pass, and the strips (worker lanes included)
    // read it only inside that pass.
    dusk::TransportPosition blockTransport;
    // Caller holds a SnapshotReadScope for the tempo-map read.
    dusk::TransportPosition captureHostedTransport (Transport::State state, std::int64_t samples,
                                                    bool loopEnabled, std::int64_t loopStart,
                                                    std::int64_t loopEnd) const noexcept;
    void seedStoppedHostedTransport() noexcept;
    RecordManager   recordManager   { session };
    std::unique_ptr<sfz::LibraryService> sfzLibrary;
    std::atomic<unsigned> assetRenderHolds { 0 };
    std::atomic<bool> renderClaimed { false };
    void discardTransportRequests() noexcept;
    std::mutex assetPauseMutex;
    void updateAssetWorkPause() noexcept;
    // takeStarting: Record is about to open its files, with the audio thread
    // out, so every armed track with PRINT on takes its recording settings at
    // once, in any stage, and its strip starts on them.
    void settleStripSettings (bool takeStarting);
    const std::thread::id ownerThread = std::this_thread::get_id();
    // Restarting DSP must not re-enter the device manager's callback iteration.
    std::atomic<unsigned> deviceLifecycleDepth { 0 };
    std::atomic<std::int64_t> pendingDeviceStopSample { -1 };
    void requestDeviceStopFinalization();
    void finishPendingDeviceStop();
#if DUSKSTUDIO_HAS_MULTISAMPLE
    struct MultisampleLoadState;
    std::unique_ptr<MultisampleLoadState> multisampleLoads;
#endif

    std::vector<PluginLoadFailure> lastPluginLoadFailures;
    void collectDeferredNativeRestoreFailures();
    enum class NativePluginFormat { Clap, Lv2, Vst3, Au, Builtin };
    struct PluginNormalization
    {
        int owner = -1;
        NativePluginFormat format = NativePluginFormat::Clap;
        std::uint64_t generation = 0;
        std::string oldLocation, oldPluginId, location, pluginId, state;
        std::string restoredBuiltinState {};
        std::vector<int> knobIndices {};
    };
    static constexpr std::size_t kMaxPluginNormalizations =
        (Session::kNumTracks + Session::kNumAuxLanes * AuxLaneParams::kMaxLanePlugins) * 4;
    std::uint64_t pluginNormalizationEpoch = 1;
    std::vector<PluginNormalization> pluginNormalizations;
    std::vector<std::pair<MidiBinding, MidiBinding>> midiBindingNormalizations;
    int pluginNormalizationTrackOwner (int track) const noexcept;
    static int pluginNormalizationAuxOwner (int lane, int slot) noexcept;
    template <typename Visitor>
    bool visitNativePluginOwner (int owner, NativePluginFormat, Visitor&&);
    void normalizeAcceptedNativePluginIdentity (int owner, NativePluginFormat);
    void acceptBuiltinRestore (int trackOrLane, int auxSlot, const std::vector<std::uint8_t>& state,
                               bool deferred);
    enum class PluginStateKind { Hosted, Clap, Lv2, Vst3, Au };
    using PluginStateTokens = std::array<PluginStateToken, kPluginStateSlots>;
    static std::size_t pluginStateIndex (int owner, PluginStateKind) noexcept;
    PluginStateToken livePluginState (int owner, PluginStateKind) const noexcept;
    PluginStateTokens livePluginStates() const noexcept;
    void notePluginStateRestored (const PluginStateTokens& beforePrepare, int owner, PluginStateKind);
    PluginStateBaseline pluginStateCapture;
    std::vector<PluginStateReceipt> pluginStateReceipts;
    PlaybackEngine  playbackEngine  { session };
    PlaybackReadObserver playbackReadObserver = nullptr;
    void* playbackReadContext = nullptr;
    PluginManager   pluginManager;
    SessionUndoManager undoManager { [this] (const SessionUndoManager::Actions& actions, bool redo)
    {
        return canReplayTransaction (*this, actions.data(), actions.size(), redo);
    } };
    RegionClipboard   regionClipboard;

    MasteringPlayer  masteringPlayer;
    MasteringChain   masteringChain;
    std::atomic<bool> masteringMonoMonitor { false };
    dusk::audio::SmoothedValue<float> masteringMonoMix;
    MasteringPlayer::BlockInfo previousPhaseBlock;
    std::int64_t phaseGatedBlockCount = 0;
    bool phaseContinuityValid = false;
    bool masteringWasProcessing = false;
    Metronome        metronome;

    AtomicSnapshot<TempoMap> rtTempoMap;

    PitchDetector    pitchDetector;
    MidiSyncReceiver       midiSyncReceiver;
    MidiTimeCodeReceiver   midiTimeCodeReceiver;
    std::unique_ptr<class McuReceiver>   mcuReceiver;
    std::unique_ptr<class McuController> mcuController;

    MidiClockEmitter     midiClockEmitter;
    MidiTimeCodeEmitter  midiTimeCodeEmitter;
    // Clock + MTC multiplex onto this one dusk buffer each block (Clock bytes
    // first, MTC appended); the out-bank's queueRt converts + timestamps it.
    // Pre-reserved so the emitters never allocate on the audio thread.
    dusk::MidiBuffer midiClockOutScratch;
    int              lastSyncOutputIdx = -1;

    // Monotonic sample clock the sync receiver timestamps clock ticks
    // against. Reset when syncSourceInputIdx changes so old interval
    // history doesn't poison the new source's BPM. Can't use
    // transport.getPlayhead - it jumps on loop wrap and scrub.
    std::int64_t midiSyncSampleClock = 0;
    int         lastSyncSourceIdx   = -1;
    // Rolling-edge detector - act on the transition, not the steady
    // state, so a long Start signal doesn't restart every block.
    bool        lastExtRolling      = false;
    // MTC chase state.
    //  lastChaseEnabled: on false->true while master is rolling, force
    //                    a re-lock by clearing lastMtcRolling.
    //  mtcDriftWindowFrames: counts consecutive MTC FRAMES (not audio
    //                    blocks) over tolerance; lastSeenMtcFrames
    //                    gates the increment so it only ticks when
    //                    MTC actually advances.
    bool        lastMtcRolling      = false;
    bool        lastChaseEnabled    = false;
    int         mtcDriftWindowFrames = 0;
    std::int64_t lastSeenMtcFrames    = -1;
    // The drift re-locate the chase asked for: where the master was at sync
    // clock `clock`. It lands that far on, wherever the master has rolled to by
    // then. `retired` is an earlier target a second jump replaced, refused until
    // the message thread swaps it out. Any commit, Stop, or turning chase off
    // clears them.
    struct ChaseLocate
    {
        std::int64_t  target  = -1;
        std::int64_t  retired = -1;
        std::int64_t  clock   = 0;
        std::uint32_t serial  = 0;
    };
    ChaseLocate chaseLocate;
    void requestChaseLocateRt (std::int64_t masterSamples) noexcept;
    // Message thread, audio callbacks suspended and drained: the pending playhead,
    // or where a pending chase re-locate would land now.
    std::int64_t pendingPlayheadWhileSuspended() const noexcept;
    // Recording is the workflow start state. Saved sessions overwrite
    // via session.uiStage on load.
    std::atomic<Stage> stage { Stage::Recording };

    // Deepest per-track insert latency in the session (samples). Set by
    // recomputePdc; read by BounceEngine to trim the render's lead-in.
    std::atomic<int> aggregatePdcLatencySamples { 0 };

    // MIDI soft takeover (pickup). Per-machine preference pushed from the UI
    // via setMidiSoftTakeover. Latch + last-incoming state lives on the audio
    // thread only, keyed by the binding's index in the live snapshot; a
    // snapshot republish (any bindings edit) re-arms every pickup.
    std::atomic<bool> midiSoftTakeover { false };
    static constexpr int kMaxPickupBindings = 512;
    const void* pickupSnapshotKey = nullptr;
    std::uint64_t pickupGeneration = 0;
    std::array<std::uint8_t, kMaxPickupBindings> pickupLatched {};
    std::array<float,       kMaxPickupBindings> pickupPrevIn {};
    // Which bindings with a source bank have their button down, keyed the same
    // way. A press counts in each bank on its own, a release in all of them.
    std::array<std::uint8_t, kMaxPickupBindings> bankedButtonDown {};

    // Master-stage PDC for aux-lane plugin latency. A latent send effect
    // (linear-phase EQ, lookahead comp on a return) delays only the WET
    // path, flamming it against the dry mix. Compensation: once tracks and
    // buses have summed into the mix, the dry mix waits for the deepest
    // lane (masterDryPdc*) and each lane return waits for (deepest - own)
    // plus the bus alignment (auxReturnPdc*), so wet and dry land together.
    // Targets are written by recomputePdc; the audio thread relatches ONLY
    // while the transport is stopped - the master path is rarely silent, and a
    // mid-roll retarget would click. Zero targets skip the delay processing
    // entirely.
    using MasterPdcDelay = dusk::audio::IntDelayLine;
    MasterPdcDelay masterDryPdcL;
    MasterPdcDelay masterDryPdcR;
    std::array<MasterPdcDelay, Session::kNumAuxLanes> auxReturnPdcL;
    std::array<MasterPdcDelay, Session::kNumAuxLanes> auxReturnPdcR;
    std::atomic<int> masterDryPdcTarget { 0 };
    std::array<std::atomic<int>, Session::kNumAuxLanes> auxReturnPdcTarget {};
    int masterDryPdcApplied = 0;                                   // audio thread only
    std::array<int, Session::kNumAuxLanes> auxReturnPdcApplied {}; // audio thread only

    // The compressor stages, one clock each, run on the audio thread before
    // the strips fan out to the worker lanes, which read the strips' block
    // through the pool's dispatch. While the buses' stage holds its latency,
    // the paths that pass the buses by (the direct tracks, summed, and each
    // aux return) carry it too, as every bus does.
    CompStageClock stripCompStage;
    CompStageClock busCompStage;
    CompStageClock masterCompStage;
    CompStageAlign directBusAlign;
    std::array<CompStageAlign, Session::kNumAuxLanes> auxBusAlign;
    // Samples an aux return's bus alignment may still sound after its input
    // fell silent; the lane does not sleep before. Audio thread.
    std::array<int, Session::kNumAuxLanes> auxBusAlignHeld {};
    std::atomic<std::uint32_t> compStageSnapRequests { 0 };
    std::uint32_t compStageSnapsSeen = 0;                          // audio thread only
    // Bumped by every callback the mixer did not run (suspended, oversized):
    // what the stages' delays held must not replay across that gap, and their
    // compressors go on from where they were.
    std::atomic<std::uint32_t> compStagePauseRequests { 0 };
    std::uint32_t compStagePausesSeen = 0;                         // audio thread only
    void snapCompStagesFromSession() noexcept;
    void advanceCompStages (bool transportStopped, int numSamples) noexcept;

    // Render-time oversampling override (0 = use session factor). See
    // setRenderOversamplingOverride.
    std::atomic<int> renderOversamplingOverride { 0 };
    std::function<void (bool)> audioRegistrationObserver;

    // True only while an offline render drives the callback. See
    // setOfflineRenderActive.
    std::atomic<bool> offlineRenderActive { false };

    // What the native inserts were last told about the callback driving them
    // (see CallbackContext::offlineRender). Audio thread; the device thread and
    // the render thread take turns, never overlap.
    std::atomic<bool> nativeInsertsOffline { false };
    std::atomic<const std::atomic<bool>*> nativeInsertsRenderCancelled { nullptr };
    void setNativeInsertsOfflineRender (bool offline, const std::atomic<bool>* renderCancelled) noexcept;

    // Stem-capture destinations for bus groups / aux lanes (see
    // setBusStemCapture / setAuxStemCapture). nullptr when no stems bounce
    // is running.
    std::array<std::atomic<float*>, Session::kNumBuses>    stemBusCapL {};
    std::array<std::atomic<float*>, Session::kNumBuses>    stemBusCapR {};
    std::array<std::atomic<float*>, Session::kNumAuxLanes> stemAuxCapL {};
    std::array<std::atomic<float*>, Session::kNumAuxLanes> stemAuxCapR {};

    // Realtime-bounce sink array (see armRealtimeBounce). Count is the
    // publish gate: the callback reads it acquire and touches the sinks only
    // when nonzero.
    std::atomic<AudioEngine::RtBounceSink*> rtBounceSinks { nullptr };
    std::atomic<int> rtBounceSinkCount { 0 };
    // Makes a re-prepare one step beside the bounce thread's begin and arm. The audio
    // thread never takes it.
    std::mutex rtBounceArming;
    std::atomic<bool> rtBounceHoldsMixer { false };
    std::atomic<std::int64_t> rtBounceRestedSamples { 0 };
    std::atomic<bool> rtBounceAborted { false };
    std::atomic<bool> rtBounceRolled { false };

    std::array<ChannelStrip, Session::kNumTracks> stripStorage;
    // The strip each track slot runs, by slot. The strips stay where they are
    // in memory, so a slot can be handed another strip, with the plug-in it
    // hosts, without anything being rebuilt (moveTracks).
    std::array<ChannelStrip*, Session::kNumTracks> strips = [this]
    {
        std::array<ChannelStrip*, Session::kNumTracks> bySlot {};
        for (size_t i = 0; i < bySlot.size(); ++i) bySlot[i] = &stripStorage[i];
        return bySlot;
    }();
    std::array<BusStrip,  Session::kNumBuses> busStrips;
    std::array<AuxLaneStrip, Session::kNumAuxLanes> auxLaneStrips;
    MasterBus master;

    std::vector<float> mixL, mixR;
    std::array<std::vector<float>, Session::kNumBuses> busL, busR;
    std::array<std::vector<float>, Session::kNumAuxLanes> auxLaneL, auxLaneR;

    // Aux tail-aware skip: consecutive samples each plugin lane's wet
    // output has been silent. Past kAuxTailSilenceSeconds the lane
    // sleeps until its input returns. Audio thread only.
    static constexpr double kAuxTailSilenceSeconds = 2.0;
    std::array<std::int64_t, Session::kNumAuxLanes> auxSilentRunSamples {};
    // Per-track disk-playback buffers. One per track (not a single shared
    // scratch) so the per-block work can run as two passes - a serial PREP
    // pass that resolves each track's source + MIDI, then a DSP pass that
    // processes the strips - without a later track's prep clobbering an
    // earlier track's not-yet-processed source. (Prerequisite for running the
    // DSP pass across cores.)
    std::array<std::vector<float>, Session::kNumTracks> playbackScratch;
    std::array<std::vector<float>, Session::kNumTracks> playbackScratchR;
    // The takes the strip printed, which play on its tape return.
    std::array<std::vector<float>, Session::kNumTracks> tapeScratch;
    std::array<std::vector<float>, Session::kNumTracks> tapeScratchR;
    // One track's whole read, both routes together, for playbackReadObserver.
    std::vector<float> observedReadL, observedReadR;
    OwnTakeWindow ownTakeWindow;
    // How much of its live input a rolling track adds to the take its strip
    // plays. The strip passes either way, so IN needs its own ramp here.
    std::array<dusk::audio::SmoothedValue<float>, Session::kNumTracks> liveInputGain;
    // Fed to strips with a generator-style insert when the track has no
    // audio source - lets the insert emit even without input or playback.
    std::vector<float> silentInputScratch;

    // Per-track DSP inputs resolved by the PREP pass and consumed by the DSP
    // pass. Pointers reference the persistent per-track buffers above (disk),
    // the device input block (live), or silentInputScratch - all valid for the
    // whole callback.
    struct TrackDspJob
    {
        const float* monoIn      = nullptr;
        const float* monoInR     = nullptr;
        const float* deviceInput = nullptr;   // raw input for the recorder
        const float* deviceInputR = nullptr;
        bool         isMidi      = false;
        bool         passes      = false;
        bool         armed       = false;
        bool         stereoInput = false;
        bool         frozen      = false;   // play pre-rendered WAV, skip plugin + EQ/comp
        // ChannelStrip::mayRunHardwareInsert: the send writes a SHARED device
        // output, so the strip is excluded from parallel lanes and summed on
        // the audio thread, through the crossfade out of the insert too.
        bool         hardwareInsert = false;
        bool         takeCutShort = false;  // PlaybackEngine::BlockRead::cutShort, of a read the strip plays
    };
    std::array<TrackDspJob, Session::kNumTracks> trackJobs;

    // Parallel strip DSP
    // The DSP pass over the 24 strips fans out across worker threads when the
    // pool runs (Multicore DSP; DUSKSTUDIO_AUDIO_WORKERS overrides the count)
    // and two or more strips have work. Each lane that runs accumulates its
    // strip subset into its OWN buffer set so the workers never write a shared
    // buffer; a serial reduce then sums those lane sets into mixL/busL/auxLaneL.
    // Metering + recording stay on a serial tail pass (audio thread), so
    // worker threads only ever run pure DSP.
    static constexpr int kMaxDspLanes = 16;
    struct AccumSet
    {
        std::vector<float> mixL, mixR;
        std::array<std::vector<float>, Session::kNumBuses>    busL, busR;
        std::array<std::vector<float>, Session::kNumAuxLanes> auxL, auxR;
    };
    std::array<AccumSet, kMaxDspLanes> laneAccum;
    AudioWorkerPool workerPool;
    // Target worker count (message-thread-owned). Reconciled into workerPool at
    // each prepare; DUSKSTUDIO_AUDIO_WORKERS overrides it there.
    int  desiredWorkers = 0;
    // The pool is started exactly once (first prepare) and thereafter only
    // reconfigured via applyDesiredWorkers with the callback detached. Device
    // re-opens (buffer/rate change) must not stop+start it - start/stop mutate
    // worker state that a live runBlock reads lock-free. (In-flight LANES are
    // separately handled: prepare/stopped quiesce the pool first.)
    bool workerPoolStarted = false;
    int  currentBlockSamples = 0;        // stashed for the worker lane job

    std::atomic<bool>          poolDispatchForced { false };
    std::atomic<std::uint64_t> poolDispatches { 0 };
    std::atomic<int>           lastPoolLanes { 0 };

    // The block's compressor keys (keyrouting::Routing): which strip keys
    // which, and the groups strips run in so a key is taken in the block it
    // keys. The audio thread resolves it from the session at the top of the
    // strip pass and wires the strips to it, after routeReturnMutes has decided
    // which buses and aux returns are in the mix.
    void routeReturnMutes (std::int64_t blockStart, bool anyBusSolo) noexcept;
    void resolveBlockKeys() noexcept;
    std::array<bool, Session::kNumBuses> busPasses {};
    std::array<bool, Session::kNumAuxLanes> auxPasses {};
    keyrouting::Routing blockKeys;

    // The block's lane plan. The audio thread writes it before runBlock, whose
    // dispatch publishes it to the lanes. planStripLanes shares out the key
    // groups (keyrouting::planLanes) that ChannelStrip::willRunChain says will
    // run a chain, those with a hardware insert left out (they run on the
    // audio thread whichever path the block takes), and returns the lanes to
    // run them on: one group each, up to every lane the pool holds.
    int planStripLanes (int numSamples, bool fixed) noexcept;
    bool fixedLanes   = false;    // every lane runs its dspLaneFirstTrack range
    int  plannedLanes = 0;        // the lanes running, the audio thread's included
    keyrouting::LanePlan lanePlan;
    std::array<bool, Session::kNumTracks> stripHardware {};
    std::array<bool, Session::kNumTracks> stripBusy {};
    // The strips' compressor plug-in latency, the unit of the keys' delays;
    // set at prepare, read wherever delay compensation is computed.
    std::atomic<int> stripKeyLatency { 0 };
    // What a bus keyed from a strip that published no key reads: silence.
    std::vector<float> keySilence;

    // Env DUSKSTUDIO_AUDIO_WORKERS (CI / power users) overrides desiredWorkers.
    int  resolveTargetWorkers() const noexcept;

    // Message thread, callback detached or offline. Stop+start the pool so it
    // runs exactly `target` workers (clamped to the host cap); no-op if already
    // there. NEVER call while the audio callback is attached.
    void reconcileWorkerPool (int target);

    // Adds a track's live input to outL / outR (null on a mono track) at its IN
    // gain. With takeGain, how loud its take plays there, the input also comes
    // up to full where the take goes silent. Audio thread.
    void addLiveInput (int track, const float* inL, const float* inR, float* outL, float* outR,
                       const float* takeGain, int numSamples) noexcept;
    void accumulateStrip (int t, float* mL, float* mR,
                          const std::array<float*, ChannelStrip::kNumBuses>& bL,
                          const std::array<float*, ChannelStrip::kNumBuses>& bR,
                          const std::array<float*, ChannelStripParams::kNumAuxSends>& aL,
                          const std::array<float*, ChannelStripParams::kNumAuxSends>& aR,
                          int numSamples) noexcept;
    void processStripLane (int lane) noexcept DUSK_RT_NONBLOCKING;   // one worker lane
    void reduceLaneAccum (int numSamples) noexcept;       // sum lanes -> mix

    // The MIDI device seam. midiIn owns the per-input collector bank and
    // receives the backend's input callback; midiOut owns the output-port bank +
    // RT out-queue + pump thread. The audio thread only calls midiIn.drainBlock /
    // midiOut.queueRt (both take dusk::MidiBuffer). The detach-rebuild-reattach
    // fence around a hot-plug is orchestrated by rebuildMidiBanks below.
    duskstudio::midi::MidiInputClient  midiIn;
    duskstudio::midi::MidiOutputBank   midiOut;

    // Per-input drained block. midiIn.drainBlock fills each every block
    // (destructive per collector). Sized to midiIn.getNumInputs() and
    // reserveBytes'd off the RT path in rebuildMidiBanks so the drain and the
    // test-inject merge never allocate on the audio thread.
    std::vector<dusk::MidiBuffer> perInputMidi;
    std::vector<MidiButtonEdges> midiButtonEdges;
    std::vector<std::array<int, 16>> controllerBanks;
    dusk::MidiBuffer controllerPassthrough;
    bool hasControllerBindings = false;
    // Per-track routing buffer feeding native MIDI consumers and the recorder.
    std::array<dusk::MidiBuffer, Session::kNumTracks> perTrackMidi;
    // The timeline scheduler's controller chase, audio thread only.
    midischedule::ControllerChase midiControllerChase;
    // JUCE-only scratch passed through the existing instrument-hosting API.
    std::array<juce::MidiBuffer, Session::kNumTracks> perTrackMidiScratch;
    // Timestamp-sorted raw live input accepted by pullInput for the armed MIDI
    // recorder. Separate from routing so generated flush/chase events can never
    // become performance data; one buffer is enough because tracks are captured
    // serially within the callback.
    dusk::MidiBuffer liveRecordMidiScratch;
    // Dusk MIDI is copied into this before midiOut.queueRt. Pre-reserved.
    dusk::MidiBuffer midiOutTrackScratch;
    // A track's block with live notes its instrument does not get, for its
    // output port. Pre-reserved.
    dusk::MidiBuffer midiOutMergeScratch;
    midi::MidiSortScratch midiOutSortScratch;

    // SPSC handoff. Producer must not touch testInjectMidi while
    // testInjectReady==true. Single relaxed load + branch per block in
    // production. Staged in the native MIDI buffer and merged into the matching
    // perInputMidi slot on the audio thread.
    dusk::MidiBuffer  testInjectMidi;
    std::atomic<int>  testInjectInputIdx { -1 };
    std::atomic<bool> testInjectReady    { false };
    std::atomic<std::uint64_t> testInjectDropped  { 0 };
    std::atomic<std::uint64_t> testInjectUnrouted { 0 };

    // The piano roll keyboard's notes. The queue's producer is the message
    // thread and its consumer the callback, which drains it once per processed
    // block into auditionBlock and merges each track's share at sample 0. The
    // gates are the callback's, except that a track move renumbers them, and
    // what is still queued, with the callback suspended.
    midi::AuditionQueue auditionQueue;
    std::array<midi::AuditionEvent, midi::AuditionQueue::kCapacity> auditionBlock {};
    int auditionBlockCount = 0;
    std::array<midi::AuditionGate, Session::kNumTracks> auditionGates {};
    std::atomic<std::uint64_t> auditionDelivered { 0 };
    // Blocks that drained the queue (the callback's alone to write), and how
    // many had when the last note-on was taken (message thread).
    std::atomic<std::uint64_t> auditionDrains { 0 };
    std::uint64_t auditionOnAtDrain = std::numeric_limits<std::uint64_t>::max();

    // The live MIDI each track took last block, on its instrument and on its
    // output port, which hears all the instrument does. A block whose port
    // route narrows (midi::liveRouteNarrows) resets both, since the note-off
    // for a key held through the change never reaches them. Audio thread,
    // except that a track move remaps it with the callback suspended.
    struct LiveMidiRoutes
    {
        midi::LiveMidiRoute instrument;
        midi::LiveMidiRoute port;
    };
    std::array<LiveMidiRoutes, Session::kNumTracks> lastLiveMidiRoute {};

    // What live input holds on each track's instrument, to end there and
    // nowhere else when only the instrument stops taking it. Same threading as
    // lastLiveMidiRoute.
    struct LiveMidiHeld
    {
        midischedule::NoteCount    notes;
        midischedule::HeldControls controls;
    };
    std::array<LiveMidiHeld, Session::kNumTracks> liveMidiHeld {};

    // Whether a track's instrument has had any MIDI since the last full reset,
    // the one Stop sends, put it at rest. Same threading as lastLiveMidiRoute.
    std::array<bool, Session::kNumTracks> instrumentPlayed {};

    // Set when a track's MIDI block lost events and went out as a bare reset
    // instead: the next block resets again and chases the timeline's held
    // notes back in. Same threading as lastLiveMidiRoute.
    std::array<bool, Session::kNumTracks> midiChaseAfterDrop {};

    // Where each MIDI track's last timeline window ended, in samples past the
    // next block's start, so the next window carries on from there when the
    // instrument's latency moves; -1 after a block that scheduled none. Audio
    // thread, except that a track move remaps it with the callback suspended.
    std::array<int, Session::kNumTracks> midiScheduledAhead {};

    // The same window's end on the timeline the instrument heard, after any
    // loop wraps - the loop end itself when it ran right up to a seam. A next
    // window that starts there continues it, so a seam the loop reports at its
    // head was already crossed; one that starts anywhere else follows a jump,
    // and resets and chases at its head. Read only while midiScheduledAhead is
    // not -1; same threading.
    std::array<std::int64_t, Session::kNumTracks> midiScheduledUpTo {};

    // Whether that window ended where the recording replaces the track's own
    // notes, which ended there: the next stretch the timeline plays chases what
    // it holds back in. Same threading as midiScheduledAhead.
    std::array<bool, Session::kNumTracks> midiTimelineSilenced {};

    // The notes each track's timeline started on its instrument and has not
    // ended, and the timeline they were scheduled from: the regions' edit
    // count, the tempo and the tempo map. A block that finds the timeline
    // changed sends the note-offs the change took away, and one that no longer
    // plays the timeline sends them all. Same threading as midiScheduledAhead.
    struct MidiTimelineStamp
    {
        std::uint32_t   edits = 0;
        std::uint32_t   bpmBits = 0;
        const TempoMap* tempoMap = nullptr;

        bool operator!= (const MidiTimelineStamp& o) const noexcept
        {
            return edits != o.edits || bpmBits != o.bpmBits || tempoMap != o.tempoMap;
        }
    };
    std::array<midischedule::NoteCount, Session::kNumTracks> midiTimelineSounding {};
    std::array<MidiTimelineStamp, Session::kNumTracks> midiTimelineSeen {};
    midischedule::NoteCount midiTimelineHeldScratch;
    // The controllers each track's timeline holds off their defaults, beside
    // the notes above, so a jump returns them and leaves the player's alone.
    // Same threading.
    std::array<midischedule::HeldControls, Session::kNumTracks> midiTimelineControls {};
    // A pedal lifted in a one-frame block cannot come down until the next
    // callback, or VST3 coalesces away the release. Same threading as above.
    struct DeferredMidiPedals
    {
        std::array<std::uint16_t, 16> lanes {};
        std::array<std::array<std::uint8_t, 6>, 16> values {};
    };
    std::array<DeferredMidiPedals, Session::kNumTracks> midiDeferredPedals {};
    // What the timeline holds where a jump releases it, audio thread only.
    midischedule::NoteCount midiReleaseNotesScratch;
    midischedule::HeldControls midiReleaseControlsScratch;

    // MIDI hot-plug. The backend's MIDI thread reports that the OS port set
    // moved; noteMidiDeviceChange arms a single delayed pass so one plug (a
    // client arrival plus a port arrival per port) costs one rebuild, and
    // serviceMidiHotplug holds that pass until stopped and outside a render
    // or another engine fence, so rebuilding cannot interrupt a take or render.
    // Message thread; only the ALSA backend raises it.
    void noteMidiDeviceChange();
    void serviceMidiHotplug();
    struct MidiHotplugTimer : dusk::Timer
    {
        explicit MidiHotplugTimer (AudioEngine& o) : owner (o) {}
        void timerCallback() override { owner.serviceMidiHotplug(); }
        AudioEngine& owner;
    };
    MidiHotplugTimer midiHotplugTimer { *this };

    // Hands live rebuilds to the audio thread and frees what it hands back;
    // runs while either has anything left to do.
    void servicePlayback();
    // Services playback as soon as the message thread is done with the edit
    // that rebuilt a track, then on the timer until it has nothing left.
    void schedulePlaybackService();
    struct PlaybackServiceTimer : dusk::Timer
    {
        explicit PlaybackServiceTimer (AudioEngine& o) : owner (o) {}
        void timerCallback() override { owner.servicePlayback(); }
        AudioEngine& owner;
    };
    PlaybackServiceTimer playbackServiceTimer { *this };
    int playbackIdleTicks = 0;
    bool playbackServicePosted = false;

    // Passes a record commit took, with when it took them. Each is built into a
    // take file and queued once processing runs: Stop commits with the
    // callback held silent, and building a long loop take's files does not get
    // to stretch that silence. Message thread.
    struct PendingMidiTake
    {
        RecordManager::RecordedMidiPass recorded;
        std::chrono::system_clock::time_point committed;
    };
    std::vector<PendingMidiTake> pendingMidiTakeFiles;
    void queuePendingMidiTakeFiles();      // not while processing is held out
    void queuePendingMidiTakeFilesNow();   // held out or not
    // Writes the take files and the track files off the message thread. A file
    // that fails is reported on stderr and to the failure sink, and changes
    // nothing else: each is a copy kept beside session.json. The reports run
    // on the workers, up to their joins in the destructor, so what they read
    // is declared before them.
    std::mutex midiRecoveryFailureLock;
    MidiRecoveryFailureSink midiRecoveryFailureSink;   // guarded by midiRecoveryFailureLock
    void reportMidiRecoveryWrite (const midirecovery::PendingFile& file,
                                  const midirecovery::WriteResult& result);
    midirecovery::Writer midiRecoveryWriter {
        [this] (const midirecovery::PendingFile& file, const midirecovery::WriteResult& result)
        { reportMidiRecoveryWrite (file, result); } };
    midirecovery::Journal midiRecoveryJournal {
        [this] (const midirecovery::PendingFile& file, const midirecovery::WriteResult& result)
        { reportMidiRecoveryWrite (file, result); } };

    // Outlives the engine so a hop still queued when it dies is a no-op instead
    // of a use-after-free: the poll thread posts those, and joining it in the
    // destructor cannot un-queue what it already posted. The timer above needs
    // no such guard even though it also holds the engine by reference - it
    // never crosses a thread. Its dispatch re-reads the live timer list, which
    // stopTimer removes it from, and both the tick and ~AudioEngine run on the
    // message thread, so a callback cannot be in flight while the engine dies.
    std::shared_ptr<std::atomic<bool>> midiHotplugAlive
        { std::make_shared<std::atomic<bool>> (true) };

    // Change fanout. The broadcast is coalesced and posted to the message
    // thread, so a burst of rebuilds costs one pass; the alive latch makes a
    // post still queued when the engine dies land on a no-op.
    std::map<void*, std::function<void()>> changeListeners;
    std::atomic<bool> changeBroadcastPending { false };
    int midiHotplugNotices = 0;
    int midiHotplugNoticesRefreshed = 0;
    int midiHotplugNoticesSettled = 0;
    std::shared_ptr<std::atomic<bool>> changeListenersAlive
        { std::make_shared<std::atomic<bool>> (true) };

    // Same latch for the two device-callback deferrals. audioDeviceError fires
    // from the I/O thread as the device dies, and the hot-unplug detector posts
    // from a change broadcast; either can be sitting in the queue when a quit
    // tears the engine down.
    std::shared_ptr<std::atomic<bool>> deviceCallbacksAlive
        { std::make_shared<std::atomic<bool>> (true) };
    // And for the playback service a live rebuild posts.
    std::shared_ptr<std::atomic<bool>> playbackServiceAlive
        { std::make_shared<std::atomic<bool>> (true) };
    void broadcastChange();
    void fireChangeListeners();

    // Rebuild both device banks (message thread, input detached and audio
    // absent or gated by the caller). Enumerates hardware, sizes perInputMidi,
    // re-resolves the session sync/MCU identifiers to indices, eager-opens the
    // sync + MCU output ports, and resets the receivers/clock emitter. Called
    // from the ctor and refreshMidiInputs inside their fences.
    void rebuildMidiBanks();

    // Offline files always have one pair. On the device, accumulate with any
    // cue feeds that share the configured pair.
    void writeMasterMixToOutput (float* const* outputChannelData,
                                 int numOutputChannels, int numSamples, bool offline) noexcept;

    std::atomic<double> currentSampleRate { 0.0 };
    std::atomic<int>    currentBlockSize  { 0 };
    std::atomic<double> lastDeviceSampleRate { 0.0 };

    // DUSKSTUDIO_PERF=1: coarse per-section wall-time attribution for the
    // callback. The audio thread adds tick deltas into relaxed atomics at
    // six section boundaries (one branch + one fetch_add each when
    // enabled, a single cached-bool branch when not); a 2 s message-thread
    // timer prints the table to stderr and zeroes the counters.
    struct PerfSections
    {
        enum Section { kPre = 0, kStrips, kMeterRecordTail,
                       kBuses, kAuxes, kMasterOut, kNumSections };
        std::array<std::atomic<std::int64_t>, kNumSections> ticks {};
        std::atomic<std::int64_t> totalTicks { 0 };
        std::atomic<std::int64_t> blocks     { 0 };
        std::atomic<bool> enabled { false };
    };
    PerfSections perf;
    class PerfReporter;
    std::unique_ptr<PerfReporter> perfReporter;

    // Applies MIDI-binding writes queued by the audio thread to the native and
    // built-in slots' parameter surfaces on the message thread (30 Hz).
    class NativeParamDrain;
    std::unique_ptr<NativeParamDrain> nativeParamDrain;

    // Process gate state (see suspendProcessing). The callback increments
    // callbacksInFlight around its body; suspend raises the flag and waits for
    // the counter to hit zero, after which it owns every buffer the callback
    // touches until resume.
    std::atomic<bool>   processingSuspended { false };
    std::atomic<int>    callbacksInFlight   { 0 };
    std::atomic<std::uint64_t> processingSuspends { 0 };
    // Silent-output diagnostics. The audio callback only bumps these atomics
    // (RT-safe); diagTimer drains them on the message thread and emits the
    // stderr line - stdio locks must never touch the audio thread. A silent-
    // output stall is otherwise opaque without a debugger.
    std::atomic<std::int64_t> earlyOutBlocks  { 0 };   // GATED (processingSuspended) callbacks
    std::atomic<std::int64_t> silentBlocks    { 0 };   // undersized-buffer SILENT callbacks
    // size<<32 | delivered, packed into ONE atomic so the timer reads a
    // consistent pair instead of a torn mix of two different SILENT events.
    std::atomic<std::uint64_t> silentDims      { 0 };

    // Drains the silent-output diagnostics off the audio thread. A nested Timer
    // member keeps AudioEngine's (final) base list unchanged; it ticks at 1 Hz
    // and prints only when a counter has advanced since the last report.
    void drainCallbackDiagnostics();
    struct CallbackDiagnosticTimer : dusk::Timer
    {
        explicit CallbackDiagnosticTimer (AudioEngine& o) : owner (o) {}
        void timerCallback() override { owner.drainCallbackDiagnostics(); }
        AudioEngine& owner;
    };
    CallbackDiagnosticTimer diagTimer { *this };
   #if defined(__linux__)
    // diagTimer: the DSP lanes a stalled block moved off realtime go back on
    // it (AudioWorkerPool::restoreRealtime).
    void restoreRealtimeLanes();
    int  realtimeRestoreTriedAt = 0;   // rt::realtimeDemotions().count then
   #endif
    std::int64_t lastReportedGated  = 0;   // diagTimer (message thread) only
    std::int64_t lastReportedSilent = 0;
    int          lastReportedRealtimeDemotions = 0;
    int          lastReportedUnattributedOverruns = 0;
    int          lastReportedLaneStalls = 0;
    // rt::realtimeDemotions() count plus unattributed at the last reset.
    std::atomic<int>    realtimeDemotionBaseline { 0 };
    // Callbacks that got past the gate, counted as each enters. With
    // callbacksInFlight it tells diagTimer whether the block in flight now is
    // the one it saw in flight before.
    std::atomic<std::uint64_t> callbacksEntered { 0 };
    // diagTimer (message thread) only: the block it is watching, since when it
    // has seen it in flight, and whether it has counted it.
    struct StuckCallbackWatch
    {
        std::uint64_t entered = 0;
        std::chrono::steady_clock::time_point since {};
        bool counted = false;
        int  limitMs = kStuckCallbackLimitMs;
    };
    StuckCallbackWatch stuckWatch;
    std::atomic<int>    stuckCallbacks { 0 };
    // workerPool.joinStallCount() plus stuckCallbacks at the last reset.
    std::atomic<int>    stallBaseline { 0 };

    std::atomic<int>    xrunCount         { 0 };
    // Device xrun count at the last resetXRunCounts(); subtracted in
    // getBackendXRunCount. Cleared on device start (the device's own
    // counter restarts at 0 there).
    std::atomic<int>    backendXrunBaseline { 0 };
    std::atomic<float>  cpuUsage          { 0.0f };

    // Valid for the duration of one callback only - strips consume
    // synchronously and never cache across blocks.
    const float* const* currentDeviceInputs   = nullptr;
    int                 numCurrentDeviceInputs  = 0;
    float* const*       currentDeviceOutputs  = nullptr;
    int                 numCurrentDeviceOutputs = 0;

    // 1 / juce::Time::getHighResolutionTicksPerSecond(). Avoids the
    // internal divide in highResolutionTicksToSeconds on the xrun
    // watchdog (twice per callback).
    double secondsPerTick { 0.0 };

    std::atomic<bool>   usableOutputs     { true };

    // H5 hot-unplug detector: set in audioDeviceAboutToStart, cleared
    // when the device-change callback observes a now-null current device.
    // Atomic so audioDeviceAboutToStart (audio device thread) and
    // the device-change callback (message thread) don't race on the flag
    // itself. Acquire / release across the threads.
    std::atomic<bool>   hadLiveDevice_    { false };

    // Set once in the constructor by the busy-device fallback; drained by
    // consumeStartupDeviceMessage() after construction. Message-thread only.
    juce::String        startupDeviceMessage_;

    // Non-empty while the startup open landed on a backend other than the
    // platform's preferred one. Read by the transport bar every timer tick and
    // cleared when the user picks a device. Message-thread only.
    std::string         backendFallbackNotice_;

    // Input channels the engine asks a device for (the Settings panel's cap).
    static constexpr int kDeviceInputChannels = 16;

    // First launch: adds the capture device that goes with the open output.
    // False only when that reopen lost the output as well. Message thread.
    bool openFirstLaunchInput();

    // The answer to the microphone prompt, delivered on the message thread. A
    // yes adds the input a first launch left out when addFirstLaunchInput.
    void applyMicrophoneAnswer (bool granted, bool addFirstLaunchInput);

    std::string         microphoneNotice_;

    DeviceLostAlertSink onDeviceLostAlert_;
    DeviceLostAlertSink onDeviceRateChanged_;
    RecordBlockedSink   onRecordBlocked_;
    PluginRestoreAlertSink onPluginRestoreAlert_;

    // First sample committed to disk. Under count-in the playhead is
    // rolled back before this; writes are skipped until it catches up.
    // INT64_MIN = no record active.
    std::atomic<std::int64_t> activeRecordStart { std::numeric_limits<std::int64_t>::min() };

    // First sample of the count-in bar. Equal to activeRecordStart without one,
    // so a punch pre-roll or the wait for a punch-in is not taken for it.
    std::atomic<std::int64_t> activeCountInStart { std::numeric_limits<std::int64_t>::min() };

    // 1-based pass containing the next callback's first sample. Reset from the
    // message thread before entering Recording; advanced only by the audio
    // thread when the snapshotted loop gesture crosses its end boundary.
    std::atomic<int> activeLoopRecordPassOrdinal { 0 };

    // Manual recording latency offset in samples (message-thread only).
    int recordingLatencyOffsetSamples_ = 0;

    // Message-thread only. Set when a settings change needs a DSP restart
    // but the transport was rolling; consumed as soon as the transport is
    // observed stopped.
    bool dspRestartPending_ = false;
    void performPendingDspRestartIfIdle();
    void performDspRestart();

    // Message-thread only. Re-prepares at the clock the device moved to under
    // its stream: a new rate at once, stopping the transport and telling the
    // user; a new block size alone once the transport is stopped, the device
    // handing longer cycles over in blocks of the old size until then.
    void followMovedDeviceClock();

    // Message-thread only. While set, changeListenerCallback skips
    // persisting device state: the current device is a startup fallback
    // (saved device busy), not a user choice. Cleared by an explicit
    // selection in the device selector.
    bool deviceFallbackHold_ = false;

    // Audio-thread-only. Together these let us detect two events that
    // require a per-block hanging-note panic:
    //   - rolling -> stopped: held notes from playback or live input
    //     would otherwise sustain forever.
    //   - playhead discontinuity (loop wrap, scrub): notes whose Note
    //     Off is past the jump never fire - synth stuck.
    bool         wasRolling          = false;
    // Set by a prepare, for the block behind it.
    bool         justPrepared        = false;
    bool         wasRecording        = false;
    std::int64_t  lastBlockEndSample  = 0;
    // Where the last rolling block left the click, which trails the playhead by
    // the mix delay. min() = not rolling. Audio thread only.
    std::int64_t  lastClickEndSample = std::numeric_limits<std::int64_t>::min();
    bool         lastBlockWasLoopRecording = false;

    // How each armed track records the take in progress: its input, or its
    // strip's output (PRINT), as the recorder has it at Record, and that
    // output's delay. A printed track writes each input sample once the strip
    // has delayed it, on what captureSchedule says the take kept of the input,
    // so it lands where its input would. Audio thread; record() resets them
    // while processing is suspended.
    struct PrintCapture
    {
        bool latched = false;
        bool print = false;
        // The strip's delay, taken after it ran the track's first block whose
        // input the take keeps; a count-in, a pre-roll or the wait for a
        // punch-in keeps none. -1 until then.
        int delay = -1;
        // The schedule's clock at the first block: nothing before it is the
        // track's.
        std::int64_t from = 0;
    };
    std::array<PrintCapture, Session::kNumTracks> printCaptures {};
    CaptureSchedule captureSchedule;
    // Input samples of the take so far.
    std::int64_t captureClock = 0;
    bool anyPrintCapture = false;
    // The longest delay a printed track of the take has taken: no track reads
    // the schedule further back. One latched later reads only from its block on.
    int longestPrintDelay = 0;
    void capturePrinted (int track, const float* left, const float* right,
                         const PrintCapture& print, int numSamples, bool loop) noexcept;
};
} // namespace duskstudio
