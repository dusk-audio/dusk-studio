#include "AuxLaneStrip.h"
#include "OutputPairRouting.h"
#include "../foundation/Decibels.h"
#include "../foundation/ScopedNoDenormals.h"
#include "../foundation/VectorOps.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace duskstudio
{
void AuxLaneStrip::prepare (double sampleRate, int blockSize)
{
    preReturnPeak = 0.0f;
    preparedSampleRate = sampleRate;
    preparedBlockSize  = std::max (1, blockSize);

    // Loaded native plug-ins were activated at the prior spec; re-activate at
    // the new one without changing their identity. Engine fences this via its
    // process gate, so the audio thread never sees a half-prepared slot.
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    for (int s = 0; s < kMaxPlugins; ++s)
    {
        auto& ncs = nativeClapSlots[(size_t) s];
        if (ncs.isLoaded())
        {
            // Re-activate in place (NOT a full reload): a reload destroys the instance
            // the editor's GUI is attached to - plugin->destroy with a live GUI aborts
            // u-he plugins - and resets the plugin's parameters. reactivate keeps the
            // instance + GUI + state and only re-sizes for the new spec.
            const auto pluginName = hosting::nativePluginName (ncs.getPath(), ncs.getPluginId());
            std::string err;
            const bool loaded = ncs.reactivate (preparedSampleRate, preparedBlockSize, err);
            const auto reason = hosting::enforceReactivationPolicy (
                loaded, err, [&] { ncs.quarantineAfterFailedReactivation(); });
            const bool wasFailed = nativeReloadFailed[(size_t) s].exchange (
                ! reason.empty(), std::memory_order_relaxed);
            if (! reason.empty() && ! wasFailed)
                nativeRestoreFailures.push_back ({ "CLAP", pluginName, reason, s });
        }
        else if (pendingClapPath[(size_t) s].isNotEmpty())
        {
            // Pending session-restore load - SR is known now. insertMode was already
            // set to kInsertPlugin by the engine before it stashed this.
            const juce::File p (pendingClapPath[(size_t) s]);
            const auto pluginName = hosting::nativePluginName (
                p.getFullPathName().toStdString(),
                pendingClapPluginId[(size_t) s].toStdString());
            const bool stateWasSupplied = ! pendingClapState[(size_t) s].empty();
            std::string err;
            const bool loaded = ncs.load (
                std::filesystem::u8path (p.getFullPathName().toStdString()),
                preparedSampleRate, preparedBlockSize, err,
                pendingClapPluginId[(size_t) s].toStdString());
            const bool stateAccepted = ! stateWasSupplied
                || (loaded && ncs.loadState (pendingClapState[(size_t) s]));
            const auto reason = hosting::enforceRestorePolicy (
                loaded, stateWasSupplied, stateAccepted, err,
                pendingClapState[(size_t) s].size(), [&] { ncs.unload(); });
            nativeReloadFailed[(size_t) s].store (! reason.empty(),
                                                  std::memory_order_relaxed);
            if (! reason.empty())
                nativeRestoreFailures.push_back ({ "CLAP", pluginName, reason, s });
            pendingClapPath[(size_t) s].clear();
            pendingClapPluginId[(size_t) s].clear();
            pendingClapState[(size_t) s].clear();
        }
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    for (int s = 0; s < kMaxPlugins; ++s)
    {
        auto& nls = nativeLv2Slots[(size_t) s];
        if (nls.isLoaded())
        {
            const auto pluginName = hosting::nativePluginName (nls.getPath(), nls.getPluginId());
            const auto missingBefore = nls.missingStateFiles();
            std::string err;
            const bool loaded = nls.reactivate (preparedSampleRate, preparedBlockSize, err);
            const auto reason = hosting::enforceReactivationPolicy (
                loaded, err, nls.hasActiveInstance(),
                [&] { nls.quarantineAfterFailedReactivation(); },
                [&] { nls.unload(); });
            const bool wasFailed = lv2ReloadFailed[(size_t) s].exchange (
                ! reason.empty(), std::memory_order_relaxed);
            if (! reason.empty() && ! wasFailed)
                nativeRestoreFailures.push_back ({ "LV2", pluginName, reason, s });
            // It is started afresh and reads its files again.
            if (reason.empty())
                noteFilesGone ((size_t) s, pluginName, hosting::newlyMissing (nls.missingStateFiles(), missingBefore));
        }
        else if (! pendingLv2Path[(size_t) s].empty())
        {
            if (! isNativeClapLoaded (s))   // both pendings set (corrupt session): CLAP wins
            {
                const auto& path = pendingLv2Path[(size_t) s];
                const auto& pluginId = pendingLv2PluginId[(size_t) s];
                const auto pluginName = hosting::nativePluginName (path.u8string(), pluginId);
                const bool stateWasSupplied = ! pendingLv2State[(size_t) s].empty();
                std::string err;
                const bool loaded = nls.load (path, preparedSampleRate, preparedBlockSize, err, pluginId);
                bool stateAccepted = ! stateWasSupplied;
                if (loaded && stateWasSupplied)
                {
                    nls.setStateDirectory (pendingLv2StateDir[(size_t) s]);
                    stateAccepted = nls.loadState (pendingLv2State[(size_t) s]);
                }
                const auto reason = hosting::enforceRestorePolicy (
                    loaded, stateWasSupplied, stateAccepted, err,
                    pendingLv2State[(size_t) s].size(), [&] { nls.unload(); });
                lv2ReloadFailed[(size_t) s].store (! reason.empty(),
                                                   std::memory_order_relaxed);
                if (! reason.empty())
                    nativeRestoreFailures.push_back ({ "LV2", pluginName, reason, s });
                else
                    noteFilesGone ((size_t) s, pluginName, nls.missingStateFiles());
            }
            // Consumed either way - a CLAP-suppressed pending must not replay on a
            // later prepare() once the CLAP is unloaded.
            pendingLv2Path[(size_t) s].clear();
            pendingLv2PluginId[(size_t) s].clear();
            pendingLv2State[(size_t) s].clear();
            pendingLv2StateDir[(size_t) s].clear();
        }
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    for (int s = 0; s < kMaxPlugins; ++s)
    {
        auto& nvs = nativeVst3Slots[(size_t) s];
        if (nvs.isLoaded())
        {
            const auto pluginName = hosting::nativePluginName (nvs.getPath(), nvs.getPluginId());
            std::string err;
            const bool loaded = nvs.reactivate (preparedSampleRate, preparedBlockSize, err);
            const auto reason = hosting::enforceReactivationPolicy (
                loaded, err, [&] { nvs.quarantineAfterFailedReactivation(); });
            const bool wasFailed = vst3ReloadFailed[(size_t) s].exchange (
                ! reason.empty(), std::memory_order_relaxed);
            if (! reason.empty() && ! wasFailed)
                nativeRestoreFailures.push_back ({ "VST3", pluginName, reason, s });
        }
        else if (pendingVst3Path[(size_t) s].isNotEmpty())
        {
            if (! isNativeClapLoaded (s) && ! isNativeLv2Loaded (s))   // several pendings set (corrupt session): CLAP > LV2 > VST3
            {
                const juce::File p (pendingVst3Path[(size_t) s]);
                const auto pluginName = hosting::nativePluginName (
                    p.getFullPathName().toStdString(),
                    pendingVst3PluginId[(size_t) s].toStdString());
                const bool stateWasSupplied = ! pendingVst3State[(size_t) s].empty();
                std::string err;
                const bool loaded = nvs.load (
                    std::filesystem::u8path (p.getFullPathName().toStdString()),
                    preparedSampleRate, preparedBlockSize, err,
                    pendingVst3PluginId[(size_t) s].toStdString());
                const bool stateAccepted = ! stateWasSupplied
                    || (loaded && nvs.loadState (pendingVst3State[(size_t) s]));
                const auto reason = hosting::enforceRestorePolicy (
                    loaded, stateWasSupplied, stateAccepted, err,
                    pendingVst3State[(size_t) s].size(), [&] { nvs.unload(); });
                vst3ReloadFailed[(size_t) s].store (! reason.empty(),
                                                    std::memory_order_relaxed);
                if (! reason.empty())
                    nativeRestoreFailures.push_back ({ "VST3", pluginName, reason, s });
            }
            pendingVst3Path[(size_t) s].clear();
            pendingVst3PluginId[(size_t) s].clear();
            pendingVst3State[(size_t) s].clear();
        }
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    for (int s = 0; s < kMaxPlugins; ++s)
    {
        auto& nas = nativeAuSlots[(size_t) s];
        if (nas.isLoaded())
        {
            const auto pluginName = hosting::nativePluginName (nas.getPath(), nas.getPluginId());
            std::string err;
            const bool loaded = nas.reactivate (preparedSampleRate, preparedBlockSize, err);
            const auto reason = hosting::enforceReactivationPolicy (
                loaded, err, [&] { nas.quarantineAfterFailedReactivation(); });
            const bool wasFailed = auReloadFailed[(size_t) s].exchange (
                ! reason.empty(), std::memory_order_relaxed);
            if (! reason.empty() && ! wasFailed)
                nativeRestoreFailures.push_back ({ "AU", pluginName, reason, s });
        }
        else if (pendingAuIdentifier[(size_t) s].isNotEmpty())
        {
            if (! isNativeClapLoaded (s) && ! isNativeLv2Loaded (s)
                && ! isNativeVst3Loaded (s))
            {
                std::string err;
                const auto identifier = pendingAuIdentifier[(size_t) s].toStdString();
                const bool stateWasSupplied = ! pendingAuState[(size_t) s].empty();
                const bool loaded = nas.load (
                    std::filesystem::u8path (identifier), preparedSampleRate,
                    preparedBlockSize, err, identifier);
                const bool stateAccepted = ! stateWasSupplied
                    || (loaded && nas.loadState (pendingAuState[(size_t) s]));
                const auto reason = hosting::enforceRestorePolicy (
                    loaded, stateWasSupplied, stateAccepted, err,
                    pendingAuState[(size_t) s].size(), [&] { nas.unload(); });
                auReloadFailed[(size_t) s].store (! reason.empty(),
                                                  std::memory_order_relaxed);
                if (! reason.empty())
                    nativeRestoreFailures.push_back ({ "AU", identifier, reason, s });
            }
            pendingAuIdentifier[(size_t) s].clear();
            pendingAuState[(size_t) s].clear();
        }
    }
#endif

    for (int s = 0; s < kMaxPlugins; ++s)
    {
        auto& bs = builtinSlots[(size_t) s];
        if (bs.isLoaded())
        {
            const auto unitName = bs.displayName();
            std::string err;
            const bool loaded = bs.reactivate (preparedSampleRate, preparedBlockSize, err);
            const auto reason = hosting::enforceReactivationPolicy (
                loaded, err, [&] { bs.quarantineAfterFailedReactivation(); });
            const bool wasFailed = builtinRestoreFailed[(size_t) s].exchange (
                ! reason.empty(), std::memory_order_relaxed);
            if (! reason.empty() && ! wasFailed)
                nativeRestoreFailures.push_back ({ "built-in", unitName, reason, s });
        }
        else if (! pendingBuiltinId[(size_t) s].empty())
        {
            if (! isNativeClapLoaded (s) && ! isNativeLv2Loaded (s)
                && ! isNativeVst3Loaded (s) && ! isNativeAuLoaded (s))
            {
                const auto& unitId = pendingBuiltinId[(size_t) s];
                const bool stateWasSupplied = ! pendingBuiltinState[(size_t) s].empty();
                std::string err;
                const bool loaded = bs.loadUnit (
                    unitId, preparedSampleRate, preparedBlockSize, err);
                const bool stateAccepted = ! stateWasSupplied
                    || (loaded && bs.loadState (pendingBuiltinState[(size_t) s]));
                const auto reason = hosting::enforceRestorePolicy (
                    loaded, stateWasSupplied, stateAccepted, err,
                    pendingBuiltinState[(size_t) s].size(), [&] { bs.unload(); });
                builtinRestoreFailed[(size_t) s].store (! reason.empty(),
                                                        std::memory_order_relaxed);
                if (! reason.empty())
                {
                    const auto* info = builtin::findUnit (unitId);
                    nativeRestoreFailures.push_back (
                        { "built-in", info != nullptr ? info->name : unitId, reason, s });
                }
            }
            pendingBuiltinId[(size_t) s].clear();
            pendingBuiltinState[(size_t) s].clear();
        }
    }

    constexpr double rampSeconds = 0.020;
    returnGain.reset (sampleRate, rampSeconds);
    returnGainPrimed = false;
    for (auto& s : slots)
        s.prepareToPlay (sampleRate, std::max (1, blockSize));

    // Per-slot hardware insert + crossfade gate. Same 20 ms ramp used
    // by the channel strip so mode flips feel consistent across the
    // app.
    for (auto& hw : hardwareSlots) hw.prepare (sampleRate, blockSize);
    for (size_t s = 0; s < (size_t) kMaxPlugins; ++s)
    {
        activeInsertGain[s].reset (sampleRate, rampSeconds);
        activeInsertGain[s].setCurrentAndTargetValue (1.0f);
        activeInsertMode[s] = insertMode[s].load (std::memory_order_relaxed);
        if (activeInsertMode[s] == 0)
            activeInsertMode[s] = kInsertPlugin;   // preserve existing behaviour
    }
    insertScratchL.assign ((size_t) std::max (1, blockSize), 0.0f);
    insertScratchR.assign ((size_t) std::max (1, blockSize), 0.0f);

    // Includes explicit note-offs expanded by the standard VST3 panic adapter.
    // A plug-in's own MIDI output can still exceed this reservation.
    pluginMidiScratch.ensureSize (dusk::kMidiRoutingBlockBytes);
}

std::vector<hosting::NativeRestoreFailure> AuxLaneStrip::takeNativeRestoreFailures()
{
    auto failures = std::move (nativeRestoreFailures);
    return failures;
}

void AuxLaneStrip::bindHardwareInsert (int slotIdx, const HardwareInsertParams& params) noexcept
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    hardwareSlots[(size_t) slotIdx].bind (params);
}

#if DUSKSTUDIO_HAS_NATIVE_CLAP
bool AuxLaneStrip::loadNativeClap (int slotIdx, const juce::File& path, std::string& errorOut,
                                   const juce::String& pluginId)
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    if (preparedSampleRate <= 0.0 || preparedBlockSize <= 0)
    { errorOut = "aux lane not prepared"; return false; }
    // One host per slot: evict the other native formats and any JUCE plugin so the
    // audio chain (CLAP -> LV2 -> VST3 -> JUCE) never sees two loaded. Callers fence
    // the audio thread around this call.
    unloadNativeLv2 (slotIdx);
    unloadNativeVst3 (slotIdx);
    unloadNativeAu (slotIdx);
    unloadBuiltin (slotIdx);
    slots[(size_t) slotIdx].unload();
    const bool ok = nativeClapSlots[(size_t) slotIdx].load (std::filesystem::u8path (path.getFullPathName().toStdString()),
                                                            preparedSampleRate, preparedBlockSize, errorOut, pluginId.toStdString());
    // User-initiated load always ends any "failed restore" state (see ChannelStrip::
    // loadNativeClap) - clear regardless of outcome so the flag stays caller-independent.
    nativeReloadFailed[(size_t) slotIdx].store (false, std::memory_order_relaxed);
    return ok;
}

void AuxLaneStrip::unloadNativeClap (int slotIdx) noexcept
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    nativeClapSlots[(size_t) slotIdx].unload();
    nativeReloadFailed[(size_t) slotIdx].store (false, std::memory_order_relaxed);   // slot reset - clear stale failure
    pendingClapPath[(size_t) slotIdx].clear();
    pendingClapPluginId[(size_t) slotIdx].clear();
    pendingClapState[(size_t) slotIdx].clear();
}

void AuxLaneStrip::setPendingNativeClap (int slotIdx, const juce::File& path,
                                          std::vector<uint8_t> state,
                                          const juce::String& pluginId) noexcept
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    pendingClapPath[(size_t) slotIdx]     = path.getFullPathName();
    pendingClapPluginId[(size_t) slotIdx] = pluginId;
    pendingClapState[(size_t) slotIdx]    = std::move (state);
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_LV2
bool AuxLaneStrip::loadNativeLv2 (int slotIdx, const juce::File& path, std::string& errorOut,
                                 const juce::String& pluginId)
{
    return loadNativeLv2 (slotIdx, std::filesystem::u8path (path.getFullPathName().toStdString()),
                         errorOut, pluginId.toStdString());
}

bool AuxLaneStrip::loadNativeLv2 (int slotIdx, const std::filesystem::path& path, std::string& errorOut,
                                 const std::string& pluginId)
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    if (preparedSampleRate <= 0.0 || preparedBlockSize <= 0)
    { errorOut = "aux lane not prepared"; return false; }
    // One host per slot - see loadNativeClap.
    unloadNativeClap (slotIdx);
    unloadNativeVst3 (slotIdx);
    unloadNativeAu (slotIdx);
    unloadBuiltin (slotIdx);
    slots[(size_t) slotIdx].unload();
    const bool ok = nativeLv2Slots[(size_t) slotIdx].load (
        path, preparedSampleRate, preparedBlockSize, errorOut, pluginId);
    lv2ReloadFailed[(size_t) slotIdx].store (false, std::memory_order_relaxed);
    return ok;
}

