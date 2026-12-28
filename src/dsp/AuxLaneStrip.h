#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <filesystem>
#include <string>
#include <vector>
#include "../foundation/SmoothedValue.h"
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
#include "HardwareInsertSlot.h"

namespace duskstudio
{
// AUX return lane. Hosts up to AuxLaneParams::kMaxLanePlugins slots in
// series + return-level gain + stereo meters. Lane input is the
// per-channel send accumulation; this processes in place and
// AudioEngine sums into master after the bus pass.
// Lighter than BusStrip (no EQ / no comp / no pan) - the plugin is the
// EQ / comp / character on a return.
class AuxLaneStrip
{
public:
    static constexpr int kMaxPlugins = AuxLaneParams::kMaxLanePlugins;

    AuxLaneStrip() = default;

    void prepare (double sampleRate, int blockSize);
    void bind (const AuxLaneParams& params) noexcept { paramsRef = &params; }

    void bindPluginManager (PluginManager& mgr) noexcept
    {
        for (auto& s : slots) s.setManager (mgr);
    }

    PluginSlot&       getPluginSlot (int idx)       noexcept { jassert (idx >= 0 && idx < kMaxPlugins); return slots[(size_t) idx]; }
    const PluginSlot& getPluginSlot (int idx) const noexcept { jassert (idx >= 0 && idx < kMaxPlugins); return slots[(size_t) idx]; }

    // Plugin vs Hardware vs empty per slot; mode flips crossfade
    // through activeInsertGain[slotIdx] over ~20 ms.
    void bindHardwareInsert (int slotIdx, const HardwareInsertParams& params) noexcept;
    HardwareInsertSlot&       getHardwareInsertSlot (int idx)       noexcept { jassert (idx >= 0 && idx < kMaxPlugins); return hardwareSlots[(size_t) idx]; }
    const HardwareInsertSlot& getHardwareInsertSlot (int idx) const noexcept { jassert (idx >= 0 && idx < kMaxPlugins); return hardwareSlots[(size_t) idx]; }

    // Native CLAP host path. When a slot's native CLAP is loaded, processStereoBlock
    // routes the kInsertPlugin pass through it INSTEAD of the JUCE PluginSlot - this
    // is the JUCE-hosting replacement (see docs/archive/native-clap-host-plan.md). Empty by
    // default, so a lane with no native CLAP behaves exactly as before. Message thread.
    bool isPrepared() const noexcept { return preparedSampleRate > 0.0 && preparedBlockSize > 0; }
    void resetPreparationForScenario() noexcept { preparedSampleRate = 0.0; preparedBlockSize = 0; }
    std::vector<hosting::NativeRestoreFailure> takeNativeRestoreFailures();

    // Linux-only native CLAP host (DUSKSTUDIO_HAS_NATIVE_CLAP); stubbed elsewhere so the
    // bool/void API still compiles. getNativeClapSlot returns a clap type -> Linux-only.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    bool loadNativeClap   (int slotIdx, const juce::File& path, std::string& errorOut,
                           const juce::String& pluginId = {});
    void unloadNativeClap (int slotIdx) noexcept;
    bool isNativeClapLoaded (int slotIdx) const noexcept { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return nativeClapSlots[(size_t) slotIdx].isLoaded(); }
    clap::NativeClapSlot&       getNativeClapSlot (int idx)       noexcept { jassert (idx >= 0 && idx < kMaxPlugins); return nativeClapSlots[(size_t) idx]; }
    const clap::NativeClapSlot& getNativeClapSlot (int idx) const noexcept { jassert (idx >= 0 && idx < kMaxPlugins); return nativeClapSlots[(size_t) idx]; }

