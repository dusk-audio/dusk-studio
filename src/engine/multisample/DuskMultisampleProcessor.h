#pragma once

#include <juce_core/juce_core.h>

#include "MultisampleBundle.h"
#include "../hosting/INativeInstance.h"
#include "../../foundation/SpinLock.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio
{
// Native Multisample instrument: a hosting::INativeInstance that loads
// .sfz / .sf2 files and renders them through the vendored sfizz engine.
// Lives in src/engine/multisample/ alongside the SFZ/SF2 -> sfizz adapters.
//
// Lifetime: created on the message thread by NativeMultisampleSlot, which
// fences load / unload with the engine process gate exactly like the CLAP,
// LV2 and VST3 rungs.
class DuskMultisampleProcessor final : public hosting::INativeInstance
{
public:
    DuskMultisampleProcessor();
    ~DuskMultisampleProcessor() override;

    // NativeInsertSlot construction hook: load the bundle's soundfont. The
    // multisample rung has exactly one plugin per bundle, so pluginId is unused.
    bool create (const MultisampleBundle& bundle, const std::string& pluginId,
                 std::string& errorOut, bool preserveExistingError = false);

    // hosting::INativeInstance.
    const hosting::PortLayout& portLayout() const noexcept override { return layout; }
    bool activate (double sampleRate, int maxBlockFrames, std::string& errorOut) override;
    void deactivate() override;
    bool reactivate (double sampleRate, int maxBlockFrames, std::string& errorOut) override;
    bool isActive() const noexcept override { return active.load (std::memory_order_acquire); }
    void processBlock (const hosting::PortBuffers& io) noexcept override;
    bool lastBlockFailed() const noexcept override { return blockFailed; }
    bool saveState (std::vector<uint8_t>& out) const override;
    bool loadState (const std::vector<uint8_t>& in) override;
    bool loadStateWithResolvedFile (const std::vector<uint8_t>& in,
                                    const std::filesystem::path& resolvedFile);
    int  getLatencySamples() const noexcept override { return 0; }

    // Load an .sfz file synchronously on the message thread. Returns
    // true + clears errorMessage on success.
    bool loadSfzFile (const juce::File& sfz, std::string& errorMessage);

    // Load an .sf2 (SoundFont 2) file. Converts the requested preset to SFZ
    // + extracted WAVs (Sf2Reader + Sf2ToSfz) and plays it through the
    // vendored sfizz engine - no fluidsynth dependency. Caches preset
    // display metadata for the editor's program switcher.
    bool loadSf2File (const juce::File& sf2, std::string& errorMessage,
                      int initialPresetIndex = 0);

    // Switch the retained SF2 reference to another preset (re-converts + reloads).
    // No-op error when the retained reference isn't an SF2.
    bool loadSf2Preset (int presetIndex, std::string& errorMessage);

    struct Sf2PresetInfo
    {
        std::string name;
        int sourceIndex { 0 };
        int bank        { 0 };
        int program     { 0 };
    };

    // Sorted for display by bank/program. sourceIndex remains the preset's
    // original PHDR position, which is the stable ID used for loading and
    // session persistence. Hands back a snapshot, not a reference: a background
    // load clears + rebuilds sf2Presets on the loader thread, so a caller
    // holding a reference could see it realloc mid-iteration. Empty while a load
    // is pending (matches getNumRegions / getControlCcLabels /
    // getControlImagePath).
    std::vector<Sf2PresetInfo> getSf2Presets() const
    {
        if (isLoadPending()) return {};
        const juce::ScopedLock sl (sf2PresetsLock);
        return sf2Presets;
    }
    int getSf2PresetIndex() const noexcept { return sf2PresetIndex.load (std::memory_order_relaxed); }

    // True if a soundfont path is retained. Used by editor UI to show
    // "(no file)" vs the file name and keep Reload available after failure.
    bool hasLoadedFile() const noexcept { return loadedFilePath.isNotEmpty(); }
    bool hasLoadedRuntime() const noexcept
    {
        return runtimeLoaded.load (std::memory_order_acquire);
    }
    const juce::String& getLoadedFilePath() const noexcept { return loadedFilePath; }

    // Number of regions that have a sample to play. A failure before sfizz is
    // touched retains the previous count; destructive failures return 0.
    int getNumRegions() const noexcept;

    // The files the soundfont names and could not be loaded with: samples and
    // included SFZ files. A note that needs one counts as a failed read, which
    // stops a render, until playWithoutMissingFiles or the next load. Empty once
    // the user has agreed to that, and while a load is pending. Message thread.
    std::vector<std::string> getMissingFiles() const;
    void playWithoutMissingFiles();
    // The first few of them and how many more, for one line of text.
    static std::string nameFiles (const std::vector<std::string>& files);

    // How often, since it was last asked, a note was cut short or left out because
    // a sample file could not be read when it was needed or had not been loaded
    // with the soundfont. Any thread.
    std::uint32_t takeFailedSampleReads() noexcept
    {
        return failedSampleReads.exchange (0, std::memory_order_relaxed);
    }
    // The next block is the first of a render: it cuts off what still sounds and lets
    // go of the keys that are down, and takeFailedSampleReads leaves out what failed
    // before it, reads that no block has counted yet among them. Any thread.
    void startRender() noexcept { renderStarts.store (true, std::memory_order_release); }

    // Reload the retained soundfont path from disk. No-op when no path is
    // retained. Returns true on success.
    bool reloadCurrentFile (std::string& errorMessage);

    using LoadCompletion = std::function<void (bool, std::string)>;
    using ReplacementCompletion = LoadCompletion;
    using ReplacementLoader = std::function<void (std::filesystem::path, int,
                                                  ReplacementCompletion)>;
    // Message thread. An engine-owned loader primes a replacement while this
    // occupant keeps playing. Without one, standalone users retain the local worker.
    void setReplacementLoader (ReplacementLoader loader) { replacementLoader = std::move (loader); }
    void loadFileAsync (const juce::File& file, LoadCompletion onDone);
    void loadSf2PresetAsync (int presetIndex, LoadCompletion onDone);
    bool isLoadPending() const noexcept
    {
        return loadPending.load (std::memory_order_relaxed);
    }

    // Message thread. Join any in-flight background load. Call this BEFORE the
    // engine's process gate parks the audio thread on an unload: the slot's
    // teardown joins loadPool in the destructor, and a GM-bank load takes
    // seconds - parking the audio thread across it is an audible stall.
    void cancelPendingLoads();
    void drainPendingLoadsForReplacement();

    // Thread-safe copy of the persisted soundfont path, empty after Clear.
    // loadedFilePath itself is written by the loader thread, so JUCE's String
    // refcount must not be shared across the hand-off; this hands back an
    // independent std::string taken under a lock. Never reflects an in-flight
    // load - the shared value only advances once a load has succeeded.
    std::string getLoadedPathSnapshot() const;

    // Drop the runtime soundfont and its persisted reference. After this call
    // the processor renders silence; subsequent loadSfzFile / loadState can replace it.
    void clearLoadedFile();

    // Polyphony change. Per sfizz.h, sfizz_set_num_voices is marked
    // OFF - "cannot be invoked while a thread is calling RT
    // functions". setPolyphony() runs on the message thread (editor
    // / state-load callers), pauses sfizz briefly, applies, then
    // resumes. The Overrides atom is updated so saveState
    // sees the latest value.
    void setPolyphony (int newPolyphony);

    // Surfaces the most-recent error from loadState / loadSfzFile when
    // called from the deserialiser. Editor polls it so a missing-file
    // restore shows "(file not found)" instead of silent emptiness.
    // Cleared when a load succeeds with every file it needs; one that some are
    // missing from names them here.
    std::string getLastLoadError() const { return lastLoadError; }

    // Override parameters. Phase 1 v1: master volume, master tune,
    // polyphony cap. Phase 2 widens to ADSR + filter + LFO overrides
    // wired through sfizz's CC automation surface. UI mutates via
    // relaxed atomic stores; processBlock loads each value once at
    // block top + applies via the sfizz API.
    struct Overrides
    {
        std::atomic<float> masterVolDb     { 0.0f };   // -60..+12 dB
        std::atomic<float> masterTuneCents { 0.0f };   // -100..+100
        std::atomic<int>   polyphony       { 64 };     // 1..256
    };
    Overrides& getOverrides() noexcept { return overrides; }
    const Overrides& getOverrides() const noexcept { return overrides; }

    // High-definition CC control (drives ARIA custom-UI widgets)
    // setHDCC is called from the message thread (editor widget drag);
    // it caches the value and flags the CC lock-free, and the audio thread
    // pushes the cached value to sfizz_hold_hdcc at block top. Repeated sets
    // between two blocks collapse - sfizz sees only the newest value.
    // cc is 0..kNumHdcc-1 (sfizz's extended CC space). normValue 0..1.
    static constexpr int kNumHdcc = 512;
    void  setHDCC (int cc, float normValue);
    // Last value set for this CC, or -1 if never set (widget then uses
    // its own default). Read on the message thread by the editor.
    float getHDCC (int cc) const noexcept;

    // Threads that may hang at once on freeing synths whose sample files do not answer.
    static constexpr int kMaxSynthFreeingThreads = 4;

   #if defined(DUSKSTUDIO_TESTS)
    // Observes successful sfizz_hold_hdcc dispatches at block top. Kept out
    // of production builds; tests use it to verify the coalescer without
    // reaching through the sfizz pimpl.
    using HdccDispatchObserverForTest = void (*) (void*, int, float);
    void setHdccDispatchObserverForTest (void* context,
                                         HdccDispatchObserverForTest observer) noexcept
    {
        hdccDispatchObserverContext = context;
        hdccDispatchObserver = observer;
    }

    // Cleared or destroyed instruments whose synths still wait for their reads.
    static int synthsBeingFreedForTest() noexcept;
    static int synthFreeingThreadsForTest() noexcept;
    // Failed reads as the synth has them, counted by a block or not.
    unsigned synthFailedReadsForTest() const noexcept;
   #endif

    // Control-block metadata for the stock auto-skin (non-ARIA SFZ that
    // declares `image=` + `label_cc&`). Queried via sfizz's messaging
    // API. Message-thread only.
    //   getControlImagePath -> resolved absolute path of <control> image=,
    //                          or an empty path when none / not loaded.
    //   getControlCcLabels  -> (cc number, label) pairs from label_cc&.
    std::filesystem::path getControlImagePath() const;
    std::vector<std::pair<int, std::string>> getControlCcLabels() const;

private:
    bool loadStateImpl (const std::vector<uint8_t>& in,
                        const std::filesystem::path* resolvedFile);
    ReplacementCompletion makeLoadCompletion (LoadCompletion onDone);
    ReplacementLoader replacementLoader;
    // Convert + load one preset of an SF2 through sfizz. Initial file loads
    // defer state publication until their new preset metadata is committed;
    // direct preset switches publish immediately.
    bool applySf2Preset (const juce::File& sf2, int presetIndex,
                          std::string& errorMessage, bool publishState = true);
    void clearRuntimeState (bool preservePresetMetadata = false);

    hosting::PortLayout layout;
    std::atomic<bool>   active { false };

    // The activate() block size, so processBlock can reject a block sfizz was
    // never sized for. Published INSIDE the sfizz render lock alongside
    // sfizz_set_samples_per_block and read by the audio thread under the same
    // lock, so the guard can never see a size sfizz has not applied yet.
    std::atomic<int> currentBlockSize { 512 };
    double currentSampleRate = 0.0;   // guarded by sfizzLock; 0 until activate()
    unsigned synthFailedReads = 0;    // guarded by sfizzLock; the current synth's own count
    std::atomic<std::uint32_t> failedSampleReads { 0 };
    std::atomic<bool> renderStarts { false };
    // Distinguishes a retained retry path from an instrument sfizz still holds.
    std::atomic<bool> runtimeLoaded { false };
    juce::String loadedFilePath;     // retained across failed loads

    // Cross-thread persisted path + SF2 preset snapshot. State saves read the
    // pair atomically so a loader cannot publish a new path with an old preset.
    // Never touched by the audio thread, so a plain mutex is fine.
    mutable std::mutex loadedPathLock;
    std::string        loadedPathShared;
    int                persistedSf2PresetIndex { -1 };
    void publishLoadedState (const juce::String& path, int presetIndex);
    std::pair<std::string, int> getPersistedStateSnapshot() const;
    // Takes sfizz's list of missing files over after a load that worked and says
    // what is missing, or nothing. Under sfizzLock.
    std::string noteMissingFiles();
    std::vector<std::string> missingFiles;
    // Set by the UI, applied by the next block; a load takes it back.
    std::atomic<bool> leaveMissingFilesOut { false };
    std::string lastLoadError;      // most recent loadState / load failure
    Overrides overrides;

    // SF2 program switcher state: display metadata + active source index.
    // sf2PresetsLock guards every replacement of the vector against the
    // snapshot getSf2Presets() copies out on the message thread.
    std::vector<Sf2PresetInfo> sf2Presets;
    juce::CriticalSection      sf2PresetsLock;
    // Written by the loader thread, read by the editor timer - atomic so the
    // int itself can't tear (the presets vector has its own lock).
    std::atomic<int>           sf2PresetIndex { -1 };

    // CC control plumbing. ccCache holds the last value the UI set per
    // CC (-1 = unset) for read-back + state save. ccDirty flags which of
    // those the audio thread has still to hand to sfizz, which reads the
    // value back out of the cache at drain time: a knob moved faster than
    // the block rate collapses onto its newest value instead of settling
    // sfizz on a stale one the cache and the UI disagree with.
    static constexpr int kCcDirtyWords = (kNumHdcc + 63) / 64;
    std::array<std::atomic<float>, kNumHdcc>              ccCache;
    std::array<std::atomic<std::uint64_t>, kCcDirtyWords> ccDirty {};

   #if defined(DUSKSTUDIO_TESTS)
    void* hdccDispatchObserverContext { nullptr };
    HdccDispatchObserverForTest hdccDispatchObserver { nullptr };
   #endif

    // Cached "last applied" override values so processBlock only
    // hits sfizz's setter when the user has actually moved a knob.
    // sfizz internally takes a sample-rate lock on volume change;
    // skipping the no-op path avoids that on every block.
    float lastAppliedVolDb     { 0.0f };
    float lastAppliedTuneCents { 0.0f };
    int   lastAppliedPolyphony { 64 };

    // Serialises sfizz mutations (load/unload/voice-count) against
    // processBlock: when a mutator holds it, a live block passes in silence and
    // one of an offline render waits (PluginSlot's prepare<->process pattern).
    mutable dusk::SpinLock sfizzLock;
    bool blockFailed = false;   // audio thread

    // sfizz handle owned via pimpl so the public header doesn't drag
    // in sfizz.h (keeps compile time + ABI surface clean). The .cpp
    // owns the sfizz_synth_t*.
    struct Impl;
    std::unique_ptr<Impl> impl;

    // The destructor joins loadPool before freeing impl->synth (a running load
    // still dereferences it). Declared after impl so member teardown can't
    // invert that order either.
    std::atomic<bool> loadPending { false };
    // Bumped by cancelPendingLoads. A job that was already running when
    // removeAllJobs returned still posts its completion; the captured
    // generation lets that completion recognise it has been disowned instead
    // of clearing a LATER load's pending flag and firing a stale onDone.
    std::atomic<std::uint64_t> loadGeneration { 0 };
    juce::ThreadPool  loadPool { 1 };

    // A background load's completion is posted via dusk::callAsync,
    // which outlives the pool job the destructor joins. The queued callback
    // guards on this token so it no-ops if the processor was destroyed before
    // it ran (destruction + the callback are both message-thread, so the weak
    // ref's clear/get never race).
    JUCE_DECLARE_WEAK_REFERENCEABLE (DuskMultisampleProcessor)
};
} // namespace duskstudio