void AuxLaneStrip::unloadNativeLv2 (int slotIdx) noexcept
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    nativeLv2Slots[(size_t) slotIdx].unload();
    lv2ReloadFailed[(size_t) slotIdx].store (false, std::memory_order_relaxed);
    pendingLv2Path[(size_t) slotIdx].clear();
    pendingLv2PluginId[(size_t) slotIdx].clear();
    pendingLv2State[(size_t) slotIdx].clear();
}

void AuxLaneStrip::setPendingNativeLv2 (int slotIdx, std::filesystem::path path,
                                       std::vector<uint8_t> state, std::string pluginId,
                                       std::filesystem::path stateDir) noexcept
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    pendingLv2Path[(size_t) slotIdx]     = std::move (path);
    pendingLv2PluginId[(size_t) slotIdx] = std::move (pluginId);
    pendingLv2State[(size_t) slotIdx]    = std::move (state);
    pendingLv2StateDir[(size_t) slotIdx] = std::move (stateDir);
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_VST3
bool AuxLaneStrip::loadNativeVst3 (int slotIdx, const juce::File& path, std::string& errorOut,
                                   const juce::String& pluginId)
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    if (preparedSampleRate <= 0.0 || preparedBlockSize <= 0)
    { errorOut = "aux lane not prepared"; return false; }
    // One host per slot - see loadNativeClap.
    unloadNativeClap (slotIdx);
    unloadNativeLv2 (slotIdx);
    unloadNativeAu (slotIdx);
    unloadBuiltin (slotIdx);
    slots[(size_t) slotIdx].unload();
    const bool ok = nativeVst3Slots[(size_t) slotIdx].load (std::filesystem::u8path (path.getFullPathName().toStdString()),
                                                            preparedSampleRate, preparedBlockSize, errorOut, pluginId.toStdString());
    vst3ReloadFailed[(size_t) slotIdx].store (false, std::memory_order_relaxed);
    return ok;
}