    // Session restore: load() needs the sample rate, but consumePluginStateAfterLoad
    // can run before the engine is prepared. Stash the saved {path, state}; prepare()
    // loads it once the SR is known. (When already prepared, the engine loads directly
    // and never calls this.)
    void setPendingNativeClap (int slotIdx, const juce::File& path, std::vector<uint8_t> state,
                               const juce::String& pluginId = {}) noexcept;
    bool hasPendingNativeClapRestore (int slotIdx) const noexcept
        { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return pendingClapPath[(size_t) slotIdx].isNotEmpty(); }

    // True when a sample-rate re-prepare reload of a loaded native CLAP failed (the
    // slot is now empty). The UI reads this to report which lane lost its plugin.
    bool nativeClapReloadFailed (int slotIdx) const noexcept { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return nativeReloadFailed[(size_t) slotIdx].load (std::memory_order_relaxed); }
    // See ChannelStrip::markNativeClapRestoreFailed - re-marks a failed engine restore.
    void markNativeClapRestoreFailed (int slotIdx) noexcept { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); nativeReloadFailed[(size_t) slotIdx].store (true, std::memory_order_relaxed); }
#else
    bool isNativeClapLoaded (int) const noexcept { return false; }
    void unloadNativeClap (int) noexcept {}
    bool nativeClapReloadFailed (int) const noexcept { return false; }
#endif

    // Native macOS Audio Unit host path - same slot contract, with a registry
    // identifier in place of a bundle path.
#if DUSKSTUDIO_HAS_NATIVE_AU
    bool loadNativeAu (int slotIdx, const juce::String& identifier,
                       std::string& errorOut);
    void unloadNativeAu (int slotIdx) noexcept;
    bool isNativeAuLoaded (int slotIdx) const noexcept
        { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return nativeAuSlots[(size_t) slotIdx].isLoaded(); }
    au::NativeAuSlot& getNativeAuSlot (int idx) noexcept
        { jassert (idx >= 0 && idx < kMaxPlugins); return nativeAuSlots[(size_t) idx]; }
    const au::NativeAuSlot& getNativeAuSlot (int idx) const noexcept
        { jassert (idx >= 0 && idx < kMaxPlugins); return nativeAuSlots[(size_t) idx]; }
    void setPendingNativeAu (int slotIdx, const juce::String& identifier,
                             std::vector<uint8_t> state) noexcept;
    bool hasPendingNativeAuRestore (int slotIdx) const noexcept
        { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return pendingAuIdentifier[(size_t) slotIdx].isNotEmpty(); }
    bool nativeAuReloadFailed (int slotIdx) const noexcept
        { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return auReloadFailed[(size_t) slotIdx].load (std::memory_order_relaxed); }
    void markNativeAuRestoreFailed (int slotIdx) noexcept
        { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); auReloadFailed[(size_t) slotIdx].store (true, std::memory_order_relaxed); }
#else
    bool isNativeAuLoaded (int) const noexcept { return false; }
    void unloadNativeAu (int) noexcept {}
    bool nativeAuReloadFailed (int) const noexcept { return false; }
#endif

    // Native LV2 host path - same contract as the CLAP block above.
#if DUSKSTUDIO_HAS_NATIVE_LV2
    bool loadNativeLv2   (int slotIdx, const juce::File& path, std::string& errorOut,
                          const juce::String& pluginId = {});
    bool loadNativeLv2   (int slotIdx, const std::filesystem::path& path, std::string& errorOut,
                          const std::string& pluginId = {});
    void unloadNativeLv2 (int slotIdx) noexcept;
    bool isNativeLv2Loaded (int slotIdx) const noexcept { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return nativeLv2Slots[(size_t) slotIdx].isLoaded(); }
    lv2::NativeLv2Slot&       getNativeLv2Slot (int idx)       noexcept { jassert (idx >= 0 && idx < kMaxPlugins); return nativeLv2Slots[(size_t) idx]; }
    const lv2::NativeLv2Slot& getNativeLv2Slot (int idx) const noexcept { jassert (idx >= 0 && idx < kMaxPlugins); return nativeLv2Slots[(size_t) idx]; }
    void setPendingNativeLv2 (int slotIdx, std::filesystem::path path, std::vector<uint8_t> state,
                             std::string pluginId = {},
                             std::filesystem::path stateDir = {}) noexcept;
    void setPendingLv2StateDirectory (int slot, const std::filesystem::path& stateDir)
        { pendingLv2StateDir[(size_t) slot] = stateDir; }
    bool hasPendingNativeLv2Restore (int slotIdx) const noexcept
        { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return ! pendingLv2Path[(size_t) slotIdx].empty(); }
    bool nativeLv2ReloadFailed (int slotIdx) const noexcept { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return lv2ReloadFailed[(size_t) slotIdx].load (std::memory_order_relaxed); }
    void markNativeLv2RestoreFailed (int slotIdx) noexcept { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); lv2ReloadFailed[(size_t) slotIdx].store (true, std::memory_order_relaxed); }
