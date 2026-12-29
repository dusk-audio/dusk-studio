#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "../foundation/IntDelayLine.h"
#include "../foundation/MidiBuffer.h"
#include "../foundation/PlanarBuffer.h"
#include "../foundation/ProcessedBlock.h"
#include "../foundation/SmoothedValue.h"
#include "../foundation/StereoOversampler.h"
#include "../foundation/TransportPosition.h"
#include "../session/Session.h"
#include "../engine/PluginSlot.h"
#include "../engine/hosting/NativeRestorePolicy.h"
#include "../engine/builtin/NativeBuiltinSlot.h"
#if DUSKSTUDIO_HAS_NATIVE_CLAP
  #include "../engine/clap/NativeClapSlot.h"   // Linux-only native CLAP host
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
  #include "../engine/lv2/NativeLv2Slot.h"     // Linux-only native LV2 host
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
  #include "../engine/vst3/NativeVst3Slot.h"   // Linux-only native VST3 host
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
  #include "../engine/au/NativeAuSlot.h"
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
  #include "../engine/multisample/NativeMultisampleSlot.h"
#endif

#include "CompStageAlign.h"
#include "HardwareInsertSlot.h"
#include "StripGate.h"
#include "TapeReturn.h"

#if DUSKSTUDIO_HAS_DUSK_DSP
  // The strip runs the donor EQ stages inside its own StereoOversampler.
  // Multi-Comp 2 oversamples itself and runs after the wrap.
  #include "ChannelDigitalEq.h"
  #include <dsp/FourKEQDSP.hpp>
  #include "MultiCompStage.h"
#endif

// For the strip's helpers that processAndAccumulate calls once a block: code
// added to its body has slowed the loops of strips that do mix.
#if defined(_MSC_VER)
  #define DUSK_STRIP_NOINLINE __declspec(noinline)
#else
  #define DUSK_STRIP_NOINLINE __attribute__((noinline))
#endif

namespace duskstudio
{
// 4K-style HPF + 4-band EQ + Multi-Comp 2 + per-aux sends + pan +
// fader + SIP gating.
class ChannelStrip
{
public:
    static constexpr int kNumBuses    = ChannelStripParams::kNumBuses;
    static constexpr int kNumAuxSends = ChannelStripParams::kNumAuxSends;

    void prepare (double sampleRate, int blockSize, int oversamplingFactor = 1);
    // Starts the gate, the EQ, the compressor and the insert's bypass from rest
    // at the settings the strip has now, where a block would fade a moved one
    // in. For a take that is to hold them from its first sample. The plug-in in
    // the insert runs on. Message thread, with the callback out; the owner
    // settles the compressor stage.
    void restartChain();
    void bind (const ChannelStripParams& params) noexcept { paramsRef = &params; }

#if DUSKSTUDIO_HAS_DUSK_DSP
    // Hands the strip's EQ, HPF and LPF settings to a 4K EQ core the way the
    // audio thread does at the top of each block, so a test can drive a bare
    // core exactly as a strip does.
    static void pushEqParameters (duskaudio::FourKEQDSP& core, const ChannelStripParams& params) noexcept;
    const duskaudio::SpectrumRing* britEqSpectrum() const noexcept;
    ChannelDigitalEq& getDigitalEq() noexcept { return digitalEq; }
    const ChannelDigitalEq& getDigitalEq() const noexcept { return digitalEq; }
#endif

    // Cross-track Plugin Delay Compensation. The engine's PDC aggregator
    // (AudioEngine::recomputePdc) sets each strip's compensation = the session's
    // deepest track latency minus this track's own, so every track lines up on
    // every route (master / buses / aux). Message thread only. insertLatency is
    // the latency of the track's own insert that n was worked out from: audio
    // on the tape return skips the insert and waits for both.
    static constexpr int kMaxPdcSamples = 16384;   // ~340 ms @ 48k, matches HW insert
    void setPdcCompensationSamples (int n, int insertLatency = 0) noexcept
    {
        pdcTargetSamples.store (std::clamp (n, 0, kMaxPdcSamples), std::memory_order_relaxed);
        // Last, so a reader that takes this one first never pairs it with the
        // compensation from before it.
        pdcInsertSamples.store (std::clamp (insertLatency, 0, kMaxPdcSamples), std::memory_order_release);
    }
    int getPdcCompensationSamples() const noexcept
    {
        return pdcTargetSamples.load (std::memory_order_relaxed);
    }

    // Slot is dormant until a plugin loads - empty strips pay zero RT cost.
    void bindPluginManager (PluginManager& mgr) noexcept { pluginSlot.setManager (mgr); }
    PluginSlot&       getPluginSlot()       noexcept { return pluginSlot; }
    const PluginSlot& getPluginSlot() const noexcept { return pluginSlot; }

    // How far the always-oversampled EQ stage delays the strip's output at the
    // prepared factor, rounded; 0 at 1x. The compressor stage's latency is the
    // engine's, the same on every strip (see setCompStage).
    int getOversamplingLatencySamples() const noexcept { return osLatencySamples; }

    // The strips' compressor stage (see CompStageClock), which the engine
    // rewrites before each block's strip pass; read only inside that pass.
    // Unbound, the stage is off and the compressor never runs.
    void setCompStage (const CompStageBlock* stage) noexcept { compStage = stage; }

#if DUSKSTUDIO_HAS_DUSK_DSP
    // The compressor a block of that width runs, for its editor. Message thread.
    MultiCompStage& getCompressor (bool stereo) noexcept { return stereo ? stereoComp : monoComp; }

    // The width the strip last ran its compressor stage at: 1 mono, 2 stereo,
    // 0 when it has not run since prepare. The track's mode does not settle it:
    // a stereo track whose live R input does not resolve, or whose capture
    // takes one side, runs mono. Any thread.
    int compressorRunWidth() const noexcept { return compRunWidth.load (std::memory_order_relaxed); }

    // The compressor the strip's editor draws, so its meters read the instance
    // the audio thread runs: the one it last ran, or, before it has run, the
    // one the track's mode (trackStereo) calls for. Message thread.
    MultiCompStage& getEditorCompressor (bool trackStereo) noexcept
    {
        const int ran = compressorRunWidth();
        return getCompressor (ran != 0 ? ran == 2 : trackStereo);
    }
#endif
    // The latency of the plug-in the insert runs in plug-in mode: a loaded
    // native or built-in instance, otherwise the JUCE slot's.
    int getInsertPluginLatencySamples() const noexcept;