void AuxLaneStrip::unloadNativeVst3 (int slotIdx) noexcept
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    nativeVst3Slots[(size_t) slotIdx].unload();
    vst3ReloadFailed[(size_t) slotIdx].store (false, std::memory_order_relaxed);
    pendingVst3Path[(size_t) slotIdx].clear();
    pendingVst3PluginId[(size_t) slotIdx].clear();
    pendingVst3State[(size_t) slotIdx].clear();
}

void AuxLaneStrip::setPendingNativeVst3 (int slotIdx, const juce::File& path,
                                          std::vector<uint8_t> state,
                                          const juce::String& pluginId) noexcept
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    pendingVst3Path[(size_t) slotIdx]     = path.getFullPathName();
    pendingVst3PluginId[(size_t) slotIdx] = pluginId;
    pendingVst3State[(size_t) slotIdx]    = std::move (state);
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_AU
bool AuxLaneStrip::loadNativeAu (int slotIdx, const juce::String& identifier,
                                 std::string& errorOut)
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    if (preparedSampleRate <= 0.0 || preparedBlockSize <= 0)
    { errorOut = "aux lane not prepared"; return false; }
    unloadNativeClap (slotIdx);
    unloadNativeLv2 (slotIdx);
    unloadNativeVst3 (slotIdx);
    unloadBuiltin (slotIdx);
    slots[(size_t) slotIdx].unload();
    const auto stableId = identifier.toStdString();
    const bool ok = nativeAuSlots[(size_t) slotIdx].load (
        std::filesystem::u8path (stableId), preparedSampleRate,
        preparedBlockSize, errorOut, stableId);
    auReloadFailed[(size_t) slotIdx].store (false, std::memory_order_relaxed);
    return ok;
}