#else
    bool isNativeLv2Loaded (int) const noexcept { return false; }
    void unloadNativeLv2 (int) noexcept {}
    bool nativeLv2ReloadFailed (int) const noexcept { return false; }
#endif

    // Native VST3 host path - same contract as the CLAP block above.
#if DUSKSTUDIO_HAS_NATIVE_VST3
    bool loadNativeVst3   (int slotIdx, const juce::File& path, std::string& errorOut,
                           const juce::String& pluginId = {});
    void unloadNativeVst3 (int slotIdx) noexcept;
    bool isNativeVst3Loaded (int slotIdx) const noexcept { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return nativeVst3Slots[(size_t) slotIdx].isLoaded(); }
    vst3::NativeVst3Slot&       getNativeVst3Slot (int idx)       noexcept { jassert (idx >= 0 && idx < kMaxPlugins); return nativeVst3Slots[(size_t) idx]; }
    const vst3::NativeVst3Slot& getNativeVst3Slot (int idx) const noexcept { jassert (idx >= 0 && idx < kMaxPlugins); return nativeVst3Slots[(size_t) idx]; }
    void setPendingNativeVst3 (int slotIdx, const juce::File& path, std::vector<uint8_t> state,
                               const juce::String& pluginId = {}) noexcept;
    bool hasPendingNativeVst3Restore (int slotIdx) const noexcept
        { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return pendingVst3Path[(size_t) slotIdx].isNotEmpty(); }
    bool nativeVst3ReloadFailed (int slotIdx) const noexcept { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return vst3ReloadFailed[(size_t) slotIdx].load (std::memory_order_relaxed); }
    void markNativeVst3RestoreFailed (int slotIdx) noexcept { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); vst3ReloadFailed[(size_t) slotIdx].store (true, std::memory_order_relaxed); }
#else
    bool isNativeVst3Loaded (int) const noexcept { return false; }
    void unloadNativeVst3 (int) noexcept {}
    bool nativeVst3ReloadFailed (int) const noexcept { return false; }