    // How many samples getLastProcessedMono trails the strip's input: the
    // running insert's latency, the delay compensation the strip applies, the
    // oversampled EQ and the compressor stage's latency. The compensation is
    // the applied one, not a target still waiting for a silence, which a live
    // input may never give it. The stage's is where its 20 ms fade is heading.
    // Audio thread, between blocks.
    int getProcessedLatencySamples() const noexcept;

    // Native CLAP host path (replaces JUCE hosting for this insert when loaded). When
    // a native CLAP is loaded, the insert pass runs through it instead of pluginSlot.
    // Mirrors AuxLaneStrip. Message thread; engine fences load/unload via its gate.
    // Linux-only (DUSKSTUDIO_HAS_NATIVE_CLAP); stubbed elsewhere so callers compile.
    bool isPrepared() const noexcept { return preparedSampleRate > 0.0 && preparedBlockSize > 0; }
    void resetPreparationForScenario() noexcept { preparedSampleRate = 0.0; preparedBlockSize = 0; }
    std::vector<hosting::NativeRestoreFailure> takeNativeRestoreFailures();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    bool loadNativeClap   (const juce::File& path, std::string& errorOut,
                           const juce::String& pluginId = {});
    bool loadNativeClap   (const std::filesystem::path& path, std::string& errorOut,
                           const std::string& pluginId = {});
    void unloadNativeClap() noexcept;
    bool isNativeClapLoaded() const noexcept { return nativeClapSlot.isLoaded(); }
    clap::NativeClapSlot&       getNativeClapSlot()       noexcept { return nativeClapSlot; }
    const clap::NativeClapSlot& getNativeClapSlot() const noexcept { return nativeClapSlot; }
    // Session restore before the engine is prepared: stash {path,state}; prepare() loads it.
    void setPendingNativeClap (std::filesystem::path path, std::vector<uint8_t> state,
                               std::string pluginId = {}) noexcept;
    bool hasPendingNativeClapRestore() const noexcept { return ! pendingClapPath.empty(); }
    // True when the last prepare()-time reactivate / pending-restore load failed. Lets
    // the save path tell "failed restore" (keep the persisted path) from "user removed".
    bool nativeClapReloadFailed() const noexcept { return nativeReloadFailed.load (std::memory_order_relaxed); }
    // Engine session-restore failure: loadNativeClap clears the flag (it treats every
    // call as user-initiated), so a failed RESTORE must re-mark it to keep the refs.
    void markNativeClapRestoreFailed() noexcept { nativeReloadFailed.store (true, std::memory_order_relaxed); }
#else
    bool isNativeClapLoaded() const noexcept { return false; }
    void unloadNativeClap() noexcept {}
    bool nativeClapReloadFailed() const noexcept { return false; }
#endif

    // Native LV2 host path - same contract as the CLAP block above.
#if DUSKSTUDIO_HAS_NATIVE_LV2
    bool loadNativeLv2   (const juce::File& path, std::string& errorOut,
                          const juce::String& pluginId = {});
    bool loadNativeLv2   (const std::filesystem::path& path, std::string& errorOut,
                          const std::string& pluginId = {});
    void unloadNativeLv2() noexcept;
    bool isNativeLv2Loaded() const noexcept { return nativeLv2Slot.isLoaded(); }
    lv2::NativeLv2Slot&       getNativeLv2Slot()       noexcept { return nativeLv2Slot; }
    const lv2::NativeLv2Slot& getNativeLv2Slot() const noexcept { return nativeLv2Slot; }
    void setPendingNativeLv2 (std::filesystem::path path, std::vector<uint8_t> state,
                             std::string pluginId = {},
                             std::filesystem::path stateDir = {}) noexcept;
    void setPendingLv2StateDirectory (const std::filesystem::path& stateDir) { pendingLv2StateDir = stateDir; }
    bool hasPendingNativeLv2Restore() const noexcept { return ! pendingLv2Path.empty(); }
    bool nativeLv2ReloadFailed() const noexcept { return lv2ReloadFailed.load (std::memory_order_relaxed); }
    void markNativeLv2RestoreFailed() noexcept { lv2ReloadFailed.store (true, std::memory_order_relaxed); }
#else
    bool isNativeLv2Loaded() const noexcept { return false; }
    void unloadNativeLv2() noexcept {}
    bool nativeLv2ReloadFailed() const noexcept { return false; }
#endif

    // Native VST3 host path - same contract as the CLAP block above.
#if DUSKSTUDIO_HAS_NATIVE_VST3
    bool loadNativeVst3   (const juce::File& path, std::string& errorOut,
                           const juce::String& pluginId = {});
    bool loadNativeVst3   (const std::filesystem::path& path, std::string& errorOut,
                           const std::string& pluginId = {});
    void unloadNativeVst3() noexcept;
    bool isNativeVst3Loaded() const noexcept { return nativeVst3Slot.isLoaded(); }
    vst3::NativeVst3Slot&       getNativeVst3Slot()       noexcept { return nativeVst3Slot; }
    const vst3::NativeVst3Slot& getNativeVst3Slot() const noexcept { return nativeVst3Slot; }
    void setPendingNativeVst3 (std::filesystem::path path, std::vector<uint8_t> state,
                               std::string pluginId = {}) noexcept;
    bool hasPendingNativeVst3Restore() const noexcept { return ! pendingVst3Path.empty(); }
    bool nativeVst3ReloadFailed() const noexcept { return vst3ReloadFailed.load (std::memory_order_relaxed); }
    void markNativeVst3RestoreFailed() noexcept { vst3ReloadFailed.store (true, std::memory_order_relaxed); }
#else
    bool isNativeVst3Loaded() const noexcept { return false; }
    void unloadNativeVst3() noexcept {}
    bool nativeVst3ReloadFailed() const noexcept { return false; }
#endif