void AuxLaneStrip::unloadNativeAu (int slotIdx) noexcept
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    nativeAuSlots[(size_t) slotIdx].unload();
    auReloadFailed[(size_t) slotIdx].store (false, std::memory_order_relaxed);
    pendingAuIdentifier[(size_t) slotIdx].clear();
    pendingAuState[(size_t) slotIdx].clear();
}

void AuxLaneStrip::setPendingNativeAu (int slotIdx,
                                       const juce::String& identifier,
                                       std::vector<uint8_t> state) noexcept
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    pendingAuIdentifier[(size_t) slotIdx] = identifier;
    pendingAuState[(size_t) slotIdx] = std::move (state);
}
#endif

bool AuxLaneStrip::loadBuiltin (int slotIdx, const std::string& unitId,
                                std::string& errorOut)
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    if (preparedSampleRate <= 0.0 || preparedBlockSize <= 0)
    { errorOut = "aux lane not prepared"; return false; }
    // One host per slot - see loadNativeClap.
    unloadNativeClap (slotIdx);
    unloadNativeLv2 (slotIdx);
    unloadNativeVst3 (slotIdx);
    unloadNativeAu (slotIdx);
    slots[(size_t) slotIdx].unload();
    const bool ok = builtinSlots[(size_t) slotIdx].loadUnit (
        unitId, preparedSampleRate, preparedBlockSize, errorOut);
    builtinRestoreFailed[(size_t) slotIdx].store (false, std::memory_order_relaxed);
    return ok;
}