#endif

    // Built-in unit rung - same contract as the CLAP block above, with a
    // registry id in place of a bundle path. Never compile-gated.
    bool loadBuiltin (int slotIdx, const std::string& unitId, std::string& errorOut);
    void unloadBuiltin (int slotIdx) noexcept;
    bool isBuiltinLoaded (int slotIdx) const noexcept
        { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return builtinSlots[(size_t) slotIdx].isLoaded(); }
    builtin::NativeBuiltinSlot& getBuiltinSlot (int idx) noexcept
        { jassert (idx >= 0 && idx < kMaxPlugins); return builtinSlots[(size_t) idx]; }
    const builtin::NativeBuiltinSlot& getBuiltinSlot (int idx) const noexcept
        { jassert (idx >= 0 && idx < kMaxPlugins); return builtinSlots[(size_t) idx]; }

    // As ChannelStrip::setTransport: engine storage, read only inside the strip pass.
    void setTransport (const dusk::TransportPosition* position) noexcept { transport = position; }
    void setPendingBuiltin (int slotIdx, std::string unitId,
                            std::vector<uint8_t> state) noexcept;
    bool hasPendingBuiltinRestore (std::size_t slot) const noexcept
        { return ! pendingBuiltinId[slot].empty(); }
    bool builtinReloadFailed (int slotIdx) const noexcept
        { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); return builtinRestoreFailed[(size_t) slotIdx].load (std::memory_order_relaxed); }
    void markBuiltinRestoreFailed (int slotIdx) noexcept
        { jassert (slotIdx >= 0 && slotIdx < kMaxPlugins); builtinRestoreFailed[(size_t) slotIdx].store (true, std::memory_order_relaxed); }

    bool nativeInsertRestoreFailed (int slotIdx) const noexcept
    {
        return nativeClapReloadFailed (slotIdx) || nativeLv2ReloadFailed (slotIdx)
            || nativeVst3ReloadFailed (slotIdx) || nativeAuReloadFailed (slotIdx)
            || builtinReloadFailed (slotIdx);
    }

    // MIDI Learn: last-touched parameter of whichever host owns the slot
    // (same precedence as the audio chain); -1 when empty or untouched.
    int insertLastTouchedParamIndex (int slotIdx) const noexcept
    {
        jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        if (isNativeClapLoaded (slotIdx))
            return nativeClapSlots[(size_t) slotIdx].lastTouchedParamIndex();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        if (isNativeLv2Loaded (slotIdx))
            return nativeLv2Slots[(size_t) slotIdx].lastTouchedParamIndex();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        if (isNativeVst3Loaded (slotIdx))
            return nativeVst3Slots[(size_t) slotIdx].lastTouchedParamIndex();
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        if (isNativeAuLoaded (slotIdx))
            return nativeAuSlots[(size_t) slotIdx].lastTouchedParamIndex();
#endif
        if (isBuiltinLoaded (slotIdx))
            return builtinSlots[(size_t) slotIdx].lastTouchedParamIndex();
        return slots[(size_t) slotIdx].getLastTouchedParamIndex();
    }

    enum InsertMode : int { kInsertEmpty = 0, kInsertPlugin = 1, kInsertHardware = 2 };

    std::array<std::atomic<int>, kMaxPlugins> insertMode {};

    // Mute clears the master return; a valid cue output keeps processing.
    // deviceInputs/Outputs forwarded to HardwareInsertSlot. Defaulted
    // to null so non-engine callers still compile.
    void processStereoBlock (float* L, float* R, int numSamples,
                              const float* const* deviceInputs  = nullptr,
                              int   numDeviceInputs             = 0,
                              float* const*       deviceOutputs = nullptr,
                              int   numDeviceOutputs            = 0) noexcept;
    // As ChannelStrip::expectInsert and insertLoss, for the lane's plug-ins.
    // One is lost when it does not play what is sent to the lane, or goes after
    // that, when it may still be sounding.
    void expectInserts (bool beforePrepare) noexcept;
    hosting::InsertLoss insertLoss() const noexcept { return insertLost.load (std::memory_order_relaxed); }

    // Audio thread only: return gain/mute must not hide a cue tail.
    float getPreReturnPeak() const noexcept { return preReturnPeak; }