    // Native macOS Audio Unit host path. The identifier is the stable
    // type/subtype/manufacturer triple, not a filesystem path.
#if DUSKSTUDIO_HAS_NATIVE_AU
    bool loadNativeAu (const juce::String& identifier, std::string& errorOut);
    void unloadNativeAu() noexcept;
    bool isNativeAuLoaded() const noexcept { return nativeAuSlot.isLoaded(); }
    au::NativeAuSlot&       getNativeAuSlot()       noexcept { return nativeAuSlot; }
    const au::NativeAuSlot& getNativeAuSlot() const noexcept { return nativeAuSlot; }
    void setPendingNativeAu (const juce::String& identifier,
                             std::vector<uint8_t> state) noexcept;
    bool hasPendingNativeAuRestore() const noexcept { return pendingAuIdentifier.isNotEmpty(); }
    bool nativeAuReloadFailed() const noexcept
        { return auReloadFailed.load (std::memory_order_relaxed); }
    void markNativeAuRestoreFailed() noexcept
        { auReloadFailed.store (true, std::memory_order_relaxed); }
#else
    bool isNativeAuLoaded() const noexcept { return false; }
    void unloadNativeAu() noexcept {}
    bool nativeAuReloadFailed() const noexcept { return false; }
#endif

    // Native multisample instrument (.sfz / .sf2 through sfizz) - same contract as
    // the CLAP block above, one rung below VST3. Instrument-only: it runs on the
    // MIDI-track instrument path, never the effect insert.
#if DUSKSTUDIO_HAS_MULTISAMPLE
    bool loadNativeMultisample   (const juce::File& soundfont, std::string& errorOut);
    void unloadNativeMultisample() noexcept;
    bool isNativeMultisampleLoaded() const noexcept { return nativeMultisampleSlot.isLoaded(); }
    NativeMultisampleSlot&       getNativeMultisampleSlot()       noexcept { return nativeMultisampleSlot; }
    const NativeMultisampleSlot& getNativeMultisampleSlot() const noexcept { return nativeMultisampleSlot; }
    void setPendingNativeMultisample (const juce::File& soundfont,
                                       std::vector<uint8_t> state) noexcept;
    // Two-phase load for a running engine - see NativeMultisampleSlot::prime.
    // primeNativeMultisample runs with NO gate held (it is the expensive half);
    // commitNativeMultisample must run with the audio thread fenced and evicts
    // the other hosts, exactly like loadNativeMultisample does.
    NativeMultisampleSlot::PrimedLoad primeNativeMultisample (
        const juce::File& soundfont, std::string& errorOut,
        const std::vector<uint8_t>* state = nullptr) const;
    bool commitNativeMultisample (NativeMultisampleSlot::PrimedLoad& primed);
    bool nativeMultisampleReloadFailed() const noexcept { return multisampleReloadFailed.load (std::memory_order_relaxed); }
    void markNativeMultisampleRestoreFailed() noexcept { multisampleReloadFailed.store (true, std::memory_order_relaxed); }
    // How often a sample of the strip's soundfonts could not be read when a note
    // needed it, while the strip was heard (setHeard). Any thread; only goes up.
    std::uint32_t soundfontReadFailures() const noexcept { return multisampleReadFailures.load (std::memory_order_relaxed); }
    std::uint32_t soundfontFailuresSinceMark() const noexcept
    {
        return soundfontReadFailures() - multisampleFailuresMark.load (std::memory_order_relaxed);
    }
#else
    bool isNativeMultisampleLoaded() const noexcept { return false; }
    void unloadNativeMultisample() noexcept {}
    bool nativeMultisampleReloadFailed() const noexcept { return false; }
    std::uint32_t soundfontReadFailures() const noexcept { return 0; }
    std::uint32_t soundfontFailuresSinceMark() const noexcept { return 0; }
#endif

    // Counts a block in which the track's regions lost audio their files should
    // have given (PlaybackEngine::BlockRead), if the strip is heard. Engine,
    // audio thread, once setHeard has the block's answer.
    void countTakeFailure() noexcept
    {
        if (heard) takeReadFailures.fetch_add (1, std::memory_order_relaxed);
    }
    std::uint32_t takeFailuresSinceMark() const noexcept
    {
        return takeReadFailures.load (std::memory_order_relaxed) - takeFailuresMark.load (std::memory_order_relaxed);
    }
    // The next block is the first of a render: the soundfont starts it from rest,
    // and soundfontFailuresSinceMark and takeFailuresSinceMark start over, so that
    // the render is not blamed for what was played before it. On the audio thread
    // between blocks, or with the engine detached from it.
    void startRender() noexcept
    {
#if DUSKSTUDIO_HAS_MULTISAMPLE
        if (auto* instrument = nativeMultisampleSlot.getInstance()) instrument->startRender();
        multisampleFailuresMark.store (soundfontReadFailures(), std::memory_order_relaxed);
#endif
        takeFailuresMark.store (takeReadFailures.load (std::memory_order_relaxed), std::memory_order_relaxed);
    }
    // Notes whether the strip has a plug-in that plays, for insertLoss. A
    // render that prepares the engine does so before that, as a plug-in can refuse
    // its rate or block size, and counts one the prepare is to restore. With the
    // engine detached, or without beforePrepare on the audio thread between blocks.
    void expectInsert (bool beforePrepare) noexcept;
    // What has since become of that plug-in, in a block of the strip that was
    // heard (setHeard). Any thread.
    hosting::InsertLoss insertLoss() const noexcept { return insertLost.load (std::memory_order_relaxed); }

    // Built-in unit rung - same contract as the CLAP block above, with a
    // registry id in place of a bundle path. Never compile-gated: the suite
    // ships with the app on every platform.
    bool loadBuiltin (const std::string& unitId, std::string& errorOut);
    void unloadBuiltin() noexcept;
    bool isBuiltinLoaded() const noexcept { return builtinSlot.isLoaded(); }
    builtin::NativeBuiltinSlot&       getBuiltinSlot()       noexcept { return builtinSlot; }
    const builtin::NativeBuiltinSlot& getBuiltinSlot() const noexcept { return builtinSlot; }

    // The block's transport, which the built-in insert hands to a tempo-synced
    // unit. Bound once to engine storage the audio thread rewrites before each
    // block's strip pass; read only inside that pass.
    void setTransport (const dusk::TransportPosition* position) noexcept { transport = position; }
    void setPendingBuiltin (std::string unitId, std::vector<uint8_t> state) noexcept;
    bool hasPendingBuiltinRestore() const noexcept { return ! pendingBuiltinId.empty(); }
    bool builtinReloadFailed() const noexcept
        { return builtinRestoreFailed.load (std::memory_order_relaxed); }
    void markBuiltinRestoreFailed() noexcept
        { builtinRestoreFailed.store (true, std::memory_order_relaxed); }