void AuxLaneStrip::unloadBuiltin (int slotIdx) noexcept
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    builtinSlots[(size_t) slotIdx].unload();
    builtinRestoreFailed[(size_t) slotIdx].store (false, std::memory_order_relaxed);
    pendingBuiltinId[(size_t) slotIdx].clear();
    pendingBuiltinState[(size_t) slotIdx].clear();
}

void AuxLaneStrip::setPendingBuiltin (int slotIdx, std::string unitId,
                                      std::vector<uint8_t> state) noexcept
{
    jassert (slotIdx >= 0 && slotIdx < kMaxPlugins);
    pendingBuiltinId[(size_t) slotIdx]    = std::move (unitId);
    pendingBuiltinState[(size_t) slotIdx] = std::move (state);
}

void AuxLaneStrip::updateGainTarget() noexcept
{
    if (paramsRef == nullptr) return;
    const float db = paramsRef->liveReturnLevelDb.load (std::memory_order_relaxed);
    // Same -inf-via-sentinel pattern as the channel strip's fader: anything
    // at or below the floor hard-mutes (avoids feeding reverb tails through
    // an inaudible-but-nonzero gain).
    const float gain = (db <= ChannelStripParams::kFaderInfThreshDb)
                         ? 0.0f
                         : dusk::audio::decibelsToGain (db);
    if (std::exchange (returnGainPrimed, true)) returnGain.setTargetValue (gain);
    else                                        returnGain.setCurrentAndTargetValue (gain);
}

