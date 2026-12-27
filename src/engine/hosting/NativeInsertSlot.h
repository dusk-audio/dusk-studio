#pragma once

#include "../../foundation/MidiBuffer.h"
#include "../../foundation/ProcessedBlock.h"
#include "../MidiPanic.h"

#include "InsertAdapter.h"
#include "SpscRing.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio::hosting
{
// One insert slot backed by a native plugin host: owns the bundle + the instance,
// loads / prepares / processes / unloads a plugin, and exposes the live instance
// so the UI can attach a native editor that shares it (one instance for audio +
// editor). Traits bind a format:
//
//   using Bundle / Instance;                  // Instance implements INativeInstance
//   static constexpr const char* bundleNoun;  // load-error prefix ("bundle"/"module")
//   static bool pickPlugin (const Bundle&, const std::string& requestedId,
//                           std::string& idOut, std::string& errorOut);
//     - empty requestedId: the format's default (first effect); non-empty: honour
//       it when the bundle advertises it, else fail (a renamed/removed class must
//       not silently load a different plugin).
//
// load / unload / state are message-thread; processStereo is the audio path and
// reads a lock-free `ready` flag so it no-ops cleanly when empty.
//
// Concurrency: a load / unload while the audio thread might be mid-process must be
// fenced by the engine's process gate (suspend -> silent buffers -> swap -> resume);
// the slot itself only guards the steady state via the acquire/release `ready` flag.
template <typename Traits>
class NativeInsertSlot
{
public:
    using Bundle   = typename Traits::Bundle;
    using Instance = typename Traits::Instance;

    NativeInsertSlot() { owedResetMidi.reserveBytes (kOwedResetMidiBytes); }

    // Message thread: load the bundle at `path` and instantiate `pluginId` (empty =
    // the format's default pick - the first effect), replacing any prior load.
    // False (+ errorOut) on failure.
    bool load (const std::filesystem::path& path, double sampleRate, int maxBlock,
               std::string& errorOut, const std::string& pluginId = {})
    {
        unload();
        bindingRing.clear();   // writes queued against the previous occupant

        auto b = std::make_unique<Bundle>();
        std::string err;
        if (! b->load (path.u8string(), err))
        { errorOut = std::string (Traits::bundleNoun) + ": " + err; return false; }

        std::string pickedId;
        if (! Traits::pickPlugin (*b, pluginId, pickedId, errorOut))
            return false;

        auto inst = std::make_unique<Instance>();
        if (! inst->create (*b, pickedId, err))
        { errorOut = "create: " + err; return false; }
        if (! inst->activate (sampleRate, maxBlock, err))
        { errorOut = "activate: " + err; return false; }

        // Publish only after both are fully built; the audio thread's acquire-load
        // of `ready` pairs with this release so it never sees a half-built instance.
        owesMidiReset = false;
        bundle     = std::move (b);
        instance   = std::move (inst);
        adapter.prepare (instance->portLayout(), maxBlock);   // size the fold scratch
        loadedPath     = path.u8string();
        loadedPluginId = pickedId;
        gen.fetch_add (1, std::memory_order_relaxed);
        bringOnline (maxBlock);
        return true;
    }

    // Message thread: what a UI that built an editor over the live instance
    // registers, so the editor is destroyed while the instance it dereferences
    // is still there. It runs from unload(), and from the unload inside a
    // replacing load(), which is every path that frees the instance - a call
    // site cannot forget it. Held weakly and dropped once it has run: an owner
    // that has gone takes its hook with it, and the next editor brings its own.
    void setInstanceReleaseHook (std::weak_ptr<std::function<void()>> hook) noexcept
    {
        instanceRelease = std::move (hook);
    }

    void unload()
    {
        releaseAttachedEditor();
        processingOnline.store (false, std::memory_order_release);
        ready.store (false, std::memory_order_release);
        gen.fetch_add (1, std::memory_order_relaxed);
        instance.reset();   // destroy the plugin first - its vtables live in the bundle
        bundle.reset();     // then unload the .so / world backing them
        loadedPath.clear();
        loadedPluginId.clear();
    }

    // Re-activate the loaded instance at a new sample-rate / block-size WITHOUT a
    // full reload, so an open editor and the plugin's state survive (formats whose
    // instance can't renegotiate in place re-instantiate internally and carry the
    // state across). No-op (false) when nothing is loaded. Caller fences the audio
    // thread via the engine process gate.
    bool reactivate (double sampleRate, int maxBlock, std::string& errorOut)
    {
        if (instance == nullptr) { errorOut = "no instance"; return false; }
        // `ready`/`instance` are unchanged across the call; the audio thread (fenced
        // by the engine gate) sees active==false mid-swap and no-ops, then resumes.
        const bool restored = instance->reactivate (sampleRate, maxBlock, errorOut);
        // A format may successfully rebuild its live instance but fail to carry
        // its state. Keep the adapter in step with that active replacement even
        // while reporting the partial failure to the caller.
        if (instance->isActive())
        {
            adapter.prepare (instance->portLayout(), maxBlock);
            maxProcessFrames.store (maxBlock, std::memory_order_release);
            historyResetPending.store (true, std::memory_order_release);
        }
        if (restored)
            processingOnline.store (true, std::memory_order_release);
        return restored;
    }

    // Keep an instance available to its native editor and state serializer,
    // while making its audio path an offline slot, after a failed reactivation
    // or for a plug-in that keeps asking to be restarted; unloading here can
    // destroy it under live GUI handles. A later successful reactivate() clears it.
    void quarantineAfterFailedReactivation() noexcept
    {
        processingOnline.store (false, std::memory_order_release);
    }

    bool isProcessingOnline() const noexcept
    {
        return processingOnline.load (std::memory_order_acquire);
    }

    bool hasActiveInstance() const noexcept
    {
        return instance != nullptr && instance->isActive();
    }

    // App shutdown: release the instance + bundle WITHOUT destroying (u-he plugins
    // hang in deactivate/destroy/dlclose). The process is exiting; the OS reclaims it.
    void leakForShutdown() noexcept
    {
        processingOnline.store (false, std::memory_order_release);
        ready.store (false, std::memory_order_release);
        gen.fetch_add (1, std::memory_order_relaxed);
        if (instance != nullptr)
            instance->stopHelperThreads();
        (void) instance.release();
        (void) bundle.release();
        loadedPath.clear();
        loadedPluginId.clear();
    }

    bool isLoaded() const noexcept { return ready.load (std::memory_order_acquire); }
    const std::string& getPath() const noexcept { return loadedPath; }
    // The instantiated plugin's id within its bundle (class UID / URI / CLAP id) -
    // resolved even when load() defaulted, so sessions persist the actual pick.
    const std::string& getPluginId() const noexcept { return loadedPluginId; }

    // Audio thread (the engine callback, as a render starts and ends): whether
    // the blocks that follow are an offline render, and that render's cancel
    // flag. See PortBuffers::offlineRender.
    void setOfflineRender (bool offline, const std::atomic<bool>* renderCancelled) noexcept
    {
        offlineCancel.store (renderCancelled, std::memory_order_relaxed);
        offlineRender.store (offline, std::memory_order_release);
    }

    // Bypass: processStereo passes audio through untouched (the plugin stays loaded).
    void setBypassed (bool b) noexcept { bypassed.store (b, std::memory_order_relaxed); }
    bool isBypassed()   const noexcept { return bypassed.load (std::memory_order_relaxed); }
    // Whether a loaded plug-in plays the slot's blocks, rather than being
    // bypassed or taken offline. Any thread.
    bool plays() const noexcept { return isLoaded() && isProcessingOnline() && ! isBypassed(); }
    // Audio thread, after a block: whether a plug-in that plays() did not play it.
    bool lastBlockFailed() const noexcept { return blockFailed && isLoaded(); }

    // The effective latency of the audio path. Bypassed and quarantined slots
    // pass dry audio without delay, so PDC must treat them as zero-latency.
    int getLatencySamples() const noexcept
    {
        if (! ready.load (std::memory_order_acquire)
            || ! processingOnline.load (std::memory_order_acquire)
            || bypassed.load (std::memory_order_relaxed)
            || instance == nullptr)
            return 0;
        return instance->getLatencySamples();
    }

    // Message thread: serialise / restore the loaded plugin's state for session
    // persistence. No-op (false) when nothing is loaded.
    bool saveState (std::vector<uint8_t>& out) const
    { return instance != nullptr && instance->saveState (out); }
    bool loadState (const std::vector<uint8_t>& in)
    { return instance != nullptr && instance->loadState (in); }

    // Message thread; bypass and quarantine do not change the state owner.
    std::uint64_t stateRevision() const noexcept
    { return instance != nullptr ? instance->stateRevision() : 0; }

    // Message thread, with the engine's process gate held. Applies the slot's
    // queued MIDI-binding writes, then hands every write still queued for the
    // plug-in to it. A capture calls this first, then samples stateRevision(),
    // then saveState(), so the revision it records covers the blob exactly.
    // False when the plug-in could not take every queued write.
    bool flushPendingWrites()
    {
        drainQueuedParamBindings();
        return instance == nullptr || instance->flushPendingWrites();
    }

    // Whether the loaded plugin is an instrument (no main audio input - the
    // block's MIDI drives it and its output IS the signal).
    bool isLoadedInstrument() const noexcept
    { return isLoaded() && instance != nullptr && instance->portLayout().isInstrument; }

    // Audio thread: process stereo through the plugin, via the InsertAdapter ->
    // INativeInstance::processBlock. Clears the outputs + returns when no plugin
    // is loaded; passes audio through when bypassed. midiIn feeds instruments
    // and MIDI-driven effects, transport a tempo-synced plugin (both null ok).
    // Returns the rendered block's timing, or no value for a fallback.
    std::optional<dusk::ProcessedBlock> processStereo (const float* inL, const float* inR,
                        float* outL, float* outR, int numFrames,
                        const dusk::MidiBuffer* midiIn = nullptr,
                        const dusk::TransportPosition* transport = nullptr) noexcept
    {
        auto clearOutputs = [&]
        {
            if (numFrames <= 0) return;
            const size_t n = sizeof (float) * (size_t) numFrames;
            if (outL != nullptr) std::memset (outL, 0, n);
            if (outR != nullptr) std::memset (outR, 0, n);
        };

        blockFailed = false;
        if (! ready.load (std::memory_order_acquire) || instance == nullptr
            || inL == nullptr)
        {
            clearOutputs();
            return std::nullopt;
        }

        if (numFrames <= 0) return std::nullopt;
        const size_t n = sizeof (float) * (size_t) numFrames;

        // A quarantined effect is an offline insert, not a channel mute: fall
        // back to dry audio automatically. Instruments receive silent dry
        // input, so they remain silent. Explicit bypass uses the same path and
        // remains available even when a failed activation left the instance
        // inactive.
        if (! processingOnline.load (std::memory_order_acquire)
            || bypassed.load (std::memory_order_relaxed))
        {
            // MIDI that never reaches the plug-in may hold the note-off for a
            // key it is sounding, so it owes the hanging reset when it runs.
            if (midiIn != nullptr && ! midiIn->isEmpty())
                owesMidiReset = true;
            // Passthrough - copy in->out (a no-op when called in-place).
            if (outL != nullptr && outL != inL) std::memcpy (outL, inL, n);
            const float* r = (inR != nullptr) ? inR : inL;
            if (outR != nullptr && outR != r)   std::memcpy (outR, r, n);
            return std::nullopt;
        }

        // A momentarily inactive instance (mid-reactivate, fenced by the
        // engine gate) is a silent no-op until its caller either succeeds or
        // quarantines it into the dry fallback above.
        if (! instance->isActive())
        {
            clearOutputs();
            blockFailed = true;
            return std::nullopt;
        }

        // The adapter needs both output buffers to process in place; a missing one
        // is the same silent no-op as an empty slot.
        if (outL == nullptr || outR == nullptr)
        {
            clearOutputs();
            return std::nullopt;
        }

        // The InsertAdapter processes in place, so stage the input into the output
        // buffers first (a no-op for the in-place call sites where out == in).
        if (outL != inL) std::memcpy (outL, inL, n);
        const float* r = (inR != nullptr) ? inR : inL;
        if (outR != r)  std::memcpy (outR, r, n);

        blockFailed = numFrames > maxProcessFrames.load (std::memory_order_acquire);
        if (blockFailed) return std::nullopt;
        const int blockLatency = adapter.outputChannels() > 0 ? instance->getLatencySamples() : 0;
        adapter.process (*instance, outL, outR, numFrames,
                         nullptr, nullptr, settleOwedReset (midiIn), transport,
                         offlineRender.load (std::memory_order_acquire),
                         offlineCancel.load (std::memory_order_relaxed));
        if (adapter.outputChannels() == 0) return std::nullopt;
        blockFailed = instance->lastBlockFailed();
        return dusk::ProcessedBlock { blockLatency,
            historyResetPending.exchange (false, std::memory_order_acq_rel) };
    }

    // UI: the live instance for editor attach (nullptr when not loaded).
    Instance* getInstance() noexcept
        { return ready.load (std::memory_order_acquire) ? instance.get() : nullptr; }

    // Bumped on every load / unload. An attached editor pairs this with the
    // instance pointer it was built against: a reload can place the successor at
    // the address the previous instance was freed from, which the pointer alone
    // cannot tell apart. Identity only - it gates no audio read, so relaxed.
    std::uint64_t generation() const noexcept { return gen.load (std::memory_order_relaxed); }

    // MIDI-binding parameter writes
    // The MIDI apply loop runs on the AUDIO thread, but the instances' param
    // rings are single-producer (message thread: host sets + editor edits), so
    // a binding can't push there directly. Same inversion as PluginSlot: the
    // audio thread queues {paramIndex, 0..1 fraction} here, and the engine's
    // message-thread drain timer applies it through the format's param surface
    // (which then queues back UI->RT - one drain tick of extra latency, same as
    // the JUCE slot's bindings).

    // Audio thread. Full => drop (only under a pathological controller flood).
    void queueParamBinding (uint32_t paramIndex, float frac) noexcept
    { bindingRing.push ({ paramIndex, frac }); }

    // Message thread (engine drain timer). No-op when unloaded or the format
    // has no parameter surface.
    void drainQueuedParamBindings()
    {
        if (! isLoaded()) { bindingRing.clear(); return; }
        bindingRing.drain ([this] (const ParamBinding& b)
                           { applyParamBinding (b.paramIndex, b.frac); });
    }

    virtual ~NativeInsertSlot() = default;

protected:
    // The last step of every path that installs a new instance, so none can
    // forget a part: processStereo drops every block longer than the published
    // limit, and a slot that never published one drops them all.
    void bringOnline (int maxBlock) noexcept
    {
        maxProcessFrames.store (maxBlock, std::memory_order_release);
        historyResetPending.store (true, std::memory_order_release);
        processingOnline.store (true, std::memory_order_release);
        ready.store (true, std::memory_order_release);
    }

    // The block's MIDI, behind the hanging reset when one is owed. The reset
    // always goes; the block's own events go with it when they fit whole.
    const dusk::MidiBuffer* settleOwedReset (const dusk::MidiBuffer* midiIn) noexcept
    {
        if (! owesMidiReset) return midiIn;
        owesMidiReset = false;
        owedResetMidi.clear();
        midi::emitHangingReset (owedResetMidi, 0);
        if (midiIn != nullptr)
            for (const auto meta : *midiIn)
                if (! owedResetMidi.addEvent (meta.data, meta.numBytes, meta.samplePosition))
                {
                    owedResetMidi.clear();
                    midi::emitHangingReset (owedResetMidi, 0);
                    break;
                }
        return &owedResetMidi;
    }

    // Exchanged before the call, so a hook that unloads again cannot recurse
    // and a spent registration cannot fire against the next occupant.
    void releaseAttachedEditor()
    {
        if (instance == nullptr)
            return;
        auto hook = std::exchange (instanceRelease, {}).lock();
        if (hook != nullptr && *hook)
            (*hook)();
    }

    // Format hook: map paramIndex + 0..1 fraction onto the instance's parameter
    // surface (message thread). Default: format has no parameters - drop.
    virtual void applyParamBinding (uint32_t /*paramIndex*/, float /*frac*/) {}
    // bundle declared first so it is destroyed LAST - the instance's vtables live
    // in the bundle's .so / world.
    std::unique_ptr<Bundle>   bundle;
    std::unique_ptr<Instance> instance;
    // Folds the mixer's stereo insert onto the plugin's negotiated layout. Prepared
    // on load / reactivate; owns its own scratch (no plugin refs, teardown order-free).
    InsertAdapter     adapter;
    std::atomic<bool>          ready    { false };
    std::atomic<bool>          processingOnline { false };
    std::atomic<bool>          bypassed { false };
    bool                       blockFailed = false;   // audio thread
    // Audio thread, and the message thread with the engine gate holding it out.
    static constexpr std::size_t kOwedResetMidiBytes = 4096;
    bool                       owesMidiReset = false;
    dusk::MidiBuffer           owedResetMidi;
    std::atomic<bool>          offlineRender { false };
    std::atomic<const std::atomic<bool>*> offlineCancel { nullptr };
    std::atomic<std::uint64_t> gen      { 0 };
    std::string       loadedPath;
    std::string       loadedPluginId;
    std::weak_ptr<std::function<void()>> instanceRelease;

private:
    struct ParamBinding { uint32_t paramIndex; float frac; };
    SpscRing<ParamBinding, 256> bindingRing;
    std::atomic<int> maxProcessFrames { 0 };
    std::atomic<bool> historyResetPending { true };
};
} // namespace duskstudio::hosting