    bool nativeInsertRestoreFailed() const noexcept
    {
        return nativeClapReloadFailed() || nativeLv2ReloadFailed()
            || nativeVst3ReloadFailed() || nativeAuReloadFailed()
            || nativeMultisampleReloadFailed() || builtinReloadFailed();
    }

    // Whether a native host owns the insert with an instrument loaded (no main
    // audio input - MIDI drives it). Gates the track-mode/unload interplay.
    bool insertIsNativeInstrument() const noexcept
    {
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        if (isNativeClapLoaded()) return nativeClapSlot.isLoadedInstrument();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        if (isNativeLv2Loaded()) return nativeLv2Slot.isLoadedInstrument();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        if (isNativeVst3Loaded()) return nativeVst3Slot.isLoadedInstrument();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        if (isNativeAuLoaded()) return nativeAuSlot.isLoadedInstrument();
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
        if (isNativeMultisampleLoaded()) return nativeMultisampleSlot.isLoadedInstrument();
#endif
        if (isBuiltinLoaded()) return builtinSlot.isLoadedInstrument();
        return false;
    }

    // MIDI Learn: last-touched parameter of whichever host owns the insert
    // (same precedence as the audio chain); -1 when empty or untouched.
    int insertLastTouchedParamIndex() const noexcept
    {
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        if (isNativeClapLoaded()) return nativeClapSlot.lastTouchedParamIndex();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        if (isNativeLv2Loaded()) return nativeLv2Slot.lastTouchedParamIndex();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        if (isNativeVst3Loaded()) return nativeVst3Slot.lastTouchedParamIndex();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        if (isNativeAuLoaded()) return nativeAuSlot.lastTouchedParamIndex();
#endif
        if (isBuiltinLoaded()) return builtinSlot.lastTouchedParamIndex();
        return pluginSlot.getLastTouchedParamIndex();
    }

    // Hardware vs plugin insert: one runs per block, chosen by
    // insertMode + 20 ms crossfade gate.
    void bindHardwareInsert (const HardwareInsertParams& params) noexcept;
    HardwareInsertSlot&       getHardwareInsertSlot()       noexcept { return hardwareSlot; }
    const HardwareInsertSlot& getHardwareInsertSlot() const noexcept { return hardwareSlot; }

    enum InsertMode : int { kInsertEmpty = 0, kInsertPlugin = 1, kInsertHardware = 2 };

    // Message thread writes; audio thread reads with acquire and starts
    // a 20 ms crossfade.
    std::atomic<int> insertMode { kInsertPlugin };

    // Engine, audio thread, before each block: fixes the insertMode the next
    // block acts on, so a change landing while the block waits for a worker
    // lane cannot reach it. Without a latch the block reads insertMode itself.
    void latchInsertRequest() noexcept
    {
        latchedInsertRequest = insertMode.load (std::memory_order_acquire);
    }

    // Whether the next block may run the hardware insert, whose send adds
    // into device outputs other strips share, so the block has to run on the
    // audio thread. True while the hardware insert is requested, and while the
    // crossfade out of it still runs it after the request has moved on.
    // Audio thread, between blocks.
    bool mayRunHardwareInsert() const noexcept
    {
        return blockInsertRequest() == kInsertHardware || activeInsertMode == kInsertHardware;
    }

    // The insert mode running now, which trails insertMode by the crossfade.
    // Whoever runs the strip's blocks, between them.
    int getActiveInsertMode() const noexcept { return activeInsertMode; }

    // Engine sets true when the recorder will read getLastProcessedMono
    // this block (armed && recording && printEffects). False allows the
    // strip to skip DSP when also passByGate==false.
    void setNeedsProcessedMono (bool needed) noexcept { needsProcessedMono = needed; }

    // The next block's tape return: audio that goes around the insert, gate,
    // EQ and compressor, and how much of what they put out is heard beside it.
    // It runs sample for sample with inL / inR, and it is heard, keys other
    // compressors and is frozen as the chain's output is; getLastProcessedMono
    // never holds it. A strip with no input plays none. Engine, audio thread,
    // before the block, which takes it; without a call the block has none.
    void setTapeReturn (const TapeReturn::Block& block) noexcept { tapeBlock = block; }

    // The next block does not cut into a sound, so the strip starts it at its
    // settings instead of fading it in. Engine, audio thread, before the block.
    void skipFadeIn() noexcept { restedInMix = true; }

    float getCurrentGrDb() const noexcept { return currentGrDb.load (std::memory_order_relaxed); }

    // Post-fader / post-pan output peak (dB) for this block - the track's
    // contribution to the mix, regardless of bus/master routing. The strip
    // meter shows this during playback (switches to the pre-fader input meter
    // when the track is input-monitoring). -100 = silent / skipped.
    float getOutLDb() const noexcept { return currentOutLDb.load (std::memory_order_relaxed); }
    float getOutRDb() const noexcept { return currentOutRDb.load (std::memory_order_relaxed); }

    // Valid for lastProcessedSamples samples after the most recent
    // processAndAccumulate. nullptr if no DSP ran this block.
    const float* getLastProcessedMono() const noexcept { return lastProcessedPtr; }
    // nullptr in mono mode - callers wanting stereo print must check.
    const float* getLastProcessedR() const noexcept { return lastProcessedR; }
    int getLastProcessedSamples() const noexcept { return lastProcessedSamples; }
    // The strip skipped its compressor and mix after the tail settled. A
    // loaded insert still ran, as did any EQ needed to check its noise floor.
    bool chainRestedLastBlock() const noexcept { return chainRested; }

    // inR == nullptr for mono. isMidi=true sources audio from the loaded
    // instrument plugin, ignoring inL/inR; trackMidi carries per-track
    // filtered events. Accumulates post-fader into masterL/R when not
    // bus-routed, into busL/R[N] for each assigned bus, into auxLaneL/R[N]
    // at auxSendDb[N], pre- or post-fader per auxSendPreFader[N].
    //
    // deviceInputs/Outputs are forwarded to the hardware-insert slot.
    // Defaulted to null so non-engine callers (tests) still compile.
    void processAndAccumulate (const float* inL,
                               const float* inR,
                               juce::MidiBuffer& trackMidi,
                               bool  isMidi,
                               float* masterL, float* masterR,
                               const std::array<float*, kNumBuses>& busL,
                               const std::array<float*, kNumBuses>& busR,
                               const std::array<float*, kNumAuxSends>& auxLaneL,
                               const std::array<float*, kNumAuxSends>& auxLaneR,
                               int numSamples,
                               bool passByGate,
                               const float* const* deviceInputs  = nullptr,
                               int   numDeviceInputs             = 0,
                               float* const*       deviceOutputs = nullptr,
                               int   numDeviceOutputs            = 0,
                               bool  isFrozen                    = false) noexcept;