template <typename Ask>
bool AuxLaneStrip::anyInsert (std::size_t slot, Ask&& ask) const noexcept
{
    return ask (slots[slot]) || ask (builtinSlots[slot])
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        || ask (nativeClapSlots[slot])
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        || ask (nativeLv2Slots[slot])
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        || ask (nativeVst3Slots[slot])
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        || ask (nativeAuSlots[slot])
#endif
        ;
}

bool AuxLaneStrip::insertPlays (std::size_t slot) const noexcept
{
    return anyInsert (slot, [] (const auto& candidate) { return candidate.plays(); });
}

bool AuxLaneStrip::insertRestorePending (std::size_t slot) const noexcept
{
    return ! pendingBuiltinId[slot].empty()
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        || hasPendingNativeClapRestore ((int) slot)
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        || hasPendingNativeLv2Restore ((int) slot)
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        || hasPendingNativeVst3Restore ((int) slot)
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        || hasPendingNativeAuRestore ((int) slot)
#endif
        ;
}

void AuxLaneStrip::noteFilesGone (std::size_t slot, std::string pluginName, const std::vector<std::string>& files)
{
    if (files.empty()) return;
    nativeRestoreFailures.push_back ({ "LV2", std::move (pluginName), hosting::missingFilesReason (files), (int) slot, true });
    insertLacksFiles[slot] = true;
}

void AuxLaneStrip::expectInserts (bool beforePrepare) noexcept
{
    for (std::size_t slot = 0; slot < insertExpected.size(); ++slot)
        insertExpected[slot] = insertPlays (slot) || (beforePrepare && insertRestorePending (slot));
    insertUsed.fill (false);
    insertSounding.fill (false);
    insertLacksFiles.fill (false);
    insertLost.store (hosting::InsertLoss::none, std::memory_order_relaxed);
}

