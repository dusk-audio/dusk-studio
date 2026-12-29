#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "PluginDescriptor.h"
#include "hosting/StandardVst3Midi.h"
#include "../foundation/MessageThread.h"
#include "../foundation/ProcessedBlock.h"
#include "../foundation/SpinLock.h"
#include "../foundation/TransportPosition.h"
#include "../foundation/SpscIndexFifo.h"

#if DUSKSTUDIO_HAS_OOP_PLUGINS
 #include "ipc/RemotePluginConnection.h"
#endif

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace duskstudio
{
class PluginManager;

// One plugin instance per slot, audio-thread-safe processing.
// load/unload/setEnabled: message thread.
// process*: audio thread.
// Instance pointer is atomic; old instances are released on the message
// thread after swap because the destructor isn't RT-safe. Audio thread
// sees either nullptr (bypass) or a fully-prepared instance.
//
// PluginSlot inherits dusk::Timer so the audio-thread param-write path
// (setParamNormalised -> SPSC FIFO push) can be drained on the message
// thread without ever blocking, allocating, or invoking JUCE parameter
// setters from the render context. See timerCallback() + paramFifo. The same
// tick re-reads a latency the plug-in announced (refreshLatencyIfChanged).
class PluginSlot : private dusk::Timer
{
    using PluginInstancePtr = std::unique_ptr<juce::AudioPluginInstance>;
    // Delivered on the message thread when an off-thread load settles.
    using LoadCompletion = std::function<void (bool success, juce::String error)>;

public:
    PluginSlot();
    ~PluginSlot() override;

    // Pointer so the slot can sit inside default-constructed containers.
    // Must be set before any load.
    void setManager (PluginManager& mgr) noexcept { manager = &mgr; }

    // Apply the host playhead to the loaded plugin. Tempo-locked plugins
    // may report different latency after the playhead binds, so we
    // re-cache latency here.
    void setHostPlayHead (juce::AudioPlayHead* ph) noexcept
    {
        hostPlayHead = ph;
        if (auto* p = currentInstance.load (std::memory_order_acquire))
        {
            p->setPlayHead (ph);
            cachedLatencySamples.store (p->getLatencySamples(),
                                          std::memory_order_relaxed);
        }
    }

    PluginManager& getManagerForUi() const noexcept { jassert (manager != nullptr); return *manager; }

    void prepareToPlay (double sampleRate, int blockSize);
    void releaseResources();

    // Process-shutdown only. Drops ownership without destructing - some
    // Linux plugins abort the process from their destructor (e.g. u-he
    // Diva). The OS reclaims the leaked memory at exit. NEVER call
    // outside shutdown.
    void leakInstanceForShutdown();

    bool loadFromFile (const juce::File& pluginFile, juce::String& errorMessage);
    bool loadFromDescriptor (const PluginDescriptor& descriptor,
                             juce::String& errorMessage);

    // Off-thread load. Builds the instance away from the message thread - a
    // background thread for the in-process create, the plugin host's own
    // process for an out-of-process one - so neither a slow sample decode nor
    // a child that stalls its handshake freezes the UI. Swaps the result in and
    // fires onDone(success, error) ON THE MESSAGE THREAD. Safe against the slot
    // being destroyed or a newer load/unload arriving mid-load (weak-token +
    // load-epoch guards).
    void loadFromDescriptorAsync (const PluginDescriptor& descriptor,
                                  LoadCompletion onDone);
    // An async load has been asked for and has neither completed nor been
    // replaced by another load or an unload. Message thread.
    bool isAsyncLoadPending() const noexcept
    {
        return asyncLoadOutstanding
            && asyncLoadEpoch == currentLoadEpoch.load (std::memory_order_relaxed);
    }

    // A later routing choice supersedes the picker but must leave the
    // offline state of a frozen instrument available on unfreeze.
    void cancelPendingLoad() noexcept
    {
        if (isAsyncLoadPending())
            currentLoadEpoch.fetch_add (1, std::memory_order_release);
    }

    void unload();

    bool isLoaded() const noexcept;
    // Message thread. Whether the slot owns a plug-in, reachable from the
    // audio path or not: a live or parked instance, a sandbox child cut off or
    // crashed, the identity a dropped crashed child leaves, or the placeholder
    // of one that could not be restored.
    bool holdsPlugin() const noexcept;
    juce::String getLoadedName() const;
    bool isLoadedStandardVst3() const noexcept
    {
        return loadedDescriptor.has_value()
            && loadedDescriptor->formatName == "VST3";
    }

    void setBypassed (bool shouldBypass) noexcept { bypassed.store (shouldBypass, std::memory_order_relaxed); }
    bool isBypassed() const noexcept             { return bypassed.load (std::memory_order_relaxed); }

    // In-place process. Empty MIDI buffer for FX inserts; per-track MIDI
    // for instrument plugins. In-process VST3 callers must reserve
    // kMidiRoutingBlockBytes in the MIDI buffer. Mono-only plugins on stereo input are
    // averaged to mono and broadcast back to both channels. Returns the
    // rendered block's timing, or no value on dry fallback. A reset flag marks
    // the first rendered block after the host reinitialised the processor.
    //
    // Time-budget watchdog: if wall-clock exceeds kTimeBudgetFraction of
    // the block's audio time for kOverrunStreak blocks in a row, the
    // plugin is auto-bypassed and the user has to re-enable manually.
    std::optional<dusk::ProcessedBlock> processMonoBlock (float* monoData, int numSamples,
                           juce::MidiBuffer& midiMessages,
                           const dusk::TransportPosition* transport = nullptr) noexcept;
    std::optional<dusk::ProcessedBlock> processStereoBlock (float* L, float* R, int numSamples,
                             juce::MidiBuffer& midiMessages,
                             const dusk::TransportPosition* transport = nullptr) noexcept;

    // Message thread. Hold while constructing the plugin's editor: sampler-
    // style plugins share an internal lock between processBlock and their
    // editor/loader, so a seconds-long editor build can block processBlock -
    // and with it the whole audio callback. Holding the slot's process lock
    // makes the audio thread dry-pass THIS strip for the duration instead.
    // An editor can run a nested message loop from its constructor, in which
    // the slot's timer still fires, so nothing that timer reaches may block on
    // this lock.
    dusk::SpinLock& getProcessLock() noexcept { return processLock; }

    bool wasAutoBypassed() const noexcept { return autoBypassed.load (std::memory_order_relaxed); }
    void clearAutoBypass() noexcept;
    // Whether a loaded plug-in plays the slot's blocks, rather than being
    // bypassed, cut off by the watchdog or gone with its sandbox. Any thread.
    bool plays() const noexcept { return isLoaded() && ! isBypassed() && ! wasAutoBypassed(); }
    // Audio thread, after a block: whether a plug-in that plays() was not given
    // it, because the message thread was in the slot.
    bool lastBlockFailed() const noexcept { return blockFailed && isLoaded(); }
    // Whether the blocks that follow are an offline render, and that render's
    // cancel flag. It waits for a slow plug-in: the watchdog's budget does not
    // apply, and a sandboxed plug-in has longer to answer, until the render is
    // cancelled. Audio thread, between blocks.
    void setOfflineRender (bool offline, const std::atomic<bool>* cancelled) noexcept
    {
        offlineRender = offline;
        renderCancelled = cancelled;
    }

    // OOP child process exited (crashed or killed). Always false without
    // OOP support.
    bool wasCrashed() const noexcept
    {
       #if DUSKSTUDIO_HAS_OOP_PLUGINS
        return remoteCrashed.load (std::memory_order_relaxed);
       #else
        return false;
       #endif
    }

    bool isRemote() const noexcept
    {
       #if DUSKSTUDIO_HAS_OOP_PLUGINS
        return currentRemote.load (std::memory_order_acquire) != nullptr;
       #else
        return false;
       #endif
    }

    // OS pid of the sandboxed child hosting this slot, or -1 when the slot is
    // not remote (also -1 on Windows, which tracks the child by handle).
    // Message thread.
    int getRemoteChildPid() const noexcept;

    // OOP editor RPC. No-op for in-process / non-OOP platforms.
    // windowIdOut: native window handle (X11 Window packed as uint64_t).
    bool showRemoteEditor (std::uint64_t& windowIdOut, int& widthOut, int& heightOut);
    bool hideRemoteEditor();
    bool resizeRemoteEditor (int width, int height);

    // Message-thread only - audio thread may swap the instance.
    juce::AudioPluginInstance* getInstance() const noexcept
    {
        return currentInstance.load (std::memory_order_acquire);
    }

    // Plugin's self-report. False when no plugin loaded.
    bool isLoadedPluginInstrument() const;

    // Cached on the message thread at load and prepare, and again whenever an
    // in-process plug-in announces a latency change (refreshLatencyIfChanged),
    // so the audio thread only ever reads the atom.
    // A bypassed or auto-bypassed slot passes dry and adds no delay, so it
    // reports 0 - otherwise recomputePdc() compensates for latency that isn't
    // there, and the MIDI scheduler shifts notes by it. The cache itself keeps
    // following the plug-in, so a re-enable reports the latency it has now.
    int getLatencySamples() const noexcept
    {
        if (bypassed.load (std::memory_order_relaxed)
            || autoBypassed.load (std::memory_order_acquire))
            return 0;
        return cachedLatencySamples.load (std::memory_order_relaxed);
    }

    // Message thread; the slot's timer calls it on every tick. Re-reads an
    // in-process plug-in's latency after the plug-in announced a change, from
    // whichever thread it did so. True when the cached latency moved. The
    // engine's per-block PDC pass picks the new value up from
    // getLatencySamples. A sandboxed plug-in keeps the latency its load
    // reported. Never waits for the process lock: while anything holds it the
    // change stays pending for the next call.
    bool refreshLatencyIfChanged() noexcept;

    // -1 = no parameter touched since load. Driven by a parameter
    // listener; read by MIDI Learn so the user can bind "the knob I
    // just touched" without picking from a list.
    int getLastTouchedParamIndex() const noexcept
    {
        return lastTouchedParamIndex.load (std::memory_order_relaxed);
    }

    // Message thread. generation() names the slot's current owner and moves on
    // every load, unload and restore. stateRevision() counts changes to the
    // owner's persistent state and only ever grows: parameter, program and
    // non-parameter changes the plug-in reports, writes queued through
    // setParamNormalised, and for a sandboxed plug-in everything its child
    // reports, its own editor included. The count carries across a change of
    // child or of hosting mode. A latency report is not a change.
    std::uint32_t generation() const noexcept
        { return currentLoadEpoch.load (std::memory_order_acquire); }
    std::uint64_t stateRevision() const noexcept;

    // Audio-thread entry. Lock-free push into the SPSC paramFifo; the
    // actual JUCE parameter setter runs on the message thread inside
    // timerCallback(). FIFO-full = silent drop (extremely rare; the
    // 256-deep ring covers a full second of 30 Hz drains under steady-
    // state knob-twiddle traffic).
    void setParamNormalised (int paramIndex, float value01) noexcept;

    // Session save/restore. Both NON-CONST: they atomically park
    // currentInstance to null while reading state, because JUCE's
    // contract is that processBlock and getStateInfo must not overlap
    // (Diva crashes on this).
    //
    // parkSleepMs: how long to wait between null-store and state read
    // so the audio thread observes the parked pointer. Default 25 ms
    // covers a 1024-sample block at 44.1 kHz. Pass 0 only when the
    // audio thread is already held out: the engine's process gate, or a
    // detached callback.
    //
    // An in-process plug-in is released and re-prepared around the state
    // read, so the slot re-arms the overrun watchdog's warm-up grace and
    // re-reads its latency afterwards, as a device re-prepare does.
    std::optional<PluginDescriptor> getDescriptorForSave (int parkSleepMs = 25);
    juce::String getLegacyDescriptionXmlForSave() const;
    // A nonempty error distinguishes a failed live capture from valid empty state.
    // Callers without errorOut retain the last-known-state fallback.
    //
    // capturedRevisionOut receives, unless errorOut reports a failure, the
    // stateRevision() the returned state is known to include. A live capture
    // samples it after delivering the slot's queued writes and before reading
    // the state - inside the child for a sandboxed plug-in, behind the writes it
    // was sent - so stateRevision() == *capturedRevisionOut afterwards means
    // nothing has changed since. A caller that samples stateRevision() itself
    // around this call either counts the delivered writes as unsaved or
    // acknowledges a change the read missed. A state the slot cannot vouch for
    // that way - the cache of a crashed or released child, an inactive plug-in
    // whose host may still hold a change - reports the older revision of the
    // capture that produced it, which leaves the slot dirty.
    juce::String getStateBase64ForSave (int parkSleepMs = 25,
                                       std::string* errorOut = nullptr,
                                       std::uint64_t* capturedRevisionOut = nullptr);

    bool restoreFromSavedState (const std::optional<PluginDescriptor>& descriptor,
                                const juce::String& legacyDescriptionXml,
                                const juce::String& stateBase64,
                                juce::String& errorMessage);

    // True when restore couldn't re-instantiate (plugin missing /
    // moved / unsupported). Saved description + state are preserved so
    // a subsequent save round-trips them - user doesn't lose state
    // because the plugin wasn't available at load time.
    bool         isOffline() const noexcept;
    juce::String getOfflineName() const;

    // Screenshot-harness only: force the empty slot into the offline display
    // state with a synthetic saved description (so the manual's offline-slot
    // figure can be captured without a real missing-plugin session). Pass an
    // empty string to clear it again. Never called in normal operation.
    void setOfflineForCapture (const std::string& displayName);

   #if defined(DUSKSTUDIO_TESTS)
    // Persistence-only seam: models an instantiated slot whose audio pointer is
    // temporarily unpublished (device inactive or OOP child already gone).
    void setTemporarilyInactivePersistenceForTest (
        PluginDescriptor descriptor, const juce::String& stateBase64);

    // Lifecycle seam: installs an in-process test instance through the same
    // prepare-and-publish path used by descriptor loads.
    bool installInProcessInstanceForTest (
        PluginInstancePtr instance);

    // Watchdog seam: trips the auto-bypass the overrun counter would, without
    // a wall-clock overrun.
    void engageAutoBypassForTest() noexcept { engageAutoBypass(); }
   #endif

   #if JUCE_MAC && DUSKSTUDIO_HAS_OOP_PLUGINS
    // Mac dual-load shell-instance API. Loads a parent-process copy of
    // the plugin solely to host its editor in the main app window while
    // the OOP child handles DSP. processBlock is NEVER called on the
    // shell instance; prepareToPlay is invoked so editor layout
    // matches the engine's current SR/BS, that's it.
    //
    // Architectural note: PluginSlot returns a raw JUCE AudioProcessor
    // Editor* rather than calling duskstudio::platform::createInProcess
    // EditorHost itself because CLAUDE.md forbids src/engine/ including
    // src/ui/. The factory call lives in ChannelStripComponent (which
    // is allowed to include both the engine + UI layer). The
    // notifyShellEditorWrapper call closes the loop so PluginSlot can
    // refuse a second concurrent editor + defer releaseShellInstance
    // until the wrapper destructs.
    //
    // All five methods: message thread only. AudioProcessor lifecycle
    // is not RT-safe.
    bool ensureShellInstanceForEditor (juce::String& err);
    juce::AudioProcessorEditor* createShellEditor();
    void notifyShellEditorWrapper (juce::Component* wrapper) noexcept;
    void releaseShellInstance();

    // 3c-3b first-open state sync. Fetches the child's current
    // AudioProcessor state via the existing GetState IPC and applies
    // it to the shell instance via setStateInformation BEFORE the
    // editor wrapper is shown. Guarantees the parent-process editor
    // reflects what the OOP DSP is actually running. Skips silently
    // (returns true) if the child has no state to share (empty blob).
    //
    // applyingFromMirror is held for the duration of setState
    // Information so the shell parameter listener doesn't echo every
    // freshly-applied param back to the child as a SetParam.
    bool syncShellStateFromChild (juce::String& err);
   #endif

private:
    // Message-thread tail of an off-thread load: hands the descriptor to the
    // plugin-instance builder and installs the result. Split out so the
    // out-of-process path can fall back to it after a failed connect or
    // LoadPlugin without re-rotating the keep-alive rings.
    void beginInProcessLoad (PluginDescriptor descriptor,
                             std::uint32_t epoch,
                             LoadCompletion onDone);

    // Message-thread install tail shared by descriptor-based sync and async
    // loads. Primes + atomically swaps in the
    // already-built instance; caller has already rotated the keep-alive ring.
    bool installInProcessInstance (PluginInstancePtr fresh,
                                   PluginDescriptor descriptor);

    // Liveness token for async-load completions: a completion captures a
    // weak_ptr to this and bails if it has expired (slot destroyed mid-load).
    std::shared_ptr<char> lifeToken { std::make_shared<char>() };

    // The epoch of the last async load, and whether its completion is still
    // to come. Message thread.
    std::uint32_t asyncLoadEpoch = 0;
    bool asyncLoadOutstanding = false;

    PluginManager* manager = nullptr;

    PluginInstancePtr ownedInstance;

    // Two-deep keep-alive: a single slot races itself when two rapid
    // Replace clicks fire within one audio block. With two slots the
    // deposed instance survives two full swaps before destruction, so
    // any pointer the audio thread captured before currentInstance was
    // nulled can complete its block.
    std::array<PluginInstancePtr, 2> previousInstances;

    std::atomic<juce::AudioPluginInstance*> currentInstance { nullptr };
    std::atomic<bool> bypassed { false };
    std::atomic<bool> autoBypassed { false };
    bool offlineRender = false;
    const std::atomic<bool>* renderCancelled = nullptr;
    bool blockFailed = false;   // audio thread
    std::atomic<bool> historyResetPending { true };

    // Per-instance prepare<->process exclusion (the Tracktion ExternalPlugin
    // pattern). The audio/worker thread TRY-locks around the plugin's
    // processBlock - if prepareToPlay/releaseResources holds the lock the
    // block passes dry, one inaudible skip, and a block of an offline render
    // waits instead. The message-thread mutators take it blocking, so a plugin
    // can never be re-prepared mid-processBlock even on a reconfigure path the
    // engine-level gate didn't anticipate.
    dusk::SpinLock processLock;
    hosting::StandardVst3Midi standardMidi;
    bool standardVst3 = false;

    // Audio thread, with processLock held by the process call. The latency
    // report follows the flag (getLatencySamples), and the overrun count starts
    // again so a plug-in the user re-enables gets four late blocks, not one.
    void engageAutoBypass() noexcept
    {
        consecutiveOverruns = 0;
        autoBypassed.store (true, std::memory_order_relaxed);
    }

    double preparedSampleRate = 0.0;
    int    preparedBlockSize  = 0;
    double secondsPerTick = 0.0;

    // User loads are refused until a device has prepared the slot, like the
    // native hosts' loads. Session restore is exempt: it builds the instance
    // unprepared and prepareToPlay() prepares it when the device opens.
    bool hasBeenPrepared() const noexcept
    {
        return preparedSampleRate > 0.0 && preparedBlockSize > 0;
    }

    juce::AudioPlayHead* hostPlayHead = nullptr;

    std::atomic<int> cachedLatencySamples { 0 };
    std::atomic<int> lastTouchedParamIndex { -1 };
    std::atomic<std::uint64_t> inProcessStateRevision { 0 };
    static_assert (std::atomic<std::uint64_t>::is_always_lock_free,
                   "Plug-in state revisions must be lock-free");

    class LastTouchedListener final : public juce::AudioProcessorParameter::Listener
    {
    public:
        explicit LastTouchedListener (std::atomic<int>& atomRef) noexcept
            : indexAtom (atomRef) {}
        void parameterValueChanged (int parameterIndex, float) override
        {
            indexAtom.store (parameterIndex, std::memory_order_relaxed);
        }
        void parameterGestureChanged (int, bool) override {}
    private:
        std::atomic<int>& indexAtom;
    };
    std::unique_ptr<LastTouchedListener> lastTouchedListener;

    // True on a thread while it is inside this slot's own call into the
    // plug-in's processBlock: the audio thread, or a capture's empty block.
    inline static thread_local bool renderingOwnBlock = false;
    struct OwnBlockScope
    {
        OwnBlockScope() noexcept : previous (renderingOwnBlock) { renderingOwnBlock = true; }
        ~OwnBlockScope() { renderingOwnBlock = previous; }
        const bool previous;
    };

    // Plug-ins announce changes from render and editor threads. Callbacks only
    // publish atomics; latency is read later on the message thread.
    class ProcessorListener final : public juce::AudioProcessorListener
    {
    public:
        ProcessorListener (std::atomic<bool>& flag, std::atomic<std::uint64_t>& revision) noexcept
            : changed (flag), stateRevision (revision) {}
        void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& details) override
        {
            if (details.latencyChanged)
                changed.store (true, std::memory_order_release);
            // A restart the plug-in raises while the slot itself (de)activates
            // it is that cycle; VST3 requires restarts on the message thread,
            // where JUCE handles them at once, inside the slot's own call.
            const bool ownActivationRestart = details.programChanged
                && restartsAreProgramChanges.load (std::memory_order_relaxed)
                && ownActivations.load (std::memory_order_relaxed) > 0;
            if ((details.programChanged && ! ownActivationRestart) || details.nonParameterStateChanged)
                stateRevision.fetch_add (1, std::memory_order_release);
        }
        void audioProcessorParameterChanged (juce::AudioProcessor* processor, int index, float) override
        {
            // A plug-in reports its meters from inside its render; a value it
            // reports there is state only if the user could automate it.
            if (renderingOwnBlock)
                if (auto* parameter = processor->getParameters()[index];
                    parameter == nullptr || ! parameter->isAutomatable())
                    return;
            stateRevision.fetch_add (1, std::memory_order_release);
        }
        // Set from the owner's format before the listener is attached.
        std::atomic<bool> restartsAreProgramChanges { false };
        // Message thread: nonzero while the slot itself (de)activates the owner.
        std::atomic<int> ownActivations { 0 };
    private:
        std::atomic<bool>& changed;
        std::atomic<std::uint64_t>& stateRevision;
    };
    std::atomic<bool> latencyChangePending { false };
    ProcessorListener processorListener { latencyChangePending, inProcessStateRevision };

    struct OwnActivationScope
    {
        explicit OwnActivationScope (ProcessorListener& listenerIn) noexcept : listener (listenerIn)
            { listener.ownActivations.fetch_add (1, std::memory_order_relaxed); }
        ~OwnActivationScope() { listener.ownActivations.fetch_sub (1, std::memory_order_relaxed); }
        ProcessorListener& listener;
    };

    // Message thread. Every in-process instance the slot publishes carries
    // both listeners, and loses them before it leaves ownedInstance.
    void attachInstanceListeners();
    void detachInstanceListeners();

    // Watchdog state (audio-thread only).
    // blocksSinceLoad skips the budget check while cold caches / lazy
    // init / oversampler ramps warm up - without it, look-ahead
    // limiters and reverbs trip on block 1 every time.
    // consecutiveOverruns requires N in a row before tripping so single
    // late blocks from scheduling jitter don't kill the plugin.
    int blocksSinceLoad     = 0;
    int consecutiveOverruns = 0;

    juce::AudioBuffer<float> stereoScratch;

   #if DUSKSTUDIO_HAS_OOP_PLUGINS
    // OOP plugin routing. A slot stays in one mode for its lifetime
    // per load: switching modes requires unload + reload.
    std::unique_ptr<duskstudio::ipc::RemotePluginConnection> ownedRemote;
    std::atomic<duskstudio::ipc::RemotePluginConnection*>    currentRemote { nullptr };
    // Message thread. Set once releaseResources has had the child drop its
    // plug-in: what it read just before is all a save can have.
    bool remoteReleased = false;
    // Message thread. A child the audio path no longer reaches though it still
    // runs its plug-in: a block size over the IPC limit, or a failed prepare.
    bool liveCutOffRemote() const noexcept
    {
        return ownedRemote != nullptr && currentRemote.load (std::memory_order_acquire) == nullptr
            && ! remoteReleased && ! remoteCrashed.load (std::memory_order_relaxed)
            && ! ownedRemote->isCrashed();
    }
    std::array<std::unique_ptr<duskstudio::ipc::RemotePluginConnection>, 2> previousRemotes;

    // Message thread. The final revision of every child this slot has let go
    // of, so a new child's count starts above the old one's.
    std::uint64_t retiredRemoteStateRevision = 0;
    // A write that could not be sent to the live child. The next capture
    // reports it rather than saving state the write never reached. Raised from
    // the Mac shell editor's listener too, which may run off the message thread.
    std::atomic<bool> remoteParamWriteLost { false };

    std::atomic<int>  remoteNumIn       { 0 };
    std::atomic<int>  remoteNumOut      { 0 };
    std::atomic<bool> remoteIsInstrument { false };
    std::atomic<bool> remoteCrashed { false };

    // OOP timeout per processBlock round-trip. Generous because the child
    // has to memcpy through SHM, run the plugin, memcpy back. A 100 ms cap
    // is well under the audio-thread starvation point (~250 ms = visible
    // glitch on most kernels) and well over a misbehaving plugin's typical
    // stall.
    static constexpr long long kOopProcessTimeoutNs = 100'000'000LL;
    // Where nothing waits for the block to sound, only a hung child is late.
    static constexpr long long kOopRenderTimeoutNs = 10'000'000'000LL;

    // The OOP round-trip serialises MIDI to raw bytes; processBlockSync takes
    // a dusk::MidiBuffer. Bridged once per block from the caller's juce buffer
    // (which the in-process JUCE path still needs). Pre-sized in prepareToPlay.
    dusk::MidiBuffer oopMidiScratch;

    static constexpr int kReaperPeriodMs = 1000;
    class ReaperTimer final : public dusk::Timer
    {
    public:
        explicit ReaperTimer (PluginSlot& s) : slot (s) {}
        void timerCallback() override { slot.pollRemoteReaper(); }
    private:
        PluginSlot& slot;
    };
    ReaperTimer reaperTimer { *this };
    void pollRemoteReaper();

    // Connect + LoadPlugin run here rather than on the message thread: the
    // handshake alone waits 5 s and the RPC 30 s, so a plugin that stalls in
    // the child would otherwise freeze the editor for the sum of the two.
    //
    // Workers are kept rather than joined at the next load: a second load
    // arriving while the first child is still stalled must not inherit that
    // wait, which is the freeze this whole path exists to avoid. Each worker
    // raises its own flag on the way out; finished ones are joined from the
    // reaper tick and at the next load, so the message thread never blocks on
    // a live one.
    //
    // The destructor cancels before it joins, so quitting mid-load costs a
    // fraction of a second rather than the sum of the deadlines: every worker's
    // flag goes up first, each blocking wait inside the connection observes it
    // within one 100 ms slice, and the child teardown that follows is SIGTERM
    // plus a 500 ms grace polled every 10 ms. The joins overlap, so the bound
    // does not grow with the number of workers.
    struct RemoteLoad
    {
        std::thread worker;
        std::shared_ptr<std::atomic<bool>> finished;
        std::shared_ptr<std::atomic<bool>> cancel;
    };
    std::vector<RemoteLoad> remoteLoads;
    void reapFinishedRemoteLoads() noexcept;
    void cancelAndJoinRemoteLoads() noexcept;
    void beginRemoteLoad (PluginDescriptor descriptor,
                          std::uint32_t epoch,
                          std::string hostPath,
                          LoadCompletion onDone);

    // Hand a connected child to the audio path. Shared by the synchronous and
    // off-thread descriptor loads so the publish ordering lives in one place.
    void publishRemoteConnection (
        std::unique_ptr<duskstudio::ipc::RemotePluginConnection> connection,
        PluginDescriptor descriptor,
        int numIn, int numOut, int latency, bool isInstrument);

    // Stop the reaper, unpublish the live connection, shift it into the
    // deferred-destruction ring and end its child. Nulling currentRemote is
    // not enough on its own: the audio thread can already hold the raw pointer
    // and stay inside processBlockSync for the whole OOP block timeout,
    // reading the child's shared memory. The pointer moves therefore happen
    // with processLock held, and both the disconnect of the connection that
    // just left the audio path and the destruction of the one evicted from the
    // far slot happen after the lock is dropped, so a child teardown never
    // locks the audio path out. The ring still owns the object - only the
    // child process and its shared memory go early.
    void retireRemoteConnection();
   #endif

    // Stashed when restoreFromSavedState fails so a subsequent save
    // round-trips the original blob. Outside the OOP gate because
    // macOS has no OOP impl yet but offline restore is cross-platform.
    std::optional<PluginDescriptor> loadedDescriptor;
    std::optional<PluginDescriptor> offlineDescriptor;
    juce::String offlineLegacyDescriptionXml;
    juce::String offlineStateBase64;
    bool offlineCapturePlaceholder { false };
    juce::String lastKnownStateBase64;
    std::uint64_t lastKnownStateRevision = 0;

   #if JUCE_MAC && DUSKSTUDIO_HAS_OOP_PLUGINS
    // Mac dual-load shell-instance state. Loaded lazily on first editor
    // open; lives independent of ownedRemote (which holds the OOP child
    // connection). outstandingShellWrapper auto-nulls when the wrapper
    // Component destructs, so PluginSlot can detect the editor-closed
    // state without an explicit notification channel.
    PluginInstancePtr shellInstanceForEditor;
    juce::Component::SafePointer<juce::Component> outstandingShellWrapper;

    // Loop breaker: set while a remote-originated change is being
    // applied to the shell instance. The shell parameter listener
    // checks this on entry and skips its outbound setRemoteParam echo
    // when set. Atomic because the listener can fire on whichever
    // thread JUCE pumps it; the mirror-apply path is message-thread,
    // so a release store on entry pairs with the listener's acquire
    // load.
    std::atomic<bool> applyingFromMirror { false };

    class ShellParamListener final : public juce::AudioProcessorParameter::Listener
    {
    public:
        explicit ShellParamListener (PluginSlot& s) noexcept : slot (s) {}
        void parameterValueChanged (int paramIndex, float newValue) override;
        void parameterGestureChanged (int, bool) override {}
    private:
        PluginSlot& slot;
    };
    std::unique_ptr<ShellParamListener> shellParamListener;

    // Called by the ParamChangedSink the parent registered on
    // ownedRemote - runs on the message thread (callAsync marshalled).
    // Sets applyingFromMirror across the setValueNotifyingHost call so
    // the shell listener doesn't bounce the change back.
    void applyShellParamFromChild (int paramIndex, float value01) noexcept;
   #endif

    // SPSC param-write queue. Producer = audio thread (setParamNormalised);
    // Consumer = message thread (timerCallback). Pre-sized at construction
    // so no audio-thread allocation. The capacity is comfortably above the burst
    // size a user can generate by dragging a knob inside a single 30 Hz
    // drain interval (33 ms × 100 Hz controller stream ≈ 3 events; 256
    // gives ~85× headroom for chord-strike-plus-drag scenarios).
    //
    // ParamWrite is a trivial POD so the in-place store on the audio
    // thread is a single 12-byte write + an atomic finishedWrite - no
    // ctor, no dtor, no allocation. loadEpoch is stamped from
    // currentLoadEpoch at push time so the drain can discard entries
    // queued against a now-replaced plugin instance.
    struct ParamWrite
    {
        int           paramIndex = -1;
        float         value      = 0.0f;
        std::uint32_t loadEpoch  = 0;
    };
    static constexpr int kParamFifoCapacity = 256;
    dusk::SpscIndexFifo                      paramFifo { kParamFifoCapacity };
    std::array<ParamWrite, kParamFifoCapacity> paramQueue {};

    // Bumped on every load / unload / restore. Audio thread reads it
    // when stamping a queued ParamWrite; message-thread drain discards
    // any entry whose loadEpoch != currentLoadEpoch (stale, target
    // plugin no longer matches the slot's current instance). Acquire
    // ordering on the audio-thread read pairs with the release fetch_add
    // performed by the message-thread mutators.
    std::atomic<std::uint32_t> currentLoadEpoch { 0 };
    bool drainingParamWrites = false;
    bool capturingState = false;

    void drainPendingParamWrites (bool forCapture);

    // Drains paramFifo on the message thread. Called by dusk::Timer at
    // 30 Hz; cheap when empty (one atomic load + branch).
    void timerCallback() override;

    // A capture may apply same-owner writes after releaseResources parked it.
    void applyParamWriteOnMessageThread (const ParamWrite& pw, bool forCapture) noexcept;
};
} // namespace duskstudio