    // Whether processAndAccumulate, called next with these arguments, runs the
    // strip's chain rather than returning on its no-input, not-passing or
    // asleep paths. A scheduling hint for the engine's worker pool only: the
    // block decides again for itself, so a wrong answer costs time and nothing
    // else. Audio thread, between blocks.
    bool willRunChain (const float* inL, const float* inR, bool isMidi,
                       int numSamples, bool passByGate, bool isFrozen) const noexcept;

    // Track freeze. When a frozen track plays back, inL/inR carry the
    // pre-rendered (instrument + EQ + comp) audio, so the strip skips the
    // instrument plugin and the EQ/comp stage (they're baked into the WAV)
    // but keeps PDC + fader/pan/sends live. Pass isFrozen=true above.
    //
    // setFreezeCapture points the strip at a stereo scratch the offline
    // freeze render reads each block: after the EQ/comp stage (pre-fader),
    // srcL/srcR are copied there. nullptr (the default) disables the tap, so
    // it costs nothing on the live path. Message thread only, set while the
    // engine is detached for the offline render - never during live audio.
    void setFreezeCapture (float* l, float* r) noexcept { freezeCapL = l; freezeCapR = r; }
    bool isFreezeCapturing() const noexcept { return freezeCapL != nullptr && freezeCapR != nullptr; }

    // setStemCapture points the strip at a stereo scratch the stems render
    // reads each block: the post-fader / post-pan output (the track's full
    // wet contribution, BEFORE the master-vs-bus routing split) is
    // accumulated there. The caller clears the scratch each block, so a
    // strip whose processing is skipped leaves silence. Message thread;
    // atomic (unlike the freeze tap) because a REALTIME bounce arms it while
    // the live callback is running.
    void setStemCapture (float* l, float* r) noexcept
    {
        // R first: the audio thread gates on L, so L's release-store publishes R.
        stemCapR.store (r, std::memory_order_relaxed);
        stemCapL.store (l, std::memory_order_release);
    }

    // The compressor's external key (ChannelStripParams::compKeySource), as
    // the engine resolves it each block (keyrouting::Routing). setKeySource
    // names the strip whose key this one reads, null when it keys itself;
    // that strip runs its block first. setKeyTapWanted says a strip or a bus
    // reads this one's key this block, so it runs its chain while muted or
    // soloed out too: the key is taken before the mute. Engine, audio thread,
    // before the block.
    void setKeySource (const ChannelStrip* source) noexcept { keySourceStrip = source; }
    void setKeyTapWanted (bool wanted) noexcept { keyTapWanted = wanted; }
    // Says the strip is in the mix, is printed or keys a compressor that is
    // heard this block. Engine, audio thread, before the block.
    void setHeard (bool isHeard) noexcept { heard = isHeard; }
    // Whether what the strip puts out can sound in the mix or in a stem of its
    // own, given the buses and aux returns that are in the mix. Only routes and
    // mutes count: a fader that is down is a level. Audio thread, once the
    // block's sends are routed.
    bool outputReachesMix (const std::array<bool, kNumBuses>& busIn,
                           const std::array<bool, kNumAuxSends>& auxIn) const noexcept;

    // The delays keyrouting::delaysFor gives this strip: `compensation` joins
    // its delay compensation ahead of the EQ, `pre` is the part of it that
    // keeps its key in time, and `post` delays its output after its key is
    // taken. Any thread; each length changes only once what it holds has
    // drained, as the compensation does.
    void setKeyDelays (int compensation, int pre, int post) noexcept
    {
        keyCompTarget.store (std::clamp (compensation, 0, kMaxPdcSamples), std::memory_order_relaxed);
        keyPreTarget.store (std::clamp (pre, 0, kMaxPdcSamples), std::memory_order_relaxed);
        keyPostTarget.store (std::clamp (post, 0, kMaxPdcSamples), std::memory_order_relaxed);
    }
    // The delay a freeze render's capture carries ahead of the EQ. None for a
    // compressor keyed from itself: the delay compensation only lines tracks
    // up. A keyed one keeps all of it, which lines it up with its key, whose
    // source the render compensates as it plays. Any thread.
    int getFreezeCaptureDelaySamples() const noexcept
    {
        if (keyPreTarget.load (std::memory_order_relaxed) <= 0) return 0;
        return getPdcCompensationSamples() + keyCompTarget.load (std::memory_order_relaxed);
    }

    // What this strip's block published as its key: its signal after its
    // insert, EQ and compressor, before its key delay, fader, pan, mute and
    // solo, for a strip it keys; the same after its key delay, in time with
    // every strip's output, for a bus. Null when the block published none (no
    // input, a rest, no chain run), which reads as a silent key. R is L on a
    // mono strip. Valid from the end of this strip's block to the start of
    // its next.
    const float* keyTapL() const noexcept { return keyOutL; }
    const float* keyTapR() const noexcept { return keyOutR; }
    const float* busKeyTapL() const noexcept { return busKeyOutL; }
    const float* busKeyTapR() const noexcept { return busKeyOutR; }
    int keyTapSamples() const noexcept { return keyOutSamples; }

    // Whether the insert stopped being fed MIDI (the track left MIDI mode or
    // froze) and has not run since, so it may still hold notes whose note-offs
    // went nowhere. Run without MIDI, the strip hands it the hanging reset
    // itself; fed MIDI again, it relies on the engine sending the reset in the
    // block's MIDI. Audio thread, read between blocks.
    bool owesMidiReset() const noexcept { return insertOwesMidiReset; }

private:
    bool hasLoadedMidiConsumer() const noexcept;
    // A loaded slot the effect insert path runs: every host but multisample.
    bool hasLoadedEffectMidiConsumer() const noexcept;
    // The owed reset as the MIDI for an insert run without the track's MIDI,
    // or null when none is owed. Settles the debt; call only where a slot runs.
    const dusk::MidiBuffer* takeOwedMidiReset() noexcept;
    // pluginMidiScratch holding `events`, or nothing when null.
    void fillPluginMidiScratch (const dusk::MidiBuffer* events) noexcept;