void AuxLaneStrip::noteInsertPlayed (std::size_t slot, const float* left, const float* right,
                                     int numSamples, bool heard) noexcept
{
    if (! insertExpected[slot]) return;
    static constexpr float kSound = 1.0e-6f;
    const bool failed = anyInsert (slot, [] (const auto& candidate) { return candidate.lastBlockFailed(); });
    const bool fed = dusk::audio::exceeds (insertScratchL.data(), numSamples, kSound)
                  || dusk::audio::exceeds (insertScratchR.data(), numSamples, kSound);
    const bool cutsOff = fed || insertSounding[slot];
    insertUsed[slot] = insertUsed[slot] || cutsOff;
    if (heard && (insertPlays (slot) && ! insertLacksFiles[slot] ? failed && cutsOff : insertUsed[slot]))
        insertLost.store (insertLacksFiles[slot] ? hosting::InsertLoss::files : hosting::InsertLoss::stopped,
                          std::memory_order_relaxed);
    if (! failed)
        insertSounding[slot] = dusk::audio::endsExceeding (left, numSamples, kSound)
                            || dusk::audio::endsExceeding (right, numSamples, kSound);
}

void AuxLaneStrip::processStereoBlock (float* L, float* R, int numSamples,
                                          const float* const* deviceInputs,
                                          int   numDeviceInputs,
                                          float* const*       deviceOutputs,
                                          int   numDeviceOutputs) noexcept
{
    dusk::audio::ScopedNoDenormals noDenormals;
    preReturnPeak = 0.0f;
    if (numSamples == 0) return;
    if (paramsRef == nullptr) return;

    // Oversized-block bail. insertScratchL/R are sized to prepare()'s
    // blockSize and the audio thread refuses to allocate, so a host that
    // hands us numSamples > scratch capacity must skip the whole block -
    // partial processing would desync the meter / smoother bookkeeping
    // between the slot loop and the return-gain pass below. L/R is the
    // lane accumulator with channel-strip sends already summed in, so
    // we MUST clear it (otherwise the unprocessed sum leaks into master
    // un-EQ'd / un-comp'd) and drop the meter to -inf so the UI doesn't
    // hold a stale reading from the previous block.
    jassert (numSamples <= (int) insertScratchL.size());
    if (numSamples > (int) insertScratchL.size())
    {
        std::memset (L, 0, sizeof (float) * (size_t) numSamples);
        std::memset (R, 0, sizeof (float) * (size_t) numSamples);
        paramsRef->meterPostL.store (-100.0f, std::memory_order_relaxed);
        paramsRef->meterPostR.store (-100.0f, std::memory_order_relaxed);
        return;
    }

    const bool muted = paramsRef->liveMute.load (std::memory_order_relaxed);
    const int cuePair = paramsRef->outputPair.load (std::memory_order_relaxed);
    bool hasCue = false;
    if (muted && cuePair > 0 && deviceOutputs != nullptr)
    {
        const int left = outputpair::decodePairL (cuePair), right = outputpair::decodePairR (cuePair);
        hasCue = left >= 0 && right >= 0 && left < numDeviceOutputs && right < numDeviceOutputs
              && deviceOutputs[left] != nullptr && deviceOutputs[right] != nullptr;
    }
    if (muted && ! hasCue)
    {
        std::memset (L, 0, sizeof (float) * (size_t) numSamples);
        std::memset (R, 0, sizeof (float) * (size_t) numSamples);
        paramsRef->meterPostL.store (-100.0f, std::memory_order_relaxed);
        paramsRef->meterPostR.store (-100.0f, std::memory_order_relaxed);
        return;
    }

    if (! muted) updateGainTarget();

    pluginMidiScratch.clear();

    // Each slot can be in plugin / hardware / empty mode independently.
    // The dispatcher runs whichever is active, crossfades to silence on
    // a mode flip, then ramps back up after the swap completes.
    for (int s = 0; s < kMaxPlugins; ++s)
    {
        const auto sIdx = (size_t) s;
        const int req = insertMode[sIdx].load (std::memory_order_acquire);
        if (req != activeInsertMode[sIdx])
        {
            if (activeInsertGain[sIdx].getCurrentValue() > 1.0e-4f)
            {
                activeInsertGain[sIdx].setTargetValue (0.0f);
            }
            else
            {
                activeInsertMode[sIdx] = req;
                if (activeInsertMode[sIdx] == kInsertHardware)
                    hardwareSlots[sIdx].resetTailsAndDelayLine();
                activeInsertGain[sIdx].setTargetValue (
                    activeInsertMode[sIdx] == kInsertEmpty ? 0.0f : 1.0f);
            }
        }
        else
        {
            activeInsertGain[sIdx].setTargetValue (
                activeInsertMode[sIdx] == kInsertEmpty ? 0.0f : 1.0f);
        }

        // Pre-insert stash for the crossfade gate.
        std::memcpy (insertScratchL.data(), L, sizeof (float) * (size_t) numSamples);
        std::memcpy (insertScratchR.data(), R, sizeof (float) * (size_t) numSamples);

        if (activeInsertMode[sIdx] == kInsertPlugin)
        {
            // Native CLAP host takes the slot when loaded; otherwise the JUCE
            // PluginSlot. processStereo is in-place safe (own scratch buffers).
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            if (nativeClapSlots[sIdx].isLoaded())
                nativeClapSlots[sIdx].processStereo (L, R, L, R, numSamples, nullptr, transport);
            else
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
            if (nativeLv2Slots[sIdx].isLoaded())
                nativeLv2Slots[sIdx].processStereo (L, R, L, R, numSamples, nullptr, transport);
            else
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
            if (nativeVst3Slots[sIdx].isLoaded())
                nativeVst3Slots[sIdx].processStereo (L, R, L, R, numSamples, nullptr, transport);
            else
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
            if (nativeAuSlots[sIdx].isLoaded())
                nativeAuSlots[sIdx].processStereo (L, R, L, R, numSamples, nullptr, transport);
            else
#endif
            if (builtinSlots[sIdx].isLoaded())
                builtinSlots[sIdx].processStereo (L, R, L, R, numSamples, nullptr, transport);
            else
                slots[sIdx].processStereoBlock (L, R, numSamples, pluginMidiScratch, transport);
            noteInsertPlayed (sIdx, L, R, numSamples, ! muted);
        }
        else if (activeInsertMode[sIdx] == kInsertHardware)
        {
            hardwareSlots[sIdx].processStereoBlock (L, R, numSamples,
                                                     deviceInputs, numDeviceInputs,
                                                     deviceOutputs, numDeviceOutputs);
        }

        // Blend pre vs post by the gate. An empty slot collapses to pre
        // entirely once the gate has ramped down.
        for (int i = 0; i < numSamples; ++i)
        {
            const float g = activeInsertGain[sIdx].getNextValue();
            L[i] = (1.0f - g) * insertScratchL[(size_t) i] + g * L[i];
            R[i] = (1.0f - g) * insertScratchR[(size_t) i] + g * R[i];
        }
    }

    for (int sample = 0; sample < numSamples; ++sample)
        preReturnPeak = std::max ({ preReturnPeak, std::abs (L[sample]), std::abs (R[sample]) });

    // Cue / headphone tap. Send the processed aux mix to its routed output
    // pair BEFORE the return fader/mute below, so the hardware pair is an
    // independent cue send (the fader/mute govern only the fold into master).
    outputpair::tapStereoPairInto (deviceOutputs, numDeviceOutputs, L, R, numSamples,
                                     cuePair);

    if (muted)
    {
        std::memset (L, 0, sizeof (float) * (size_t) numSamples);
        std::memset (R, 0, sizeof (float) * (size_t) numSamples);
        paramsRef->meterPostL.store (-100.0f, std::memory_order_relaxed);
        paramsRef->meterPostR.store (-100.0f, std::memory_order_relaxed);
        return;
    }

    // Return level + meter peak.
    float postPeakL = 0.0f, postPeakR = 0.0f;
    for (int i = 0; i < numSamples; ++i)
    {
        const float g = returnGain.getNextValue();
        L[i] *= g;
        R[i] *= g;
        const float aL = std::fabs (L[i]);
        const float aR = std::fabs (R[i]);
        if (aL > postPeakL) postPeakL = aL;
        if (aR > postPeakR) postPeakR = aR;
    }

    const auto toDb = [] (float a)
    {
        return a > 1.0e-5f ? dusk::audio::gainToDecibels (a, -100.0f) : -100.0f;
    };
    paramsRef->meterPostL.store (toDb (postPeakL), std::memory_order_relaxed);
    paramsRef->meterPostR.store (toDb (postPeakR), std::memory_order_relaxed);
}
} // namespace duskstudio