private:
    const AuxLaneParams* paramsRef = nullptr;
    dusk::audio::SmoothedValue<float> returnGain { 1.0f };
    // False from prepare until the first block, which starts at the setting.
    bool returnGainPrimed = false;
    float preReturnPeak = 0.0f;
    template <typename Ask> bool anyInsert (std::size_t slot, Ask&& ask) const noexcept;
    bool insertPlays (std::size_t slot) const noexcept;
    bool insertRestorePending (std::size_t slot) const noexcept;
    // As ChannelStrip::noteInsertPlayed.
    void noteInsertPlayed (std::size_t slot, const float* left, const float* right,
                           int numSamples, bool heard) noexcept;
    // As ChannelStrip::noteFilesGone.
    void noteFilesGone (std::size_t slot, std::string pluginName, const std::vector<std::string>& files);
    std::array<bool, kMaxPlugins> insertExpected {};
    // It has been sent something or has made a sound since.
    std::array<bool, kMaxPlugins> insertUsed {};
    std::array<bool, kMaxPlugins> insertSounding {};
    std::array<bool, kMaxPlugins> insertLacksFiles {};
    std::atomic<hosting::InsertLoss> insertLost { hosting::InsertLoss::none };

    std::array<PluginSlot, kMaxPlugins> slots;
    std::array<HardwareInsertSlot, kMaxPlugins> hardwareSlots;
    std::array<builtin::NativeBuiltinSlot, kMaxPlugins> builtinSlots;
    const dusk::TransportPosition* transport = nullptr;
    std::array<std::atomic<bool>,          kMaxPlugins> builtinRestoreFailed {};
    std::array<std::string,                kMaxPlugins> pendingBuiltinId;
    std::array<std::vector<uint8_t>,       kMaxPlugins> pendingBuiltinState;
    std::vector<hosting::NativeRestoreFailure> nativeRestoreFailures;
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    std::array<clap::NativeClapSlot, kMaxPlugins> nativeClapSlots;
    std::array<std::atomic<bool>,    kMaxPlugins> nativeReloadFailed {};

    // Pending session-restore load, consummated by prepare() (see setPendingNativeClap).
    std::array<juce::String,           kMaxPlugins> pendingClapPath;
    std::array<juce::String,           kMaxPlugins> pendingClapPluginId;
    std::array<std::vector<uint8_t>,   kMaxPlugins> pendingClapState;
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    std::array<lv2::NativeLv2Slot,   kMaxPlugins> nativeLv2Slots;
    std::array<std::atomic<bool>,    kMaxPlugins> lv2ReloadFailed {};
    std::array<std::filesystem::path, kMaxPlugins> pendingLv2Path;
    std::array<std::string,           kMaxPlugins> pendingLv2PluginId;
    std::array<std::vector<uint8_t>, kMaxPlugins> pendingLv2State;
    std::array<std::filesystem::path, kMaxPlugins> pendingLv2StateDir;
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    std::array<vst3::NativeVst3Slot, kMaxPlugins> nativeVst3Slots;
    std::array<std::atomic<bool>,    kMaxPlugins> vst3ReloadFailed {};
    std::array<juce::String,         kMaxPlugins> pendingVst3Path;
    std::array<juce::String,         kMaxPlugins> pendingVst3PluginId;
    std::array<std::vector<uint8_t>, kMaxPlugins> pendingVst3State;
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    std::array<au::NativeAuSlot,       kMaxPlugins> nativeAuSlots;
    std::array<std::atomic<bool>,      kMaxPlugins> auReloadFailed {};
    std::array<juce::String,           kMaxPlugins> pendingAuIdentifier;
    std::array<std::vector<uint8_t>,   kMaxPlugins> pendingAuState;
#endif

    // Stashed in prepare so loadNativeClap (and re-prepare across a sample-rate
    // change) can (re)activate a native CLAP at the engine's current spec.
    double preparedSampleRate = 0.0;
    int    preparedBlockSize  = 0;

    // activeInsertMode[s] = currently running; insertMode[s] = UI target.
    // Mismatch triggers ramp-out / swap / ramp-in via activeInsertGain[s].
    std::array<int,                          kMaxPlugins> activeInsertMode {};
    std::array<dusk::audio::SmoothedValue<float>, kMaxPlugins> activeInsertGain;

    std::vector<float> insertScratchL;
    std::vector<float> insertScratchR;

    // Aux hosts effects only - buffer stays empty. Held as member so
    // the audio thread never default-constructs one.
    juce::MidiBuffer pluginMidiScratch;

    void updateGainTarget() noexcept;
};
} // namespace duskstudio