    // The gate on this block, at the session's settings. A null `left` is a
    // block of silence a resting chain hands over no buffer for: the gate goes
    // on through it, so the next phrase meets it where a running chain would.
    void runGate (float* left, float* right, int numSamples) noexcept;

    const ChannelStripParams* paramsRef = nullptr;
    StripGate noiseGate;
    dusk::audio::SmoothedValue<float> faderGain  { 0.0f };
    dusk::audio::SmoothedValue<float> panGainL   { 0.7071f };
    dusk::audio::SmoothedValue<float> panGainR   { 0.7071f };
    // Binary bus routing smoothed 0..1 to avoid clicks on toggle.
    std::array<dusk::audio::SmoothedValue<float>, kNumBuses> busGain;
    std::array<dusk::audio::SmoothedValue<float>, kNumAuxSends> auxSendGain;
    // Sampled at the top of processAndAccumulate so the inner loop
    // avoids per-sample atomic loads.
    std::array<bool, kNumAuxSends> auxSendPre {};

    std::vector<float> tempMono;

    // 2-channel even on mono so a mid-session mono->stereo flip doesn't
    // fault on missing filter / envelope state.
    dusk::audio::PlanarBuffer tempStereoBuffer;

    // Per-strip Dusk Studio-side oversampler wrapping the EQ. The donor EQ's
    // always-on console saturation aliases hard at native rate; the wrap moves
    // it to the oversampled rate so the half-band FIRs band-limit it before
    // downsampling. One StereoOversampler serves both track widths: mono feeds
    // channel 0 with a silent channel 1 (osMonoScratchR) and processes only
    // channel 0 - the wasted R half-band FIR runs on silence, but avoids
    // doubling the EQ work a duplicate-mono approach would incur, and no
    // mono-only primitive exists.
    dusk::audio::StereoOversampler oversampler;
    std::vector<float> osMonoScratchR;
    int oversampleFactor = 1;    // 1 / 2 / 4

    // Sits between phase invert and the EQ stage.
    PluginSlot pluginSlot;
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    clap::NativeClapSlot nativeClapSlot;   // native CLAP alternative to pluginSlot
    std::atomic<bool>    nativeReloadFailed { false };   // prepare()-time reactivate/restore failed
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    lv2::NativeLv2Slot nativeLv2Slot;      // native LV2 alternative to pluginSlot
    std::atomic<bool>  lv2ReloadFailed { false };
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    vst3::NativeVst3Slot nativeVst3Slot;   // native VST3 alternative to pluginSlot
    std::atomic<bool>    vst3ReloadFailed { false };
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    au::NativeAuSlot nativeAuSlot;
    std::atomic<bool> auReloadFailed { false };
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    NativeMultisampleSlot nativeMultisampleSlot;
    std::atomic<bool>     multisampleReloadFailed { false };
    std::atomic<std::uint32_t> multisampleReadFailures { 0 };
    std::atomic<std::uint32_t> multisampleFailuresMark { 0 };
#endif
    builtin::NativeBuiltinSlot builtinSlot;
    std::atomic<bool>          builtinRestoreFailed { false };
    const dusk::TransportPosition* transport = nullptr;
    HardwareInsertSlot hardwareSlot;
    std::vector<hosting::NativeRestoreFailure> nativeRestoreFailures;

    // Stashed in prepare() so loadNativeClap / pending-restore can (re)activate at spec.
    double preparedSampleRate = 0.0;
    int    preparedBlockSize  = 0;
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    std::filesystem::path pendingClapPath;    // session-restore load consummated by prepare()
    std::string           pendingClapPluginId;
    std::vector<uint8_t>  pendingClapState;
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    std::filesystem::path pendingLv2Path;
    std::string           pendingLv2PluginId;
    std::vector<uint8_t>  pendingLv2State;
    std::filesystem::path pendingLv2StateDir;
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    std::filesystem::path pendingVst3Path;
    std::string           pendingVst3PluginId;
    std::vector<uint8_t>  pendingVst3State;
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    juce::String         pendingAuIdentifier;
    std::vector<uint8_t> pendingAuState;
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    juce::String         pendingMultisamplePath;
    std::vector<uint8_t> pendingMultisampleState;
#endif
    std::string          pendingBuiltinId;
    std::vector<uint8_t> pendingBuiltinState;

    // activeInsertMode = what we're currently running; insertMode = what
    // the UI wants. Mismatch triggers ramp-out / swap / ramp-in.
    int activeInsertMode = kInsertPlugin;
    // latchInsertRequest's insertMode for the next block, -1 when none.
    int latchedInsertRequest = -1;
    int blockInsertRequest() const noexcept
    {
        return latchedInsertRequest >= 0 ? latchedInsertRequest
                                         : insertMode.load (std::memory_order_acquire);
    }
    dusk::audio::SmoothedValue<float> activeInsertGain;

    std::vector<float> insertScratchL;
    std::vector<float> insertScratchR;
    std::vector<float> insertDryHistoryL;
    std::vector<float> insertDryHistoryR;
    int insertDryWrite = 0;
    bool insertDryHistoryActive = false;
    int insertDrySource = 0;
    int insertDryLatency = 0;
    // Weight of the latency-aligned dry against the undelayed one in the
    // insert gate's dry input. It only ever moves by ramp, and a mode flip
    // waits for it to reach zero, so the dry never changes its delay at a
    // weight the gate lets through. insertDryFilled counts the history samples
    // written since it last held nothing worth replaying.
    dusk::audio::SmoothedValue<float> insertDryAlign;
    int insertDryFilled = 0;
    bool insertDryAlignWanted = false;
    void resetInsertDryHistory() noexcept;
    void discardInsertDryHistory() noexcept;
    void alignInsertDry (int numSamples, bool mono, int latency) noexcept;
    void followInsertDry (int numSamples, bool mono,
                          const std::optional<dusk::ProcessedBlock>& rendered) noexcept;

    // PDC compensation delay (post-insert / pre-EQ). Two single-channel lines
    // mirror the HardwareInsertSlot dry-delay pattern. The delay length only
    // re-latches once the line has drained to silence (pdcSilentRun >= the
    // currently-applied length) so a latency change never clicks. pdcApplied /
    // pdcSilentRun are audio-thread-only; pdcTargetSamples is the cross-thread
    // setpoint.
    dusk::audio::IntDelayLine pdcDelayL;
    dusk::audio::IntDelayLine pdcDelayR;
    std::atomic<int> pdcTargetSamples { 0 };
    std::atomic<int> pdcInsertSamples { 0 };   // the insert latency it was worked out from
    int          pdcAppliedSamples = 0;
    std::int64_t  pdcSilentRun = 0;
    void relatchPdcIfDrained (float blockPeakAbs, int numSamples) noexcept;
    void drainPdcForSkip() noexcept;
    bool silentTailActive = false;
    bool chainRested = false;
    // The strip rested in the mix last block, or skipFadeIn: nothing was
    // sounding, so the next sound starts at the level the gains are set to.
    bool restedInMix = false;
    std::int64_t silentTailInputSamples = 0;
    int silentTailQuietSamples = 0;
    int silentTailHoldSamples = 0;
    // Silent-tail samples the compressor has run released (see
    // MultiCompStage::released); it rests once this reaches its settle.
    int silentTailCompSamples = 0;
    void restartSilentTail() noexcept;
    // The silent tail still has blocks to run before the chain may rest:
    // the drain, the quiet hold, or the compressor's release and settle.
    bool silentTailOwed() const noexcept;
    // The running compressor has settings it has not taken in.
    bool compressorSettingsMoved() const noexcept;
    DUSK_STRIP_NOINLINE void countCompressorTail (int numSamples) noexcept;

    // Rounded group delay for PDC / frozen alignment. Twice this bounds the
    // full FIR support that the silent-source drain must let through.
    static constexpr int kMaxOsLatency = 32;
    int          osLatencySamples = 0;

    // A frozen track skips the oversampled EQ/comp, so without this its audio
    // would lead the live strips by the oversampler's latency. The freeze
    // render trims that latency from the WAV; playback puts back the amount the
    // live path has at the current factor.
    dusk::audio::IntDelayLine frozenAlignL;
    dusk::audio::IntDelayLine frozenAlignR;

    // Empty buffer for the channel insert plugin; PluginSlot's
    // processBlock requires a MidiBuffer& even when the insert is an
    // effect. Held as member so the audio thread never default-constructs.
    juce::MidiBuffer pluginMidiScratch;

    // Native hosts consume dusk::MidiBuffer; the JUCE PluginSlot
    // path keeps juce::MidiBuffer. This bridges the instrument block's MIDI into
    // dusk once per block. Pre-sized in prepare() so the refill never allocates.
    dusk::MidiBuffer nativeMidiScratch;

    // Whether last block fed the insert MIDI, and the reset that is owed since
    // it stopped (owesMidiReset). Audio thread; they travel with the strip
    // when its track moves.
    bool insertFedMidi = false;
    bool insertOwesMidiReset = false;

#if DUSKSTUDIO_HAS_DUSK_DSP
    duskaudio::FourKEQDSP eq;
    std::atomic<bool> britSpectrumActive { false };
    bool wroteBritSpectrum = false;
    ChannelDigitalEq digitalEq;
    dusk::audio::PlanarBuffer eqTransitionScratch;
    dusk::audio::SmoothedValue<float> digitalEqMix;
    bool eqModeInitialized = false;
    // On false->true we eq.reset() so a disabled-then-re-enabled EQ
    // doesn't emit a transient from stale filter history.
    bool prevEqEnabled { true };

    // memcmp against last block - only push the EQ setters when a field
    // changed, skipping the biquad recompute when no knob moved. Plain-float
    // struct (no padding) value-init to zero so memcmp is byte-reliable, and
    // so a bypassed EQ's flat defaults (all bands 0 dB, filters off) are the
    // literal zero image.
    // A filter's *Dial above 0 is a format-7 dial it plays through the core's
    // dial API instead of its Hz (LegacyEqDial). A band's frequency is its
    // marking, always played through the dial API.
    struct EqSnapshot
    {
        float hpfEnabled = 0, hpfFreq = 0, hpfDial = 0, lpfEnabled = 0, lpfFreq = 0, lpfDial = 0;
        float lfGain = 0, lfFreq = 0, lfBell = 0;
        float lmGain = 0, lmFreq = 0, lmQ = 0;
        float hmGain = 0, hmFreq = 0, hmQ = 0;
        float hfGain = 0, hfFreq = 0, hfBell = 0;
        float eqType = 0, saturation = 0, inputGain = 0, outputGain = 0;
    };
    static_assert (sizeof (EqSnapshot) == 22 * sizeof (float), "EqSnapshot must stay padding-free for memcmp");
    EqSnapshot lastEqParams {};
    static EqSnapshot eqSnapshotFor (const ChannelStripParams& params, bool eqEnabled) noexcept;
    static void applyEqSnapshot (duskaudio::FourKEQDSP& core, const EqSnapshot& p) noexcept;
    void updateEqParameters (bool eqEnabled) noexcept;
    // What prepare does for the strip from its EQ on.
    void prepareChain (int oversamplingFactor);
    // See ChannelStripParams::printedTakesOnly.
    bool eqCoreStandsAside (bool eqEnabled) const noexcept;
    void runEq (float* left, float* right, int numSamples) noexcept;
    void processEqBlock (float* left, float* right, int numSamples) noexcept;

    // The strip's width can change from one block to the next (a track's mode
    // or its R input moves without a re-prepare), so it holds a compressor for
    // each and runs the one the block's width calls for: a mono track pays for
    // one channel. The other keeps its settings and catches up on the
    // parameters when it next runs.
    MultiCompStage monoComp   { CompStage::Strip };
    MultiCompStage stereoComp { CompStage::Strip };
    // The compressor stage on L (and R on a stereo block) in place: this
    // block's width's compressor when engaged, the stage's plain delay when
    // not, nothing while the stage's latency is off.
    DUSK_STRIP_NOINLINE void runCompressor (float* L, float* R, int numSamples, bool engaged,
                                            const float* keyL, const float* keyR) noexcept;
    // The compressor of the width the strip last ran.
    const MultiCompStage& runningCompressor() const noexcept;
#endif
    CompStageAlign compAlign;
    const CompStageBlock* compStage = nullptr;
    const CompStageBlock& compStageBlock() const noexcept;

    // The external key. keySourceStrip and keyTapWanted are the engine's for
    // the block; keyOut* what this block published (keyTapL).
    const ChannelStrip* keySourceStrip = nullptr;
    bool keyTapWanted = false;
    bool heard = true;
    std::atomic<std::uint32_t> takeReadFailures { 0 };
    std::atomic<std::uint32_t> takeFailuresMark { 0 };
    // Whether `ask` says yes for one of the slots an insert can be loaded in.
    template <typename Ask> bool anyInsert (Ask&& ask) const noexcept;
    bool insertPlays() const noexcept;
    bool insertRestorePending() const noexcept;
    // Audio thread, once the strip's plug-in has had the block and left what it
    // made of it in `left` and `right`. One that is still there but did not play
    // it is lost only if that cut something off: what the block gave it to play,
    // or the sound its last block ended with.
    template <typename HadInput>
    void noteInsertPlayed (HadInput&& hadInput, const float* left, const float* right, int numSamples) noexcept;
    // Files that a plug-in started just now did not find, for the user to be told of
    // and for insertLoss.
    void noteFilesGone (std::string pluginName, const std::vector<std::string>& files);
    bool insertExpected = false;
    bool insertSounding = false;
    bool insertLacksFiles = false;
    std::atomic<hosting::InsertLoss> insertLost { hosting::InsertLoss::none };
    const float* keyOutL = nullptr;
    const float* keyOutR = nullptr;
    const float* busKeyOutL = nullptr;
    const float* busKeyOutR = nullptr;
    int keyOutSamples = 0;
    // What a keyed strip feeds its compressor when its source published no
    // key: silence, never its own input.
    std::vector<float> silentKey;
    // The key taken ahead of the key delay, which runs in place.
    std::vector<float> keyTapCopyL, keyTapCopyR;
    std::atomic<int> keyCompTarget { 0 };
    std::atomic<int> keyPreTarget { 0 };
    std::atomic<int> keyPostTarget { 0 };
    dusk::audio::IntDelayLine keyPostL;
    dusk::audio::IntDelayLine keyPostR;
    int keyPostApplied = 0;
    std::int64_t keyPostSilentRun = 0;
    // The source's key for this block into keyL / keyR (silentKey when it
    // published none); true when it is silent.
    DUSK_STRIP_NOINLINE bool readKey (int numSamples, const float*& keyL, const float*& keyR) const noexcept;
    // Publishes the block's key from the compressor's output (R null on a
    // mono block) and runs the key delay on it in place.
    DUSK_STRIP_NOINLINE void publishKey (float* L, float* R, int numSamples) noexcept;
    void clearKeyDelay() noexcept;
    TapeReturn tapeReturn;
    TapeReturn::Block tapeBlock;
    // The delays the return plays at: insert, compensation and key together,
    // and the key delay after them.
    int tapePathSamples = 0;
    int tapeKeyPost = 0;
    // The bus key with the return added; the strip key's goes to keyTapCopy.
    std::vector<float> busKeyCopyL, busKeyCopyR;
    // The latency of the insert in that mode, and the compressor stage's
    // where its fade is heading.
    int insertLatencySamples (int mode) const noexcept;
    int compStageLatencySamples() const noexcept;
    // Something other than the mix reads what the chain makes of the next
    // block, or a plug-in in it has to run, so the chain runs unheard.
    // `mode` is the insert mode the block runs at, `req` the one asked for.
    bool chainWantedUnheard (bool isMidi, int mode, int req) const noexcept;
    // One block of a chain that is neither heard nor wanted: it does not run.
    // Its delays, filters and compressor start from rest when it next does; an
    // insert goes on from where it was, as it does on a strip that was muted.
    DUSK_STRIP_NOINLINE void restShutChain (int numSamples) noexcept;
    // Puts the return beside the chain's output: in the keys the block
    // published and in what the freeze tap and the fader get, srcL / srcR.
    DUSK_STRIP_NOINLINE void joinTapeReturn (const float*& srcL, const float*& srcR, bool isMidi,
                                             int numSamples) noexcept;
    // Input-silent samples the strip must still run before its output has
    // settled: the PDC delay, the oversampler's full FIR support and the
    // compressor stage's tail.
    std::int64_t silentTailDrainSamples() const noexcept;
    // One block of the silent-tail count: true once the source has been
    // silent for the tail's drain, the output quiet for the hold and a running
    // compressor released and settled, when the chain rests. Leaves the gain
    // smoothers where they are.
    bool silentTailSettled (bool sourceSilent, int numSamples, bool eqRuns, bool passing) noexcept;

    std::atomic<float> currentGrDb { 0.0f };
#if DUSKSTUDIO_HAS_DUSK_DSP
    std::atomic<int> compRunWidth { 0 };
#endif
    std::atomic<float> currentOutLDb { -100.0f };
    std::atomic<float> currentOutRDb { -100.0f };
    const float* lastProcessedPtr = nullptr;
    const float* lastProcessedR   = nullptr;
    int          lastProcessedSamples = 0;
    bool         needsProcessedMono = false;

    // Pre-fader capture destinations for the offline freeze render (see
    // setFreezeCapture). nullptr on the live path.
    float* freezeCapL = nullptr;
    float* freezeCapR = nullptr;

    // Post-fader capture destinations for the stems render (see
    // setStemCapture). nullptr when no stems bounce is running.
    std::atomic<float*> stemCapL { nullptr };
    std::atomic<float*> stemCapR { nullptr };

    // `passing` false leaves the fader and send gains on the ramp to zero
    // parkGainSmoothers gave them. `afterRest`, the gains take their settings
    // at once: a ramp would only fade in the attack of the next sound.
    void updateGainTargets (bool passing, bool afterRest) noexcept;
    // Ramps the fader and aux-send gains toward zero across a block the strip
    // does not mix, one skip per smoother, so the next block it mixes fades in
    // from where the ramp got to. The bus gains are its route, which stays put:
    // the buses' sends are post-fader, so the fader fades them too.
    DUSK_STRIP_NOINLINE void parkGainSmoothers (int numSamples) noexcept;
};
} // namespace duskstudio

#undef DUSK_STRIP_NOINLINE
