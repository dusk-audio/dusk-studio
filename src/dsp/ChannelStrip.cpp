#include "ChannelStrip.h"
#include "../engine/MidiPanic.h"
#include "../foundation/Decibels.h"
#include "../foundation/VectorOps.h"
#include "../foundation/ScopedNoDenormals.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace duskstudio
{
namespace
{
constexpr float kHalfPi = 1.57079632679489661923f;
// The level a strip's output has to fall to, after input that is exactly
// silent, before its tail counts as over: -140 dBFS.
constexpr float kTailSilence = 1.0e-7f;
// Sunset idles on modelled noise near -110 dBFS. It may rest under the
// meter floor once the EQ has shaped it and the compressor adds no gain.
constexpr float kInstrumentFloor = 1.0e-5f;
// Louder than this, what goes into an insert or comes out of it is not silence.
constexpr float kInsertSound = 1.0e-6f;

bool canRestOnInstrumentNoise (const ChannelStripParams& p) noexcept
{
    if (p.liveFaderDb.load (std::memory_order_relaxed) > 0.0f) return false;
    if (! p.compEnabled.load (std::memory_order_relaxed)) return true;
    return p.compMode.load (std::memory_order_relaxed) == 0
        && p.comp.get (CompParamId::AutoMakeup) < 0.5f
        && p.comp.get (CompParamId::OptoPeakReduction) <= 0.0f
        && p.comp.get (CompParamId::OptoGain) <= compParamSpec (CompParamId::OptoGain).hostDefault;
}
// What an unbound strip plays: a stage with no latency, so its compressor
// stays out.
const CompStageBlock kNoCompStage {};
} // namespace

using dusk::audio::endsExceeding;
using dusk::audio::exceeds;
using dusk::audio::findSignedMinMax;

// Always-on console drive for the channel EQ. The FourKEQDSP's
// ConsoleSaturationCore is an ADAA polynomial waveshaper; at 0 VU (-18 dBFS)
// this fixed amount puts the E-series (Brown) at about 0.044 % THD, nearly all
// H2 (H2 ≈ -67 dB), and the G-series (Black) at about 0.025 %, H2 ≈ -72 dB with
// an odd-order H3 ≈ -84 dB under it. tests/console_saturation.cpp holds those
// figures. E vs G character is selected automatically from the strip's
// Brown/Black mode. It aliases mildly at the realtime 1× default but renders
// alias-free in the 4× offline bounce.
constexpr float kConsoleSaturationDrive = 22.0f;  // 0..100

void ChannelStrip::prepare (double sampleRate, int blockSize, int oversamplingFactor)
{
    constexpr double rampSeconds = 0.020;
    noiseGate.prepare (sampleRate);
    if (paramsRef != nullptr)
        paramsRef->meterGateInputPeak.store (0.0f, std::memory_order_relaxed);
    faderGain.reset (sampleRate, rampSeconds);
    panGainL.reset  (sampleRate, rampSeconds);
    panGainR.reset  (sampleRate, rampSeconds);
    faderGain.setCurrentAndTargetValue (0.0f);
    panGainL.setCurrentAndTargetValue (0.7071f);
    panGainR.setCurrentAndTargetValue (0.7071f);
    for (auto& s : busGain)
    {
        s.reset (sampleRate, rampSeconds);
        s.setCurrentAndTargetValue (0.0f);
    }
    for (auto& s : auxSendGain)
    {
        s.reset (sampleRate, rampSeconds);
        s.setCurrentAndTargetValue (0.0f);
    }
    for (auto& b : auxSendPre) b = false;

    tempMono.assign ((size_t) std::max (1, blockSize), 0.0f);
    // A refused allocation leaves numSamples() at 0, which the block-size guard
    // in processAndAccumulate reads as "bail with silence".
    (void) tempStereoBuffer.setSize (2, std::max (1, blockSize));

    // Hardware insert + the plugin <-> hardware crossfade gate. Same
    // 20 ms ramp as the rest of the strip so the transition feels in
    // tempo with fader/pan smoothing already in place. The gain is
    // initialised to MATCH the active mode so a session that restores
    // insertMode=Empty doesn't audibly fade-down on the first block
    // (the steady-state target for Empty is 0; without this seed the
    // current value would be 1 and the 20 ms ramp would tick down).
    hardwareSlot.prepare (sampleRate, blockSize);
    activeInsertGain.reset (sampleRate, rampSeconds);
    activeInsertMode = insertMode.load (std::memory_order_relaxed);
    latchedInsertRequest = -1;
    const bool insertBypassed = paramsRef != nullptr
        && paramsRef->insertBypassed.load (std::memory_order_relaxed);
    activeInsertGain.setCurrentAndTargetValue (
        activeInsertMode == kInsertEmpty || insertBypassed ? 0.0f : 1.0f);
    insertScratchL.assign ((size_t) std::max (1, blockSize), 0.0f);
    insertScratchR.assign ((size_t) std::max (1, blockSize), 0.0f);
    insertDryHistoryL.assign ((size_t) kMaxPdcSamples, 0.0f);
    insertDryHistoryR.assign ((size_t) kMaxPdcSamples, 0.0f);
    insertDryWrite = 0;
    insertDryHistoryActive = false;
    insertDrySource = 0;
    insertDryLatency = 0;
    insertDryAlign.reset (sampleRate, rampSeconds);
    insertDryAlign.setCurrentAndTargetValue (0.0f);
    insertDryFilled = 0;
    insertDryAlignWanted = false;
    restedInMix = false;
    silentTailActive = false;
    silentTailInputSamples = 0;
    silentTailQuietSamples = 0;
    silentTailCompSamples = 0;
    silentTailHoldSamples = std::max (1, (int) std::ceil (sampleRate * 0.020));

    silentKey.assign ((size_t) std::max (1, blockSize), 0.0f);
    for (auto* copy : { &keyTapCopyL, &keyTapCopyR, &busKeyCopyL, &busKeyCopyR })
        copy->assign ((size_t) std::max (1, blockSize), 0.0f);
    keyPostL.setMaximumDelayInSamples (kMaxPdcSamples);
    keyPostR.setMaximumDelayInSamples (kMaxPdcSamples);
    keyPostL.setDelay (keyPostApplied);
    keyPostR.setDelay (keyPostApplied);
    keyPostSilentRun = (std::int64_t) kMaxPdcSamples;
    keyOutL = keyOutR = busKeyOutL = busKeyOutR = nullptr;
    keyOutSamples = 0;

    // Headroom for what the hosted plugin emits. Only a hint - a plugin whose
    // MIDI output runs past it still grows the buffer on the audio thread.
    pluginMidiScratch.ensureSize (dusk::kMidiRoutingBlockBytes);
    // The native bridge is a hard cap instead, and the refill through it is
    // whole-block-or-nothing, so it takes the routed ceiling its source carries:
    // per-track routing merges four inputs, and a block that fits there but not
    // here would arrive at the plugin as nothing at all rather than truncated.
    nativeMidiScratch.reserveBytes (dusk::kMidiRoutingBlockBytes);

    // Plugin slot - prepared at the same SR/BS so the audio thread never
    // sees an unprepared instance. If the slot has no plugin loaded, this
    // is essentially a no-op; if a plugin is loaded across a device-rate
    // change, the slot re-preps it for the new config.
    pluginSlot.prepareToPlay (sampleRate, std::max (1, blockSize));

    // Native CLAP insert (mirrors AuxLaneStrip). Stash the spec; re-activate a loaded
    // slot at the new rate; consummate a pending session-restore now the SR is known.
    // Engine fences this via its process gate.
    preparedSampleRate = sampleRate;
    preparedBlockSize  = std::max (1, blockSize);
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (nativeClapSlot.isLoaded())
    {
        // Re-activate in place - a full reload would destroy the instance the editor's
        // GUI is attached to (plugin->destroy with a live GUI aborts u-he plugins) and
        // reset the plugin's parameters. Track failure so the save path keeps the
        // persisted path instead of mistaking a failed re-activate for a user removal.
        const auto pluginName = hosting::nativePluginName (nativeClapSlot.getPath(),
                                                           nativeClapSlot.getPluginId());
        std::string err;
        const bool loaded = nativeClapSlot.reactivate (
            preparedSampleRate, preparedBlockSize, err);
        const auto reason = hosting::enforceReactivationPolicy (
            loaded, err, [&] { nativeClapSlot.quarantineAfterFailedReactivation(); });
        const bool wasFailed = nativeReloadFailed.exchange (
            ! reason.empty(), std::memory_order_relaxed);
        if (! reason.empty() && ! wasFailed)
            nativeRestoreFailures.push_back ({ "CLAP", pluginName, reason });
    }
    else if (! pendingClapPath.empty())
    {
        const auto pluginName = hosting::nativePluginName (
            pendingClapPath.u8string(), pendingClapPluginId);
        const bool stateWasSupplied = ! pendingClapState.empty();
        std::string err;
        const bool loaded = nativeClapSlot.load (
            pendingClapPath, preparedSampleRate, preparedBlockSize, err, pendingClapPluginId);
        const bool stateAccepted = ! stateWasSupplied
                                || (loaded && nativeClapSlot.loadState (pendingClapState));
        const auto reason = hosting::enforceRestorePolicy (
            loaded, stateWasSupplied, stateAccepted, err, pendingClapState.size(),
            [&] { nativeClapSlot.unload(); });
        nativeReloadFailed.store (! reason.empty(), std::memory_order_relaxed);
        if (! reason.empty())
            nativeRestoreFailures.push_back ({ "CLAP", pluginName, reason });
        pendingClapPath.clear();
        pendingClapPluginId.clear();
        pendingClapState.clear();
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    if (nativeLv2Slot.isLoaded())
    {
        const auto pluginName = hosting::nativePluginName (nativeLv2Slot.getPath(),
                                                           nativeLv2Slot.getPluginId());
        const auto missingBefore = nativeLv2Slot.missingStateFiles();
        std::string err;
        const bool loaded = nativeLv2Slot.reactivate (
            preparedSampleRate, preparedBlockSize, err);
        const auto reason = hosting::enforceReactivationPolicy (
            loaded, err, nativeLv2Slot.hasActiveInstance(),
            [&] { nativeLv2Slot.quarantineAfterFailedReactivation(); },
            [&] { nativeLv2Slot.unload(); });
        const bool wasFailed = lv2ReloadFailed.exchange (
            ! reason.empty(), std::memory_order_relaxed);
        if (! reason.empty() && ! wasFailed)
            nativeRestoreFailures.push_back ({ "LV2", pluginName, reason });
        // It is started afresh and reads its files again.
        if (reason.empty())
            noteFilesGone (pluginName, hosting::newlyMissing (nativeLv2Slot.missingStateFiles(), missingBefore));
    }
    else if (! pendingLv2Path.empty())
    {
        if (! isNativeClapLoaded())   // both pendings set (corrupt session): CLAP wins
        {
            const auto pluginName = hosting::nativePluginName (pendingLv2Path.u8string(), pendingLv2PluginId);
            const bool stateWasSupplied = ! pendingLv2State.empty();
            std::string err;
            const bool loaded = nativeLv2Slot.load (pendingLv2Path, preparedSampleRate, preparedBlockSize,
                                                    err, pendingLv2PluginId);
            bool stateAccepted = ! stateWasSupplied;
            if (loaded && stateWasSupplied)
            {
                nativeLv2Slot.setStateDirectory (pendingLv2StateDir);
                stateAccepted = nativeLv2Slot.loadState (pendingLv2State);
            }
            const auto reason = hosting::enforceRestorePolicy (
                loaded, stateWasSupplied, stateAccepted, err, pendingLv2State.size(),
                [&] { nativeLv2Slot.unload(); });
            lv2ReloadFailed.store (! reason.empty(), std::memory_order_relaxed);
            if (! reason.empty())
                nativeRestoreFailures.push_back ({ "LV2", pluginName, reason });
            else
                noteFilesGone (pluginName, nativeLv2Slot.missingStateFiles());
        }
        // Consumed either way - a CLAP-suppressed pending must not replay on a
        // later prepare() once the CLAP is unloaded.
        pendingLv2Path.clear();
        pendingLv2PluginId.clear();
        pendingLv2State.clear();
        pendingLv2StateDir.clear();
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    if (nativeVst3Slot.isLoaded())
    {
        const auto pluginName = hosting::nativePluginName (nativeVst3Slot.getPath(),
                                                           nativeVst3Slot.getPluginId());
        std::string err;
        const bool loaded = nativeVst3Slot.reactivate (
            preparedSampleRate, preparedBlockSize, err);
        const auto reason = hosting::enforceReactivationPolicy (
            loaded, err, [&] { nativeVst3Slot.quarantineAfterFailedReactivation(); });
        const bool wasFailed = vst3ReloadFailed.exchange (
            ! reason.empty(), std::memory_order_relaxed);
        if (! reason.empty() && ! wasFailed)
            nativeRestoreFailures.push_back ({ "VST3", pluginName, reason });
    }
    else if (! pendingVst3Path.empty())
    {
        if (! isNativeClapLoaded() && ! isNativeLv2Loaded())   // several pendings set (corrupt session): CLAP > LV2 > VST3
        {
            const auto pluginName = hosting::nativePluginName (
                pendingVst3Path.u8string(), pendingVst3PluginId);
            const bool stateWasSupplied = ! pendingVst3State.empty();
            std::string err;
            const bool loaded = nativeVst3Slot.load (
                pendingVst3Path, preparedSampleRate, preparedBlockSize, err, pendingVst3PluginId);
            const bool stateAccepted = ! stateWasSupplied
                                || (loaded && nativeVst3Slot.loadState (pendingVst3State));
            const auto reason = hosting::enforceRestorePolicy (
                loaded, stateWasSupplied, stateAccepted, err, pendingVst3State.size(),
                [&] { nativeVst3Slot.unload(); });
            vst3ReloadFailed.store (! reason.empty(), std::memory_order_relaxed);
            if (! reason.empty())
                nativeRestoreFailures.push_back ({ "VST3", pluginName, reason });
        }
        pendingVst3Path.clear();
        pendingVst3PluginId.clear();
        pendingVst3State.clear();
    }
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    if (nativeAuSlot.isLoaded())
    {
        const auto pluginName = hosting::nativePluginName (nativeAuSlot.getPath(),
                                                           nativeAuSlot.getPluginId());
        std::string err;
        const bool loaded = nativeAuSlot.reactivate (
            preparedSampleRate, preparedBlockSize, err);
        const auto reason = hosting::enforceReactivationPolicy (
            loaded, err, [&] { nativeAuSlot.quarantineAfterFailedReactivation(); });
        const bool wasFailed = auReloadFailed.exchange (
            ! reason.empty(), std::memory_order_relaxed);
        if (! reason.empty() && ! wasFailed)
            nativeRestoreFailures.push_back ({ "AU", pluginName, reason });
    }
    else if (pendingAuIdentifier.isNotEmpty())
    {
        if (! isNativeClapLoaded() && ! isNativeLv2Loaded() && ! isNativeVst3Loaded())
        {
            std::string err;
            const auto identifier = pendingAuIdentifier.toStdString();
            const bool stateWasSupplied = ! pendingAuState.empty();
            const bool loaded = nativeAuSlot.load (
                std::filesystem::u8path (identifier), preparedSampleRate,
                preparedBlockSize, err, identifier);
            const bool stateAccepted = ! stateWasSupplied
                                || (loaded && nativeAuSlot.loadState (pendingAuState));
            const auto reason = hosting::enforceRestorePolicy (
                loaded, stateWasSupplied, stateAccepted, err, pendingAuState.size(),
                [&] { nativeAuSlot.unload(); });
            auReloadFailed.store (! reason.empty(), std::memory_order_relaxed);
            if (! reason.empty())
                nativeRestoreFailures.push_back ({ "AU", identifier, reason });
        }
        pendingAuIdentifier.clear();
        pendingAuState.clear();
    }
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    if (nativeMultisampleSlot.isLoaded())
    {
        const auto pluginName = hosting::nativePluginName (nativeMultisampleSlot.getPath());
        std::string err;
        const bool loaded = nativeMultisampleSlot.reactivate (
            preparedSampleRate, preparedBlockSize, err);
        const auto reason = hosting::enforceReactivationPolicy (
            loaded, err,
            [&] { nativeMultisampleSlot.quarantineAfterFailedReactivation(); });
        const bool wasFailed = multisampleReloadFailed.exchange (
            ! reason.empty(), std::memory_order_relaxed);
        if (! reason.empty() && ! wasFailed)
            nativeRestoreFailures.push_back ({ "multisample", pluginName, reason });
    }
    else if (pendingMultisamplePath.isNotEmpty())
    {
        if (! isNativeClapLoaded() && ! isNativeLv2Loaded() && ! isNativeVst3Loaded()
            && ! isNativeAuLoaded())
        {
            const juce::File p (pendingMultisamplePath);
            const auto pluginName = p.getFileNameWithoutExtension().toStdString();
            const bool stateWasSupplied = ! pendingMultisampleState.empty();
            std::string err;
            const bool loaded = nativeMultisampleSlot.load (
                std::filesystem::u8path (p.getFullPathName().toStdString()),
                preparedSampleRate, preparedBlockSize, err);
            const bool stateAccepted = ! stateWasSupplied
                || (loaded && nativeMultisampleSlot.loadState (pendingMultisampleState));
            const auto reason = hosting::enforceRestorePolicy (
                loaded, stateWasSupplied, stateAccepted, err,
                pendingMultisampleState.size(),
                [&] { nativeMultisampleSlot.unload(); });
            multisampleReloadFailed.store (! reason.empty(), std::memory_order_relaxed);
            if (! reason.empty())
                nativeRestoreFailures.push_back ({ "multisample", pluginName, reason });
        }
        pendingMultisamplePath.clear();
        pendingMultisampleState.clear();
    }
#endif

    if (builtinSlot.isLoaded())
    {
        const auto unitName = builtinSlot.displayName();
        std::string err;
        const bool loaded = builtinSlot.reactivate (
            preparedSampleRate, preparedBlockSize, err);
        const auto reason = hosting::enforceReactivationPolicy (
            loaded, err, [&] { builtinSlot.quarantineAfterFailedReactivation(); });
        const bool wasFailed = builtinRestoreFailed.exchange (
            ! reason.empty(), std::memory_order_relaxed);
        if (! reason.empty() && ! wasFailed)
            nativeRestoreFailures.push_back ({ "built-in", unitName, reason });
    }
    else if (! pendingBuiltinId.empty())
    {
        if (! isNativeClapLoaded() && ! isNativeLv2Loaded() && ! isNativeVst3Loaded()
            && ! isNativeAuLoaded() && ! isNativeMultisampleLoaded())
        {
            const auto& unitId = pendingBuiltinId;
            const bool stateWasSupplied = ! pendingBuiltinState.empty();
            std::string err;
            const bool loaded = builtinSlot.loadUnit (
                unitId, preparedSampleRate, preparedBlockSize, err);
            const bool stateAccepted = ! stateWasSupplied
                || (loaded && builtinSlot.loadState (pendingBuiltinState));
            const auto reason = hosting::enforceRestorePolicy (
                loaded, stateWasSupplied, stateAccepted, err, pendingBuiltinState.size(),
                [&] { builtinSlot.unload(); });
            builtinRestoreFailed.store (! reason.empty(), std::memory_order_relaxed);
            if (! reason.empty())
            {
                const auto* info = builtin::findUnit (unitId);
                nativeRestoreFailures.push_back (
                    { "built-in", info != nullptr ? info->name : unitId, reason });
            }
        }
        pendingBuiltinId.clear();
        pendingBuiltinState.clear();
    }

    prepareChain (oversamplingFactor);
}

void ChannelStrip::restartChain()
{
    if (paramsRef == nullptr || preparedSampleRate <= 0.0) return;
    // As after a silence long enough to shut it.
    runGate (nullptr, nullptr, std::numeric_limits<int>::max());
    activeInsertGain.setCurrentAndTargetValue (
        activeInsertMode == kInsertEmpty || paramsRef->insertBypassed.load (std::memory_order_relaxed) ? 0.0f : 1.0f);
    prepareChain (oversampleFactor);
}

void ChannelStrip::prepareChain (int oversamplingFactor)
{
    // Oversampling: wrap the EQ in a Dusk Studio-side oversampler when the user
    // picks 2× / 4× in Audio Settings. The EQ's always-on console saturation
    // aliases hard at native rate; the wrap moves it to the oversampled rate so
    // the half-band FIRs band-limit it before downsampling. The EQ is then
    // prepared at the OVERSAMPLED sample rate / block size so its coefficients
    // and scratch are sized correctly. One StereoOversampler serves both widths
    // (mono uses channel 0 with a silent channel 1 - see osMonoScratchR).
    const int factor = (oversamplingFactor == 2 || oversamplingFactor == 4)
                            ? oversamplingFactor : 1;
    oversampleFactor = factor;
    const double sampleRate = preparedSampleRate;
    const int bsClamped = preparedBlockSize;
    oversampler.setFactor (factor);
    oversampler.prepare (bsClamped);
    osMonoScratchR.assign ((size_t) bsClamped, 0.0f);
#if DUSKSTUDIO_HAS_DUSK_DSP
    osLatencySamples = (factor > 1)
        ? std::min (kMaxOsLatency, (int) std::lround (oversampler.latency()))
        : 0;
#else
    // Without the donor DSP the oversampled EQ never runs, so nothing is
    // delayed by it.
    osLatencySamples = 0;
#endif
    for (auto* line : { &frozenAlignL, &frozenAlignR })
    {
        line->setMaximumDelayInSamples (kMaxOsLatency);
        line->reset();
        line->setDelay (osLatencySamples);
    }

    int compLatency = 0;
#if DUSKSTUDIO_HAS_DUSK_DSP
    const double prepSr = sampleRate * (double) factor;
    const int    prepBs = bsClamped * factor;

    // EQ prep at the OVERSAMPLED rate / block size so its internal filter
    // coefficients + scratch sizes track the upsampled buffer the wrap
    // processes when factor > 1. At factor == 1 this collapses to
    // (sampleRate, blockSize), preserving the legacy path.
    //
    // The EQ core runs 1x internally (setOversampling(0)) - the strip's wrap is
    // the only oversampling, so its console saturation is band-limited there,
    // not doubled. M/S and auto-gain are neutralised once; the variable band /
    // HPF / type / saturation params are pushed per block by updateEqParameters
    // through the memcmp gate. setOversampling must precede prepare (prepare
    // reads it to choose the internal factor), and so must the bypass, which
    // prepare takes without a fade.
    eq.setOversampling (0);
    eq.setMsMode (false);
    eq.setAutoGain (false);
    eq.setBypass (paramsRef != nullptr
                  && eqCoreStandsAside (paramsRef->eqEnabled.load (std::memory_order_acquire)));
    britSpectrumActive.store (false, std::memory_order_relaxed);
    eq.prepare (prepSr, prepBs);
    eq.reset();
    // H8 idempotence: re-clear the memcmp cache + the false->true edge
    // detector so a re-prepare (sample-rate change, oversampling toggle,
    // mid-session blockSize bump) forces a fresh setter push against the
    // now-reset filter state. Without this, lastEqParams could hold the SAME
    // params as the live paramsRef -> memcmp returns 0 -> setters skipped ->
    // filters keep their reset (silent-EQ) state.
    lastEqParams  = {};
    prevEqEnabled = true;
    digitalEq.prepare (prepSr, prepBs);
    (void) eqTransitionScratch.setSize (2, prepBs);
    digitalEqMix.reset (prepSr, 0.02);
    eqModeInitialized = false;

    // Multi-Comp 2 is calibrated at the host rate and runs its own 2x
    // oversampling whatever the engine's factor, so it is prepared at the
    // native rate and runs after the wrap.
    monoComp.prepare (sampleRate, bsClamped, 1);
    stereoComp.prepare (sampleRate, bsClamped, 2);
    compLatency = std::max (monoComp.latencySamples(), stereoComp.latencySamples());
    compRunWidth.store (0, std::memory_order_relaxed);
#endif
    compAlign.prepare (bsClamped, compLatency);

    // A full key chain adds one compressor delay per hop to the supported
    // insert compensation. A re-prepare can shrink the line, so relatch its
    // length from the new targets on the first block.
    const int pdcCapacity = kMaxPdcSamples + (SessionLayout::kNumTracks - 1) * compLatency;
    pdcDelayL.setMaximumDelayInSamples (pdcCapacity);
    pdcDelayR.setMaximumDelayInSamples (pdcCapacity);
    pdcDelayL.setDelay (0);
    pdcDelayR.setDelay (0);
    pdcAppliedSamples = 0;
    pdcSilentRun = pdcCapacity;

    // An insert's latency and the compensation beside it add up to no more
    // than the deepest insert's, and the key delays to no more than the key
    // chain's, wherever they sit in the strip.
    tapeReturn.prepare (sampleRate, bsClamped, pdcCapacity + kMaxOsLatency + compLatency);
    tapeBlock = {};
}

void ChannelStrip::updateGainTargets (bool passing, bool afterRest) noexcept
{
    if (paramsRef == nullptr) return;

    const auto aim = [afterRest] (dusk::audio::SmoothedValue<float>& gain, float target) noexcept
    {
        if (afterRest) gain.setCurrentAndTargetValue (target);
        else           gain.setTargetValue (target);
    };

    // Read liveFaderDb / liveMute, not faderDb / mute: AudioEngine routes
    // the effective values (manual setpoint OR Read-mode automation)
    // through these atoms each block. The non-live `faderDb` / `mute`
    // stay the persisted user setpoint.
    const float faderDb = paramsRef->liveFaderDb.load (std::memory_order_relaxed);
    const bool  muted   = paramsRef->liveMute.load    (std::memory_order_relaxed);

    // A strip that is not passing leaves its fader and send gains to
    // parkGainSmoothers: aiming them at their settings here would restart
    // the ramp to zero in every block, and it would never end.
    if (passing)
    {
        const float gain = (muted || faderDb <= ChannelStripParams::kFaderInfThreshDb)
                           ? 0.0f
                           : dusk::audio::decibelsToGain (faderDb);
        aim (faderGain, gain);
    }

    // Read livePan (engine routes manual pan or lane value through it),
    // matching the liveFaderDb pattern.
    const float p     = std::clamp (paramsRef->livePan.load (std::memory_order_relaxed),
                                    -1.0f, 1.0f);
    const float angle = (p + 1.0f) * (kHalfPi * 0.5f);
    aim (panGainL, std::cos (angle));
    aim (panGainR, std::sin (angle));

    // The master gets what the buses leave (1 - the largest bus gain), so a
    // route ramping in under the fader's fade-in would put part of a bus-routed
    // strip on the master around its bus. With the fader at zero nothing the
    // strip sends is heard: it takes its route at once, after a prepare or a
    // route changed while it was out.
    const bool silent = afterRest || faderGain.getCurrentValue() <= 0.0f;
    for (int i = 0; i < kNumBuses; ++i)
    {
        const float route = paramsRef->busAssign[(size_t) i].load (std::memory_order_relaxed) ? 1.0f : 0.0f;
        if (silent) busGain[(size_t) i].setCurrentAndTargetValue (route);
        else        busGain[(size_t) i].setTargetValue (route);
    }

    // Aux sends - per-knob linear gain. Reads liveAuxSendDb (engine routes
    // manual or lane through it) - same pattern as liveFaderDb / livePan.
    // -100 dB sentinel (knob fully CCW) hard-mutes; the inner loop
    // short-circuits zero-gain sends.
    const bool auxSendsBypassed = paramsRef->auxSendsBypassed.load (std::memory_order_relaxed);
    for (int i = 0; i < kNumAuxSends; ++i)
    {
        const float db = paramsRef->liveAuxSendDb[(size_t) i].load (std::memory_order_relaxed);
        const float g  = (auxSendsBypassed || db <= ChannelStripParams::kAuxSendOffDb)
                            ? 0.0f
                            : dusk::audio::decibelsToGain (db);
        if (passing)
            aim (auxSendGain[(size_t) i], g);
        auxSendPre[(size_t) i] =
            paramsRef->auxSendPreFader[(size_t) i].load (std::memory_order_relaxed);
    }
}

bool ChannelStrip::outputReachesMix (const std::array<bool, kNumBuses>& busIn,
                                     const std::array<bool, kNumAuxSends>& auxIn) const noexcept
{
    if (paramsRef == nullptr) return false;
    // A stem is tapped ahead of the routing, so it holds the strip wherever the
    // strip goes.
    if (stemCapL.load (std::memory_order_acquire) != nullptr) return true;

    // A route or a send just closed is heard until its gain is down, except
    // where the gains take their settings at once (updateGainTargets).
    const bool sendsRamp = ! restedInMix;
    const bool routesRamp = sendsRamp && faderGain.getCurrentValue() > 0.0f;

    bool onBus = false;
    float widest = 0.0f;
    for (int i = 0; i < kNumBuses; ++i)
    {
        const bool assigned = paramsRef->busAssign[(size_t) i].load (std::memory_order_relaxed);
        const float gain = busGain[(size_t) i].getCurrentValue();
        if (busIn[(size_t) i] && (assigned || (routesRamp && gain > 0.0f))) return true;
        onBus = onBus || assigned;
        widest = std::max (widest, gain);
    }
    // The master gets what the widest bus route leaves.
    if (! onBus || (routesRamp && widest < 1.0f)) return true;

    const bool bypassed = paramsRef->auxSendsBypassed.load (std::memory_order_relaxed);
    for (int i = 0; i < kNumAuxSends; ++i)
    {
        const bool open = ! bypassed && paramsRef->liveAuxSendDb[(size_t) i].load (std::memory_order_relaxed)
                                            > ChannelStripParams::kAuxSendOffDb;
        if (auxIn[(size_t) i] && (open || (sendsRamp && auxSendGain[(size_t) i].getCurrentValue() > 0.0f)))
            return true;
    }
    return false;
}

void ChannelStrip::parkGainSmoothers (int numSamples) noexcept
{
    faderGain.setTargetValue (0.0f);
    faderGain.skip (numSamples);
    for (auto& s : auxSendGain)
    {
        s.setTargetValue (0.0f);
        s.skip (numSamples);
    }
}

#if DUSKSTUDIO_HAS_DUSK_DSP
// In E and G the EQ processor runs every block for the console floor. When it
// is bypassed the band / filter params stay at their flat value-init zeros
// (filters off, every band 0 dB) so only the saturation + transformer
// character is applied - the tone shaping is what bypasses. FourKEQDSP
// tolerates the zero-freq/zero-Q flat image: the HPF/LPF are gated by their
// enable flags (so their coeffs never process), the filters' Hz setters lift a
// zero frequency to the core's floor, the dial law holds a zero marking at its
// table's low end, and a band at 0 dB is flat wherever it sits.
ChannelStrip::EqSnapshot ChannelStrip::eqSnapshotFor (const ChannelStripParams& params, bool eqEnabled) noexcept
{
    EqSnapshot p {};
    const bool black = params.eqBlackMode.load (std::memory_order_relaxed);
    if (eqEnabled)
    {
        const auto gain = [&params] (int band, const auto& value)
        {
            return ChannelDigitalEq::bandIsEnabled (params, band) ? value.load (std::memory_order_relaxed) : 0.0f;
        };
        p.hpfEnabled = params.hpfEnabled.load (std::memory_order_relaxed) ? 1.0f : 0.0f;
        p.hpfDial    = params.hpfDial.dialFor (params.hpfFreq, black, p.hpfFreq);
        p.lpfEnabled = params.lpfEnabled.load (std::memory_order_relaxed) ? 1.0f : 0.0f;
        p.lpfDial    = params.lpfDial.dialFor (params.lpfFreq, black, p.lpfFreq);
        p.lfGain     = gain (1, params.lfGainDb);
        p.lfFreq     = params.lfFreq.load   (std::memory_order_relaxed);
        p.lfBell     = params.eqLfBell.load (std::memory_order_relaxed) ? 1.0f : 0.0f;
        p.lmGain     = gain (2, params.lmGainDb);
        p.lmFreq     = params.lmFreq.load   (std::memory_order_relaxed);
        p.lmQ        = params.lmQ.load      (std::memory_order_relaxed);
        p.hmGain     = gain (4, params.hmGainDb);
        p.hmFreq     = params.hmFreq.load   (std::memory_order_relaxed);
        p.hmQ        = params.hmQ.load      (std::memory_order_relaxed);
        p.hfGain     = gain (6, params.hfGainDb);
        p.hfFreq     = params.hfFreq.load   (std::memory_order_relaxed);
        p.hfBell     = params.eqHfBell.load (std::memory_order_relaxed) ? 1.0f : 0.0f;
    }
    p.eqType     = black ? 1.0f : 0.0f;
    p.saturation = kConsoleSaturationDrive;
    p.inputGain  = 0.0f;
    p.outputGain = 0.0f;
    return p;
}

// Each filter takes exactly one frequency setter per push: the core plays
// whichever of its dial and Hz setters ran last. A band's marking goes to the
// dial setter, as 4K EQ 2 hands over its parameter.
void ChannelStrip::applyEqSnapshot (duskaudio::FourKEQDSP& core, const EqSnapshot& p) noexcept
{
    core.setHpfEnabled (p.hpfEnabled > 0.5f);
    if (p.hpfDial > 0.0f) core.setHpfFreq (p.hpfDial); else core.setHpfFreqHz (p.hpfFreq);
    core.setLpfEnabled (p.lpfEnabled > 0.5f);
    if (p.lpfDial > 0.0f) core.setLpfFreq (p.lpfDial); else core.setLpfFreqHz (p.lpfFreq);
    core.setLfGain (p.lfGain);  core.setLfBell (p.lfBell > 0.5f);  core.setLfFreq (p.lfFreq);
    core.setLmGain (p.lmGain);  core.setLmQ (p.lmQ);               core.setLmFreq (p.lmFreq);
    core.setHmGain (p.hmGain);  core.setHmQ (p.hmQ);               core.setHmFreq (p.hmFreq);
    core.setHfGain (p.hfGain);  core.setHfBell (p.hfBell > 0.5f);  core.setHfFreq (p.hfFreq);
    core.setEqType ((int) p.eqType);
    core.setSaturation (p.saturation);
    core.setInputGainDb (p.inputGain);
    core.setOutputGainDb (p.outputGain);
}

void ChannelStrip::pushEqParameters (duskaudio::FourKEQDSP& core, const ChannelStripParams& params) noexcept
{
    applyEqSnapshot (core, eqSnapshotFor (params, params.eqEnabled.load (std::memory_order_acquire)));
}

bool ChannelStrip::eqCoreStandsAside (bool eqEnabled) const noexcept
{
    return ! eqEnabled && paramsRef->printedTakesOnly.load (std::memory_order_relaxed);
}

void ChannelStrip::updateEqParameters (bool eqEnabled) noexcept
{
    eq.setBypass (eqCoreStandsAside (eqEnabled));
    const bool selectDigital = paramsRef->eqDigitalMode.load (std::memory_order_acquire);
    const float mix = digitalEqMix.getCurrentValue();

    if (selectDigital || (eqModeInitialized && mix > 0.0f))
    {
        digitalEq.apply (*paramsRef, eqEnabled);
        if (! eqModeInitialized || mix <= 0.0f)
            digitalEq.reset();
    }
    if (! selectDigital || (eqModeInitialized && mix < 1.0f))
    {
        // Gate the coefficient push while the source settings stay unchanged.
        const auto p = eqSnapshotFor (*paramsRef, eqEnabled);
        if (std::memcmp (&p, &lastEqParams, sizeof (p)) != 0)
        {
            applyEqSnapshot (eq, p);
            lastEqParams = p;
        }
        if (mix >= 1.0f || (eqEnabled && ! prevEqEnabled))
            eq.reset();
    }
    prevEqEnabled = eqEnabled;

    const float target = selectDigital ? 1.0f : 0.0f;
    if (! eqModeInitialized || eqTransitionScratch.numSamples() == 0)
        digitalEqMix.setCurrentAndTargetValue (target);
    else
        digitalEqMix.setTargetValue (target);
    eqModeInitialized = true;
}

const duskaudio::SpectrumRing* ChannelStrip::britEqSpectrum() const noexcept
{
    return britSpectrumActive.load (std::memory_order_relaxed) ? &eq.postSpectrum() : nullptr;
}

void ChannelStrip::runEq (float* left, float* right, int numSamples) noexcept
{
    if (oversampleFactor > 1)
    {
        auto* oversamplerRight = right != nullptr ? right : osMonoScratchR.data();
        const auto up = oversampler.processSamplesUp (left, oversamplerRight, numSamples);
        processEqBlock (up.L, right != nullptr ? up.R : nullptr, up.numSamples);
        oversampler.processSamplesDown (left, oversamplerRight, numSamples);
    }
    else
        processEqBlock (left, right, numSamples);
}

void ChannelStrip::processEqBlock (float* left, float* right, int numSamples) noexcept
{
    const auto processAnalog = [&]
    {
        const float* in[] = { left, right };
        float* out[] = { left, right };
        eq.processBlock (in, out, right != nullptr ? 2 : 1, numSamples);
        wroteBritSpectrum = numSamples > 0;
    };
    if (! digitalEqMix.isSmoothing())
    {
        if (digitalEqMix.getCurrentValue() > 0.0f)
            digitalEq.process (left, right, numSamples);
        else
            processAnalog();
        return;
    }

    // Both models share a single oversampler round trip, so switching modes
    // can crossfade at the same latency without retargeting channel PDC.
    const auto numBytes = sizeof (float) * static_cast<std::size_t> (numSamples);
    auto* digitalL = eqTransitionScratch.channel (0);
    auto* digitalR = right != nullptr ? eqTransitionScratch.channel (1) : nullptr;
    std::memcpy (digitalL, left, numBytes);
    if (right != nullptr)
        std::memcpy (digitalR, right, numBytes);
    processAnalog();
    digitalEq.process (digitalL, digitalR, numSamples);
    for (int i = 0; i < numSamples; ++i)
    {
        const float mix = digitalEqMix.getNextValue();
        left[i] += mix * (digitalL[i] - left[i]);
        if (right != nullptr)
            right[i] += mix * (digitalR[i] - right[i]);
    }
}
#endif

const CompStageBlock& ChannelStrip::compStageBlock() const noexcept
{
    return compStage != nullptr ? *compStage : kNoCompStage;
}

std::int64_t ChannelStrip::silentTailDrainSamples() const noexcept
{
    const auto drain = (std::int64_t) pdcAppliedSamples + 2 * osLatencySamples + compAlign.tailSamples()
                     + keyPostApplied;
   #if DUSKSTUDIO_HAS_DUSK_DSP
    if (compAlign.compressorRunning())
        return std::max<std::int64_t> (drain, runningCompressor().minimumSilenceSamples());
   #endif
    return drain;
}

void ChannelStrip::restartSilentTail() noexcept
{
    silentTailActive = true;
    silentTailInputSamples = 0;
    silentTailQuietSamples = 0;
    silentTailCompSamples = 0;
}

bool ChannelStrip::silentTailOwed() const noexcept
{
    if (! silentTailActive) return false;
    if (silentTailInputSamples < silentTailDrainSamples() || silentTailQuietSamples < silentTailHoldSamples)
        return true;
   #if DUSKSTUDIO_HAS_DUSK_DSP
    // A compressor frozen before it has let go meets the next phrase with what
    // it still held, where the plug-in would have released through the silence.
    return compAlign.compressorRunning() && silentTailCompSamples < runningCompressor().restSettleSamples();
   #else
    return false;
   #endif
}

bool ChannelStrip::compressorSettingsMoved() const noexcept
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    return paramsRef != nullptr && compAlign.compressorRunning()
        && runningCompressor().settingsMoved (paramsRef->comp,
                                              paramsRef->compMode.load (std::memory_order_relaxed),
                                              paramsRef->compKeyListen.load (std::memory_order_relaxed));
   #else
    return false;
   #endif
}

void ChannelStrip::countCompressorTail (int numSamples) noexcept
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    const auto& comp = runningCompressor();
    silentTailCompSamples = ! compAlign.compressorRunning() || comp.released()
        ? std::min (comp.restSettleSamples(), silentTailCompSamples + numSamples) : 0;
   #else
    (void) numSamples;
   #endif
}

bool ChannelStrip::silentTailSettled (bool sourceSilent, int numSamples, bool eqRuns, bool passing) noexcept
{
    // The plug-in takes a moved setting in over a ramp, and a mode over a duck
    // that mutes it: in a silence it runs through from here, at rest or
    // already in its tail, not on the next phrase.
   #if DUSKSTUDIO_HAS_DUSK_DSP
    const bool eqTransitionPending = sourceSilent && eqRuns
        && (digitalEqMix.isSmoothing()
            || ((digitalEqMix.getTargetValue() > 0.5f)
                != paramsRef->eqDigitalMode.load (std::memory_order_acquire)));
   #else
    (void) eqRuns;
    const bool eqTransitionPending = false;
   #endif
    if (! sourceSilent || compressorSettingsMoved() || eqTransitionPending)
    {
        restartSilentTail();
        return false;
    }
    if (silentTailOwed())
    {
        // Count this block only when the delay lines will actually process it.
        silentTailInputSamples = std::min (silentTailDrainSamples(), silentTailInputSamples + numSamples);
        return false;
    }
    silentTailActive = false;
   #if DUSKSTUDIO_HAS_DUSK_DSP
    currentGrDb.store (0.0f, std::memory_order_relaxed);
   #endif
    chainRested = true;
    restedInMix = passing;
    return true;
}

#if DUSKSTUDIO_HAS_DUSK_DSP
const MultiCompStage& ChannelStrip::runningCompressor() const noexcept
{
    return compRunWidth.load (std::memory_order_relaxed) == 2 ? stereoComp : monoComp;
}

void ChannelStrip::runCompressor (float* L, float* R, int numSamples, bool engaged,
                                  const float* keyL, const float* keyR) noexcept
{
    auto& active = R != nullptr ? stereoComp : monoComp;
    compRunWidth.store (R != nullptr ? 2 : 1, std::memory_order_relaxed);
    if (engaged || compAlign.compressorRunning() || active.editorOpen())
        active.pushParameters (paramsRef->comp, true,
                               paramsRef->compMode.load (std::memory_order_relaxed),
                               paramsRef->compKeyListen.load (std::memory_order_relaxed));
    compAlign.process (L, R, numSamples, compStageBlock(), engaged, &active, keyL, keyR);
    // The plug-in's meter holds its last reading while it is out.
    currentGrDb.store (compAlign.compressorRunning() ? active.gainReductionDb() : 0.0f,
                       std::memory_order_relaxed);
}
#endif

std::vector<hosting::NativeRestoreFailure> ChannelStrip::takeNativeRestoreFailures()
{
    auto failures = std::move (nativeRestoreFailures);
    return failures;
}

void ChannelStrip::bindHardwareInsert (const HardwareInsertParams& params) noexcept
{
    hardwareSlot.bind (params);
}

#if DUSKSTUDIO_HAS_NATIVE_CLAP
bool ChannelStrip::loadNativeClap (const juce::File& path, std::string& errorOut,
                                   const juce::String& pluginId)
{
    return loadNativeClap (std::filesystem::u8path (path.getFullPathName().toStdString()),
                           errorOut, pluginId.toStdString());
}

bool ChannelStrip::loadNativeClap (const std::filesystem::path& path, std::string& errorOut,
                                   const std::string& pluginId)
{
    if (preparedSampleRate <= 0.0 || preparedBlockSize <= 0)
    { errorOut = "channel strip not prepared"; return false; }
    // One host per insert: evict the other native formats and any JUCE plugin so
    // the audio-thread chain (CLAP -> LV2 -> VST3 -> JUCE) can never see two loaded
    // at once. Callers fence the audio thread around this call.
    unloadNativeLv2();
    unloadNativeVst3();
    unloadNativeAu();
    unloadNativeMultisample();
    unloadBuiltin();
    pluginSlot.unload();
    const bool ok = nativeClapSlot.load (path, preparedSampleRate, preparedBlockSize,
                                         errorOut, pluginId);
    // A user-initiated load is not a restore, so it always ends any "failed restore"
    // state - whether it succeeds (recovered) or fails (caller clears the persisted
    // refs). Clearing unconditionally keeps the flag's meaning independent of the caller.
    nativeReloadFailed.store (false, std::memory_order_relaxed);
    return ok;
}

void ChannelStrip::unloadNativeClap() noexcept
{
    nativeClapSlot.unload();
    nativeReloadFailed.store (false, std::memory_order_relaxed);   // slot reset - clear stale failure
    pendingClapPath.clear();
    pendingClapPluginId.clear();
    pendingClapState.clear();
}

void ChannelStrip::setPendingNativeClap (std::filesystem::path path, std::vector<uint8_t> state,
                                         std::string pluginId) noexcept
{
    pendingClapPath     = std::move (path);
    pendingClapPluginId = std::move (pluginId);
    pendingClapState    = std::move (state);
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_LV2
bool ChannelStrip::loadNativeLv2 (const juce::File& path, std::string& errorOut,
                                 const juce::String& pluginId)
{
    return loadNativeLv2 (std::filesystem::u8path (path.getFullPathName().toStdString()),
                         errorOut, pluginId.toStdString());
}

bool ChannelStrip::loadNativeLv2 (const std::filesystem::path& path, std::string& errorOut,
                                 const std::string& pluginId)
{
    if (preparedSampleRate <= 0.0 || preparedBlockSize <= 0)
    { errorOut = "channel strip not prepared"; return false; }
    // One host per insert - see loadNativeClap.
    unloadNativeClap();
    unloadNativeVst3();
    unloadNativeAu();
    unloadNativeMultisample();
    unloadBuiltin();
    pluginSlot.unload();
    const bool ok = nativeLv2Slot.load (path, preparedSampleRate, preparedBlockSize, errorOut, pluginId);
    // A user-initiated load always ends any "failed restore" state (see loadNativeClap).
    lv2ReloadFailed.store (false, std::memory_order_relaxed);
    return ok;
}

void ChannelStrip::unloadNativeLv2() noexcept
{
    nativeLv2Slot.unload();
    lv2ReloadFailed.store (false, std::memory_order_relaxed);
    pendingLv2Path.clear();
    pendingLv2PluginId.clear();
    pendingLv2State.clear();
}

void ChannelStrip::setPendingNativeLv2 (std::filesystem::path path, std::vector<uint8_t> state,
                                       std::string pluginId,
                                       std::filesystem::path stateDir) noexcept
{
    pendingLv2Path     = std::move (path);
    pendingLv2PluginId = std::move (pluginId);
    pendingLv2State    = std::move (state);
    pendingLv2StateDir = std::move (stateDir);
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_VST3
bool ChannelStrip::loadNativeVst3 (const juce::File& path, std::string& errorOut,
                                   const juce::String& pluginId)
{
    return loadNativeVst3 (std::filesystem::u8path (path.getFullPathName().toStdString()),
                           errorOut, pluginId.toStdString());
}

bool ChannelStrip::loadNativeVst3 (const std::filesystem::path& path, std::string& errorOut,
                                   const std::string& pluginId)
{
    if (preparedSampleRate <= 0.0 || preparedBlockSize <= 0)
    { errorOut = "channel strip not prepared"; return false; }
    // One host per insert - see loadNativeClap.
    unloadNativeClap();
    unloadNativeLv2();
    unloadNativeAu();
    unloadNativeMultisample();
    unloadBuiltin();
    pluginSlot.unload();
    const bool ok = nativeVst3Slot.load (path, preparedSampleRate, preparedBlockSize,
                                         errorOut, pluginId);
    // A user-initiated load always ends any "failed restore" state (see loadNativeClap).
    vst3ReloadFailed.store (false, std::memory_order_relaxed);
    return ok;
}

void ChannelStrip::unloadNativeVst3() noexcept
{
    nativeVst3Slot.unload();
    vst3ReloadFailed.store (false, std::memory_order_relaxed);
    pendingVst3Path.clear();
    pendingVst3PluginId.clear();
    pendingVst3State.clear();
}

void ChannelStrip::setPendingNativeVst3 (std::filesystem::path path, std::vector<uint8_t> state,
                                         std::string pluginId) noexcept
{
    pendingVst3Path     = std::move (path);
    pendingVst3PluginId = std::move (pluginId);
    pendingVst3State    = std::move (state);
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_AU
bool ChannelStrip::loadNativeAu (const juce::String& identifier, std::string& errorOut)
{
    if (preparedSampleRate <= 0.0 || preparedBlockSize <= 0)
    { errorOut = "channel strip not prepared"; return false; }
    unloadNativeClap();
    unloadNativeLv2();
    unloadNativeVst3();
    unloadNativeMultisample();
    unloadBuiltin();
    pluginSlot.unload();
    const auto stableId = identifier.toStdString();
    const bool ok = nativeAuSlot.load (std::filesystem::u8path (stableId),
                                       preparedSampleRate, preparedBlockSize,
                                       errorOut, stableId);
    auReloadFailed.store (false, std::memory_order_relaxed);
    return ok;
}

void ChannelStrip::unloadNativeAu() noexcept
{
    nativeAuSlot.unload();
    auReloadFailed.store (false, std::memory_order_relaxed);
    pendingAuIdentifier.clear();
    pendingAuState.clear();
}

void ChannelStrip::setPendingNativeAu (const juce::String& identifier,
                                       std::vector<uint8_t> state) noexcept
{
    pendingAuIdentifier = identifier;
    pendingAuState = std::move (state);
}
#endif

#if DUSKSTUDIO_HAS_MULTISAMPLE
bool ChannelStrip::loadNativeMultisample (const juce::File& soundfont, std::string& errorOut)
{
    if (preparedSampleRate <= 0.0 || preparedBlockSize <= 0)
    { errorOut = "channel strip not prepared"; return false; }
    // Join the outgoing instance's loader before anything destroys it - the
    // two-phase callers do the same before their commit.
    nativeMultisampleSlot.drainPendingLoads();
    // One host per insert - see loadNativeClap.
    unloadNativeClap();
    unloadNativeLv2();
    unloadNativeVst3();
    unloadNativeAu();
    unloadBuiltin();
    pluginSlot.unload();
    const bool ok = nativeMultisampleSlot.load (
        std::filesystem::u8path (soundfont.getFullPathName().toStdString()),
        preparedSampleRate, preparedBlockSize, errorOut);
    // A user-initiated load always ends any "failed restore" state (see loadNativeClap).
    multisampleReloadFailed.store (false, std::memory_order_relaxed);
    return ok;
}

void ChannelStrip::unloadNativeMultisample() noexcept
{
    nativeMultisampleSlot.unload();
    multisampleReloadFailed.store (false, std::memory_order_relaxed);
    pendingMultisamplePath.clear();
    pendingMultisampleState.clear();
}

NativeMultisampleSlot::PrimedLoad ChannelStrip::primeNativeMultisample (
    const juce::File& soundfont, std::string& errorOut,
    const std::vector<uint8_t>* state) const
{
    if (preparedSampleRate <= 0.0 || preparedBlockSize <= 0)
    { errorOut = "channel strip not prepared"; return {}; }
    return NativeMultisampleSlot::prime (
        std::filesystem::u8path (soundfont.getFullPathName().toStdString()),
        preparedSampleRate, preparedBlockSize, errorOut, state);
}

bool ChannelStrip::commitNativeMultisample (NativeMultisampleSlot::PrimedLoad& primed)
{
    if (! primed) return false;
    // One host per insert - see loadNativeClap.
    unloadNativeClap();
    unloadNativeLv2();
    unloadNativeVst3();
    unloadNativeAu();
    unloadBuiltin();
    pluginSlot.unload();
    const bool ok = nativeMultisampleSlot.commit (primed, preparedBlockSize);
    // A user-initiated load always ends any "failed restore" state (see loadNativeClap).
    multisampleReloadFailed.store (false, std::memory_order_relaxed);
    return ok;
}

void ChannelStrip::setPendingNativeMultisample (const juce::File& soundfont,
                                                 std::vector<uint8_t> state) noexcept
{
    pendingMultisamplePath  = soundfont.getFullPathName();
    pendingMultisampleState = std::move (state);
}
#endif

bool ChannelStrip::loadBuiltin (const std::string& unitId, std::string& errorOut)
{
    if (preparedSampleRate <= 0.0 || preparedBlockSize <= 0)
    { errorOut = "channel strip not prepared"; return false; }
    // One host per insert - see loadNativeClap.
    unloadNativeClap();
    unloadNativeLv2();
    unloadNativeVst3();
    unloadNativeAu();
    unloadNativeMultisample();
    pluginSlot.unload();
    const bool ok = builtinSlot.loadUnit (unitId, preparedSampleRate,
                                          preparedBlockSize, errorOut);
    // A user-initiated load always ends any "failed restore" state (see loadNativeClap).
    builtinRestoreFailed.store (false, std::memory_order_relaxed);
    return ok;
}

void ChannelStrip::unloadBuiltin() noexcept
{
    builtinSlot.unload();
    builtinRestoreFailed.store (false, std::memory_order_relaxed);
    pendingBuiltinId.clear();
    pendingBuiltinState.clear();
}

void ChannelStrip::setPendingBuiltin (std::string unitId,
                                      std::vector<uint8_t> state) noexcept
{
    pendingBuiltinId    = std::move (unitId);
    pendingBuiltinState = std::move (state);
}

template <typename Ask>
bool ChannelStrip::anyInsert (Ask&& ask) const noexcept
{
    return ask (pluginSlot) || ask (builtinSlot)
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        || ask (nativeClapSlot)
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        || ask (nativeLv2Slot)
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        || ask (nativeVst3Slot)
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        || ask (nativeAuSlot)
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
        || ask (nativeMultisampleSlot)
#endif
        ;
}

bool ChannelStrip::insertPlays() const noexcept
{
    return anyInsert ([] (const auto& slot) { return slot.plays(); });
}

bool ChannelStrip::insertRestorePending() const noexcept
{
    return ! pendingBuiltinId.empty()
#if DUSKSTUDIO_HAS_NATIVE_CLAP
        || hasPendingNativeClapRestore()
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
        || hasPendingNativeLv2Restore()
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
        || hasPendingNativeVst3Restore()
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
        || hasPendingNativeAuRestore()
#endif
        ;
}

void ChannelStrip::noteFilesGone (std::string pluginName, const std::vector<std::string>& files)
{
    if (files.empty()) return;
    nativeRestoreFailures.push_back ({ "LV2", std::move (pluginName), hosting::missingFilesReason (files), -1, true });
    insertLacksFiles = true;
}

void ChannelStrip::expectInsert (bool beforePrepare) noexcept
{
    insertExpected = insertPlays() || (beforePrepare && insertRestorePending());
    insertSounding = false;
    insertLacksFiles = false;
    insertLost.store (hosting::InsertLoss::none, std::memory_order_relaxed);
}

template <typename HadInput>
void ChannelStrip::noteInsertPlayed (HadInput&& hadInput, const float* left, const float* right, int numSamples) noexcept
{
    if (! insertExpected) return;
    const bool failed = anyInsert ([] (const auto& slot) { return slot.lastBlockFailed(); });
    if (heard && (insertLacksFiles || ! insertPlays() || (failed && (insertSounding || hadInput()))))
        insertLost.store (insertLacksFiles ? hosting::InsertLoss::files : hosting::InsertLoss::stopped,
                          std::memory_order_relaxed);
    if (! failed)
        insertSounding = endsExceeding (left, numSamples, kInsertSound) || endsExceeding (right, numSamples, kInsertSound);
}

void ChannelStrip::relatchPdcIfDrained (float blockPeakAbs, int numSamples) noexcept
{
    // Inspect the history before consuming this block so resumed audio can
    // use the new delay. A zero-length line still needs a silent gap. A freeze
    // render takes the track's own audio from its first block: the
    // compensation lines tracks up and stays out of it, unless the track's
    // compressor is keyed, when it holds the strip in time with its key
    // (getFreezeCaptureDelaySamples).
    const bool freezing = freezeCapL != nullptr;
    const int target = freezing ? getFreezeCaptureDelaySamples()
        : getPdcCompensationSamples() + keyCompTarget.load (std::memory_order_relaxed);
    if (target != pdcAppliedSamples
        && (freezing || (pdcSilentRun > 0 && pdcSilentRun >= (std::int64_t) pdcAppliedSamples)))
    {
        pdcDelayL.setDelay (target);
        pdcDelayR.setDelay (target);
        pdcDelayL.reset();
        pdcDelayR.reset();
        pdcAppliedSamples = target;
    }

    constexpr float kSilenceEps = 1.0e-6f;
    if (blockPeakAbs < kSilenceEps && ! tapeReturn.sounding()) pdcSilentRun += numSamples;
    else                                                       pdcSilentRun = 0;
}

int ChannelStrip::getInsertPluginLatencySamples() const noexcept
{
    // A native or built-in insert replaces the JUCE slot (which then reports
    // 0). Native slots report zero while bypassed or quarantined because both
    // paths pass dry audio without delay.
    if (isBuiltinLoaded()) return builtinSlot.getLatencySamples();
#if DUSKSTUDIO_HAS_NATIVE_AU
    if (isNativeAuLoaded()) return nativeAuSlot.getLatencySamples();
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    if (isNativeVst3Loaded()) return nativeVst3Slot.getLatencySamples();
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    if (isNativeLv2Loaded()) return nativeLv2Slot.getLatencySamples();
#endif
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (isNativeClapLoaded()) return nativeClapSlot.getLatencySamples();
#endif
    return pluginSlot.getLatencySamples();
}

int ChannelStrip::insertLatencySamples (int mode) const noexcept
{
    int latency = 0;
    if (mode == kInsertHardware)    latency = hardwareSlot.getLatencySamples();
    else if (mode == kInsertPlugin) latency = getInsertPluginLatencySamples();
    return std::clamp (latency, 0, kMaxPdcSamples);
}

int ChannelStrip::compStageLatencySamples() const noexcept
{
    // A stage filling its delay or fading it in is heading for its latency;
    // one fading it out is heading for none.
    const auto& stage = compStageBlock();
    return stage.write && stage.alignDir >= 0 ? stage.latency : 0;
}

int ChannelStrip::getProcessedLatencySamples() const noexcept
{
    return insertLatencySamples (activeInsertMode) + pdcAppliedSamples + osLatencySamples
         + compStageLatencySamples() + keyPostApplied;
}

bool ChannelStrip::readKey (int numSamples, const float*& keyL, const float*& keyR) const noexcept
{
    const auto* source = keySourceStrip;
    if (source == nullptr || source->keyOutSamples != numSamples || source->keyOutL == nullptr)
    {
        keyL = keyR = silentKey.data();
        return true;
    }
    keyL = source->keyOutL;
    keyR = source->keyOutR != nullptr ? source->keyOutR : keyL;
    const auto peak = [numSamples] (const float* buf)
    {
        const auto range = findSignedMinMax (buf, numSamples);
        return std::max (std::abs (range.min), std::abs (range.max));
    };
    return peak (keyL) <= 0.0f && (keyR == keyL || peak (keyR) <= 0.0f);
}

void ChannelStrip::publishKey (float* L, float* R, int numSamples) noexcept
{
    // The key delay takes a new length once what it holds has drained, as the
    // compensation does, and stays out of a freeze render with it.
    const bool freezing = freezeCapL != nullptr;
    const int target = freezing ? 0 : keyPostTarget.load (std::memory_order_relaxed);
    if (target != keyPostApplied
        && (freezing || (keyPostSilentRun > 0 && keyPostSilentRun >= (std::int64_t) keyPostApplied)))
    {
        keyPostL.setDelay (target);
        keyPostR.setDelay (target);
        keyPostL.reset();
        keyPostR.reset();
        keyPostApplied = target;
    }
    if (target != keyPostApplied || keyPostApplied > 0)
    {
        const auto l = findSignedMinMax (L, numSamples);
        float peak = std::max (std::abs (l.min), std::abs (l.max));
        if (R != nullptr)
        {
            const auto r = findSignedMinMax (R, numSamples);
            peak = std::max ({ peak, std::abs (r.min), std::abs (r.max) });
        }
        keyPostSilentRun = peak <= 0.0f && ! tapeReturn.sounding() ? keyPostSilentRun + numSamples : 0;
    }
    else
        keyPostSilentRun = 0;

    keyOutSamples = numSamples;
    if (keyPostApplied == 0)
    {
        keyOutL = busKeyOutL = L;
        keyOutR = busKeyOutR = R != nullptr ? R : L;
        return;
    }
    std::memcpy (keyTapCopyL.data(), L, sizeof (float) * (size_t) numSamples);
    keyOutL = keyTapCopyL.data();
    if (R != nullptr)
    {
        std::memcpy (keyTapCopyR.data(), R, sizeof (float) * (size_t) numSamples);
        keyOutR = keyTapCopyR.data();
    }
    else
        keyOutR = keyOutL;
    for (int i = 0; i < numSamples; ++i)
    {
        keyPostL.pushSample (L[i]);
        L[i] = keyPostL.popSample();
        // A mono strip keeps the R line fed, as its compensation does, so a
        // width flip finds no stale tail there.
        keyPostR.pushSample (R != nullptr ? R[i] : keyOutL[i]);
        const float r = keyPostR.popSample();
        if (R != nullptr) R[i] = r;
    }
    busKeyOutL = L;
    busKeyOutR = R != nullptr ? R : L;
}

bool ChannelStrip::chainWantedUnheard (bool isMidi, int mode, int req) const noexcept
{
    // A pending hardware-insert ping must still reach the slot (transport
    // stopped + IN off is the normal way to ping): the chirp goes only to
    // the insert's device send pair.
    const bool pingRequested = (req == kInsertHardware || mode == kInsertHardware)
                            && hardwareSlot.isPingRequested();
    // A MIDI track counts only while a plugin is loaded to receive the block's
    // MIDI: that is the only thing a panic's note-offs can flush.
    return (isMidi && hasLoadedMidiConsumer()) || needsProcessedMono || pingRequested
        || (freezeCapL != nullptr && freezeCapR != nullptr) || keyTapWanted;
}

void ChannelStrip::restShutChain (int numSamples) noexcept
{
    drainPdcForSkip();
    compAlign.discard();
    runGate (nullptr, nullptr, numSamples);
    currentGrDb.store (0.0f, std::memory_order_relaxed);
}

void ChannelStrip::joinTapeReturn (const float*& srcL, const float*& srcR, bool isMidi,
                                   int numSamples) noexcept
{
    // Like the chain's delay lines, the return takes a new length once nothing
    // of either sounds, so a take on it stays in time with the tracks that
    // still play at the old one. A freeze render's never changes.
    const int insertLatency = pdcInsertSamples.load (std::memory_order_acquire);
    const int compensation = getPdcCompensationSamples();
    const int keyCompensation = keyCompTarget.load (std::memory_order_relaxed);
    const int keyPost = keyPostTarget.load (std::memory_order_relaxed);
    if (freezeCapL != nullptr)
    {
        tapePathSamples = insertLatency + getFreezeCaptureDelaySamples();
        tapeKeyPost = 0;
    }
    else
    {
        const bool chainWaits = srcL != nullptr && (pdcAppliedSamples != compensation + keyCompensation
                                                    || keyPostApplied != keyPost);
        if (! chainWaits && tapeReturn.drained())
        {
            tapePathSamples = insertLatency + compensation + keyCompensation;
            tapeKeyPost = keyPost;
        }
    }
    const int keyDelay = tapePathSamples + osLatencySamples + compStageLatencySamples();
    const int mixDelay = keyDelay + tapeKeyPost;

    if (keyTapWanted && keyOutL != nullptr && tapeReturn.sounding())
    {
        // A key is taken before the mute, so the return joins it at full level
        // whatever level the chain is heard at. The published keys can still be
        // the chain's own buffers, which the recorder reads.
        const auto join = [&] (TapeReturn::Reader reader, int delay, const float*& keyL, const float*& keyR,
                               std::vector<float>& left, std::vector<float>& right) noexcept
        {
            if (keyL != left.data())  dusk::audio::vecCopy (left.data(), keyL, numSamples);
            if (keyR != right.data()) dusk::audio::vecCopy (right.data(), keyR, numSamples);
            tapeReturn.addTo (reader, left.data(), right.data(), delay);
            keyL = left.data();
            keyR = right.data();
        };
        join (TapeReturn::StripKey, keyDelay, keyOutL, keyOutR, keyTapCopyL, keyTapCopyR);
        join (TapeReturn::BusKey, mixDelay, busKeyOutL, busKeyOutR, busKeyCopyL, busKeyCopyR);
    }

    // The engine sends a MIDI track's notes ahead by its instrument's latency,
    // so its chain trails the block without it.
    const int chainDelay = getProcessedLatencySamples() - (isMidi ? insertLatencySamples (activeInsertMode) : 0);
    const auto out = tapeReturn.mix (srcL, srcR, chainDelay, mixDelay);
    srcL = out.left;
    srcR = out.right;
}

void ChannelStrip::clearKeyDelay() noexcept
{
    if (keyPostApplied > 0 && keyPostSilentRun < (std::int64_t) keyPostApplied)
    {
        keyPostL.reset();
        keyPostR.reset();
    }
    keyPostSilentRun = std::max (keyPostSilentRun, (std::int64_t) std::max (1, keyPostApplied));
}

// While the dry is (even partly) aligned, the zeros stand in for the latency's
// onset the way the insert's own cold start does. Otherwise the history must
// fill with real input again before the dry may move onto it.
void ChannelStrip::resetInsertDryHistory() noexcept
{
    if (insertDryAlign.getCurrentValue() <= 0.0f) insertDryFilled = 0;
    if (! insertDryHistoryActive) return;
    std::fill (insertDryHistoryL.begin(), insertDryHistoryL.end(), 0.0f);
    std::fill (insertDryHistoryR.begin(), insertDryHistoryR.end(), 0.0f);
    insertDryWrite = 0;
    insertDryHistoryActive = false;
}

// Drops the alignment without a ramp, which only suits a moment the dry may
// change its delay unheard or with the change already happening: the weight
// has ramped to zero for a mode flip, the insert's latency just left the path,
// or the dry's source itself changed.
void ChannelStrip::discardInsertDryHistory() noexcept
{
    insertDryAlign.setCurrentAndTargetValue (0.0f);
    resetInsertDryHistory();
}

void ChannelStrip::alignInsertDry (int numSamples, bool mono, int latency) noexcept
{
    // Dry alignment shares the existing cross-track PDC capacity.
    if (activeInsertMode == kInsertEmpty
        || latency < 0 || latency > kMaxPdcSamples)
    {
        discardInsertDryHistory();
        return;
    }
    // Hardware clears its dry history when the measured loop latency changes.
    if (activeInsertMode == kInsertHardware && latency != insertDryLatency)
        resetInsertDryHistory();
    insertDryLatency = latency;
    insertDryAlign.setTargetValue (insertDryAlignWanted && insertDryFilled >= latency
                                    ? 1.0f : 0.0f);
    insertDryFilled = std::min (kMaxPdcSamples, insertDryFilled + numSamples);
    const bool ramping = insertDryAlign.isSmoothing();
    const bool aligned = insertDryAlign.getCurrentValue() >= 1.0f;
    // Keep history warm at full wet, including both lines on a mono pass.
    static_assert ((kMaxPdcSamples & (kMaxPdcSamples - 1)) == 0);
    constexpr int mask = kMaxPdcSamples - 1;
    for (int i = 0; i < numSamples; ++i)
    {
        const auto index = (size_t) i;
        const float leftInput = insertScratchL[index];
        const float rightInput = mono ? leftInput : insertScratchR[index];
        const auto read = (size_t) ((insertDryWrite - latency + kMaxPdcSamples) & mask);
        const float left = latency == 0 ? leftInput : insertDryHistoryL[read];
        const float right = latency == 0 ? rightInput : insertDryHistoryR[read];
        insertDryHistoryL[(size_t) insertDryWrite] = leftInput;
        insertDryHistoryR[(size_t) insertDryWrite] = rightInput;
        insertDryWrite = (insertDryWrite + 1) & mask;
        if (ramping)
        {
            const float weight = insertDryAlign.getNextValue();
            insertScratchL[index] = leftInput + weight * (left - leftInput);
            if (! mono) insertScratchR[index] = rightInput + weight * (right - rightInput);
        }
        else if (aligned)
        {
            insertScratchL[index] = left;
            if (! mono) insertScratchR[index] = right;
        }
    }
    insertDryHistoryActive = true;
}

// A rendered block keeps the history running at the insert's latency. A
// dry-pass that keeps that latency in the path (a missed try-lock) freezes it,
// as the plug-in's own state froze. One that takes the latency out (bypass, the
// watchdog, an unload) discards it, so the dry realigns by ramp when the insert
// returns instead of replaying audio from before it left.
void ChannelStrip::followInsertDry (int numSamples, bool mono,
                                     const std::optional<dusk::ProcessedBlock>& rendered) noexcept
{
    if (activeInsertMode == kInsertHardware)
        alignInsertDry (numSamples, mono, hardwareSlot.getLatencySamples());
    else if (rendered.has_value())
    {
        if (rendered->historyReset) resetInsertDryHistory();
        alignInsertDry (numSamples, mono, rendered->latencySamples);
    }
    else if (activeInsertMode == kInsertEmpty || ! hasLoadedEffectMidiConsumer()
             || getInsertPluginLatencySamples() == 0)
        discardInsertDryHistory();
    else
        insertDryAlign.skip (numSamples);
}

void ChannelStrip::drainPdcForSkip() noexcept
{
    resetInsertDryHistory();
    silentTailActive = false;
    silentTailInputSamples = 0;
    silentTailQuietSamples = 0;
    silentTailCompSamples = 0;
    // Same series-tail length the per-track silent skip uses: PDC delay and
    // oversampler are chained, so when both are active the held tail is the SUM.
    // Comparing against kMaxPdcSamples instead would skip the reset once
    // pdcAppliedSamples reached the clamp, leaving the oversampler's FIR history
    // to replay on resume.
    const std::int64_t requiredDrain =
        (pdcAppliedSamples > 0 && osLatencySamples > 0)
            ? (std::int64_t) pdcAppliedSamples + (std::int64_t) osLatencySamples
            : (std::int64_t) std::max (pdcAppliedSamples, osLatencySamples);
    if (requiredDrain > 0 && pdcSilentRun < requiredDrain)
    {
        pdcDelayL.reset();
        pdcDelayR.reset();
        oversampler.reset();
        frozenAlignL.reset();
        frozenAlignR.reset();
        pdcSilentRun = requiredDrain;
    }
    // A closed gate is a silent gap even when the current delay is zero.
    pdcSilentRun = std::max (pdcSilentRun, std::int64_t { 1 });
    clearKeyDelay();
}

// The MIDI dispatch below hands the block's MIDI to whichever slot is loaded,
// in this precedence, effects included: a plugin whose port layout says
// "effect" can still be a sampler with a sidechain input, holding notes that
// only a delivered panic releases. So the muted-track gate asks whether
// anything is loaded, not whether it is an instrument; the insert mode plays
// no part in it.
bool ChannelStrip::hasLoadedMidiConsumer() const noexcept
{
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (nativeClapSlot.isLoaded()) return true;
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
    if (nativeLv2Slot.isLoaded()) return true;
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
    if (nativeVst3Slot.isLoaded()) return true;
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
    if (nativeAuSlot.isLoaded()) return true;
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
    if (nativeMultisampleSlot.isLoaded()) return true;
#endif
    if (builtinSlot.isLoaded()) return true;
    return pluginSlot.isLoaded();
}

bool ChannelStrip::hasLoadedEffectMidiConsumer() const noexcept
{
#if DUSKSTUDIO_HAS_MULTISAMPLE
    if (nativeMultisampleSlot.isLoaded()) return false;
#endif
    return hasLoadedMidiConsumer();
}

const dusk::MidiBuffer* ChannelStrip::takeOwedMidiReset() noexcept
{
    // The multisample host plays on a MIDI track only: when it is what the
    // insert holds, the effect chain below runs nothing that could take the
    // reset, so the debt stays for the engine to pay when the track is fed
    // MIDI again.
    if (! insertOwesMidiReset || ! hasLoadedEffectMidiConsumer()) return nullptr;
    insertOwesMidiReset = false;
    nativeMidiScratch.clear();
    midi::emitHangingReset (nativeMidiScratch, 0);
    return &nativeMidiScratch;
}

void ChannelStrip::fillPluginMidiScratch (const dusk::MidiBuffer* events) noexcept
{
    pluginMidiScratch.clear();
    if (events == nullptr) return;
    for (const auto meta : *events)
        pluginMidiScratch.addEvent (meta.data, meta.numBytes, meta.samplePosition);
}

void ChannelStrip::runGate (float* left, float* right, int numSamples) noexcept
{
    const bool enabled = paramsRef->gateEnabled.load (std::memory_order_acquire);
    if (enabled)
        noiseGate.setParameters (paramsRef->gateThresholdDb.load (std::memory_order_relaxed),
                                 paramsRef->gateAttackMs.load (std::memory_order_relaxed),
                                 paramsRef->gateReleaseMs.load (std::memory_order_relaxed));
    noiseGate.setEngaged (enabled);
    if (left != nullptr)
        noiseGate.process (left, right, numSamples);
    else
        noiseGate.processSilence (numSamples);
}

bool ChannelStrip::willRunChain (const float* inL, const float* inR, bool isMidi,
                                 int numSamples, bool passByGate, bool isFrozen) const noexcept
{
    // The insert gate at the top of the block swaps the mode once its ramps
    // are down, and every test below reads the swapped one.
    const int req = blockInsertRequest();
    const bool swaps = req != activeInsertMode
                    && ! (activeInsertGain.getCurrentValue() > 1.0e-4f
                          || insertDryAlign.getCurrentValue() > 1.0e-4f);
    const int mode = swaps ? req : activeInsertMode;

    if (numSamples == 0) return false;
    if (paramsRef == nullptr || (inL == nullptr && ! isMidi)) return false;
    const bool stereo = (inR != nullptr) || isMidi || isFrozen;
    if ((int) tempMono.size() < numSamples) return false;
    if (stereo && tempStereoBuffer.numSamples() < numSamples) return false;

    if (! chainWantedUnheard (isMidi, mode, req)
        && (! passByGate || tapeReturn.wouldShut (tapeBlock)))
        return false;

    const bool silentSkipEligible = isMidi ? ! hasLoadedMidiConsumer() : mode == kInsertEmpty;
    // Each key source shares its receivers' lane. Its own activity makes the
    // group busy even when all its receivers' inputs are silent.
    if (! silentSkipEligible) return true;

    // A tail still draining runs whatever the input holds; a settled strip
    // runs only on input, or a tape return, that is not exactly silent.
    if (silentTailOwed() || compressorSettingsMoved()
        || tapeReturn.wouldSound (tapeBlock, numSamples))
        return true;

    const auto peakAbs = [numSamples] (const float* buf) -> float
    {
        if (buf == nullptr) return 0.0f;
        const auto rng = findSignedMinMax (buf, numSamples);
        return std::max (std::abs (rng.min), std::abs (rng.max));
    };
    if (! (peakAbs (inL) <= 0.0f)) return true;
    return stereo && inR != nullptr && ! (peakAbs (inR) <= 0.0f);
}

void ChannelStrip::processAndAccumulate (const float* inL,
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
                                         const float* const* deviceInputs,
                                         int   numDeviceInputs,
                                         float* const*       deviceOutputs,
                                         int   numDeviceOutputs,
                                         bool  isFrozen) noexcept
{
    dusk::audio::ScopedNoDenormals noDenormals;
    struct BlockMeters
    {
        ChannelStrip& strip;
        float gatePeak = 0.0f;

        ~BlockMeters()
        {
            if (strip.paramsRef != nullptr)
                strip.paramsRef->meterGateInputPeak.store (gatePeak, std::memory_order_relaxed);
           #if DUSKSTUDIO_HAS_DUSK_DSP
            // Publish once at block exit, including every path that parks the EQ.
            strip.britSpectrumActive.store (strip.wroteBritSpectrum, std::memory_order_relaxed);
            strip.wroteBritSpectrum = false;
           #endif
        }
    };
    BlockMeters meters { *this };

    // Insert-mode crossfade gate. Run once at the top of every block.
    //   - If the user (or session-load) flipped insertMode, ramp the
    //     gate's gain DOWN. Once it reaches zero, swap activeInsertMode
    //     and reset the freshly-activated slot's tail state so it starts
    //     clean. Then ramp UP to 1 on subsequent blocks.
    //   - Steady state: the gate's target follows the active mode -
    //     1.0 when an insert is active (plugin or hardware), 0.0 when
    //     empty (no DSP runs at all).
    const int req = blockInsertRequest();
    latchedInsertRequest = -1;
    const auto tape = std::exchange (tapeBlock, {});
    // Bypass rides the same gate as an empty slot: wet ramps out, dry
    // passes. The insert keeps processing underneath so un-bypass picks
    // up live tails instead of a cold restart.
    const bool insertBypassed = paramsRef != nullptr
        && paramsRef->insertBypassed.load (std::memory_order_relaxed);
    const float engagedTarget = (insertBypassed ? 0.0f : 1.0f);
    if (req != activeInsertMode)
    {
        // The dry drops its alignment over the same ramp, so the swap below
        // never moves the delay of a dry the gate is letting through.
        if (activeInsertGain.getCurrentValue() > 1.0e-4f
            || insertDryAlign.getCurrentValue() > 1.0e-4f)
        {
            activeInsertGain.setTargetValue (0.0f);
            insertDryAlign.setTargetValue (0.0f);
        }
        else
        {
            activeInsertMode = req;
            discardInsertDryHistory();
            if (activeInsertMode == kInsertHardware)
                hardwareSlot.resetTailsAndDelayLine();
            activeInsertGain.setTargetValue (activeInsertMode == kInsertEmpty
                                              ? 0.0f : engagedTarget);
        }
    }
    else
    {
        activeInsertGain.setTargetValue (activeInsertMode == kInsertEmpty
                                          ? 0.0f : engagedTarget);
    }
    insertDryAlignWanted = req == activeInsertMode;

    lastProcessedPtr = nullptr;
    lastProcessedR   = nullptr;
    lastProcessedSamples = 0;
    chainRested = false;
    const bool afterRest = std::exchange (restedInMix, false);
    keyOutL = keyOutR = busKeyOutL = busKeyOutR = nullptr;
    keyOutSamples = 0;
    // Default the output meter to silence; the accumulate paths below overwrite
    // it with the real post-fader peak. Every early return after this (no input,
    // oversized block, not-passing skip, silent-input skip) then reads -inf
    // instead of freezing at the previous block's value.
    currentOutLDb.store (-100.0f, std::memory_order_relaxed);
    currentOutRDb.store (-100.0f, std::memory_order_relaxed);

    // willRunChain predicts the returns from here to the chain; change both
    // together.
    if (numSamples == 0) return;

    const int drySource = isMidi && ! isFrozen ? 0 : (isFrozen ? 2 : 1);
    // The old source's history says nothing about the new one.
    if (drySource != insertDrySource)
    {
        discardInsertDryHistory();
        insertDrySource = drySource;
    }

    if (insertFedMidi && ! isMidi)
        insertOwesMidiReset = true;
    insertFedMidi = isMidi;
    // Whatever an unloaded insert held went with it.
    if (insertOwesMidiReset && ! hasLoadedMidiConsumer())
        insertOwesMidiReset = false;

    // MIDI tracks always run a stereo audio path: the instrument plugin fills
    // L+R from MIDI events and the rest of the strip processes that as a
    // stereo signal. Mono / Stereo audio tracks behave as before. A frozen
    // track also takes the stereo path - inL/inR carry its pre-rendered audio.
    const bool stereo = (inR != nullptr) || isMidi || isFrozen;

    // No params, or an audio track with no input -> ramp the gains down (so
    // the strip fades back in when it next mixes) and bail. MIDI tracks are
    // exempt from the inL == nullptr bail because their audio source comes
    // from the plugin, not an input buffer.
    if (paramsRef == nullptr || (inL == nullptr && ! isMidi))
    {
        parkGainSmoothers (numSamples);
        // Same rationale as the not-passing skip below: output is cut for the
        // whole bail, so the held PDC / oversampler tail is dropped rather than
        // replayed on resume, and the drained latch lets a latency retarget
        // requested while stopped land click-free on the next full pass.
        // With no input there is no programme going on for the compressor to
        // keep up with (a stopped transport, a locate), so it starts again
        // from rest. The gate hears the missing input as silence.
        drainPdcForSkip();
        compAlign.discard();
        tapeReturn.clear();
        if (paramsRef != nullptr && ! isFrozen)
            runGate (nullptr, nullptr, numSamples);
        return;
    }

    if ((int) tempMono.size() < numSamples)
    {
        resetInsertDryHistory();
        compAlign.discard();
        tapeReturn.clear();
        return;  // can't allocate on the audio thread; bail safely (silence)
    }
    if (stereo && tempStereoBuffer.numSamples() < numSamples)
    {
        resetInsertDryHistory();
        compAlign.discard();
        tapeReturn.clear();
        return;
    }

    // A keyed compressor whose key sounds keeps the strip running, as its own
    // input would: the plug-in takes the key in through silence too.
    const float* keyL = nullptr;
    const float* keyR = nullptr;
    const bool keyHolds = keySourceStrip != nullptr && ! readKey (numSamples, keyL, keyR)
                       && ! isFrozen && paramsRef->compEnabled.load (std::memory_order_relaxed);

    // Skip the heavy DSP when the strip isn't passing to master and the
    // recorder doesn't need a processed buffer either. With 24 strips each
    // running a full EQ + comp core, running the chain on every silent track
    // was an xrun-class CPU spike. One that runs unheard mixes nothing: the
    // !passByGate gain targets below keep master/bus/aux accumulation silent.
    const bool pingRequested = (req == kInsertHardware
                                || activeInsertMode == kInsertHardware)
                            && hardwareSlot.isPingRequested();
    const bool chainWanted = chainWantedUnheard (isMidi, activeInsertMode, req);
    if (! passByGate)
        parkGainSmoothers (numSamples);
    if (! passByGate && ! chainWanted)
    {
        // The PDC lines still hold the last pdcAppliedSamples of pre-skip
        // audio (and the oversampler's half-band FIRs hold osLatencySamples
        // more); a plain return would freeze that there and replay it into
        // the mix on the next passing block (un-mute / un-solo). Output is
        // cut for the whole skip, so the tail is dropped: clear the lines
        // and FIR history once and mark them drained, which also lets
        // relatchPdcIfDrained take a pending latency retarget click-free on
        // the next full pass. pdcSilentRun doubles as the once-latch - the
        // full path zeroes it again on the first loud block. The compressor
        // keeps its gain reduction for the input that goes on playing.
        drainPdcForSkip();
        compAlign.pause();
        tapeReturn.clear();
        return;
    }

    const bool hasTape = tapeReturn.push (tape, numSamples);
    if (! passByGate) tapeReturn.restartLevel();
    // Neither a key nor a return that sounds lets the strip rest.
    const bool holds = keyHolds || (hasTape && tapeReturn.sounding());
    const bool chainShut = hasTape && ! chainWanted && tapeReturn.chainShut (getProcessedLatencySamples());

    // Input silence alone does not settle the downstream filters or console.
    const bool silentSkipEligible = isMidi ? ! hasLoadedMidiConsumer()
                                          : activeInsertMode == kInsertEmpty;
    // A strip whose insert holds a plug-in runs it every block, so the
    // plug-in keeps getting the block's MIDI (a note-off, a panic), and rests
    // the chain after it on what the plug-in hands over instead of on the
    // input. A hardware insert never rests: what comes back from outboard is
    // not the strip's to call silent. Neither does a plug-in slot with nothing
    // loaded, a frozen track (its chain is baked) or a freeze render, which
    // takes every block.
    const bool insertSkipEligible = ! silentSkipEligible && ! needsProcessedMono && ! isFrozen && ! pingRequested
                                 && hasLoadedMidiConsumer()
                                 && (isMidi || (activeInsertMode == kInsertPlugin && req == kInsertPlugin))
                                 && freezeCapL == nullptr && freezeCapR == nullptr;
    const float insertFloor = insertSkipEligible && isMidi && builtinSlot.isLoaded()
                           && canRestOnInstrumentNoise (*paramsRef)
                            ? kInstrumentFloor : 0.0f;
    bool sourceSilent = false;
    if (chainShut)
    {
        restShutChain (numSamples);
        if (! tapeReturn.sounding())
        {
            restedInMix = passByGate;
            return;
        }
    }
    else if (silentSkipEligible)
    {
        // An instrument that the render's own prepare could not keep has left a MIDI
        // track nothing to run, and what follows would take that for silence.
        if (isMidi && ! isFrozen && insertExpected && heard)
            insertLost.store (hosting::InsertLoss::stopped, std::memory_order_relaxed);
        const auto peakAbs = [] (const float* buf, int n) -> float
        {
            if (buf == nullptr || n <= 0) return 0.0f;
            const auto rng = findSignedMinMax (buf, n);
            return std::max (std::abs (rng.min), std::abs (rng.max));
        };
        const float peakL = peakAbs (inL, numSamples);
        const float peakR = (stereo && inR != nullptr) ? peakAbs (inR, numSamples) : 0.0f;
        sourceSilent = peakL <= 0.0f && peakR <= 0.0f && ! holds;
        // Smoothers stay frozen once the audible tail has settled.
        if (silentTailSettled (sourceSilent, numSamples, ! isFrozen, passByGate))
        {
            pdcSilentRun += numSamples;
            if (! isFrozen)
                runGate (nullptr, nullptr, numSamples);
            return;
        }
    }
    else if (! insertSkipEligible)
        restartSilentTail();

    updateGainTargets (passByGate, afterRest);
    const bool eqEnabled = paramsRef->eqEnabled.load (std::memory_order_acquire);
#if DUSKSTUDIO_HAS_DUSK_DSP
    updateEqParameters (eqEnabled);

    // Comp engaged this block: it runs after the EQ's oversampling wrap.
    const bool compEnabled = paramsRef->compEnabled.load (std::memory_order_relaxed);
#endif

    // Source-pointer set used by the accumulation loop below. For mono,
    // both point at tempMono (so srcL[i] and srcR[i] are the same sample -
    // the existing equal-power pan distributes the mono signal to L/R).
    // For stereo, they point at the two channels of tempStereoBuffer; the
    // pan gains then act as a per-channel balance.
    const float* srcL = nullptr;
    const float* srcR = nullptr;

    if (! chainShut && ! stereo)
    {
        std::memcpy (tempMono.data(), inL, sizeof (float) * (size_t) numSamples);

        // Phase invert (Ø) - flip polarity before EQ/comp/fader so the rest of
        // the chain sees the corrected-polarity signal.
        if (paramsRef->phaseInvert.load (std::memory_order_relaxed))
            dusk::audio::vecNegate (tempMono.data(), tempMono.data(), numSamples);

        // Per-channel insert (post-phase-invert, pre-EQ). insertMode picks
        // plugin or hardware; activeInsertGain ramps the post-insert signal
        // against the pre-insert copy so mode flips are click-free and an
        // empty slot just bypasses both.
        //
        // The early-return at the top of this function bails on numSamples
        // larger than tempMono / insertScratchL (sized identically at
        // prepare()), so the assertion below is the invariant guard for
        // debug builds; release relies on the bail.
        jassert (numSamples <= (int) insertScratchL.size());

        std::memcpy (insertScratchL.data(), tempMono.data(),
                      sizeof (float) * (size_t) numSamples);
        std::optional<dusk::ProcessedBlock> insertResult;
        if (activeInsertMode == kInsertPlugin)
        {
            const auto* owedReset = takeOwedMidiReset();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            if (nativeClapSlot.isLoaded())
            {
                // Native CLAP is stereo-only - duplicate mono to L+R, process, average
                // back (same collapse as the hardware mono path). insertScratchR is free
                // here (only the hardware branch uses it).
                std::memcpy (insertScratchR.data(), tempMono.data(), sizeof (float) * (size_t) numSamples);
                insertResult = nativeClapSlot.processStereo (tempMono.data(), insertScratchR.data(),
                                              tempMono.data(), insertScratchR.data(), numSamples,
                                              owedReset, transport);
                for (int i = 0; i < numSamples; ++i)
                    tempMono[(size_t) i] = 0.5f
                        * (tempMono[(size_t) i] + insertScratchR[(size_t) i]);
            }
            else
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
            if (nativeLv2Slot.isLoaded())
            {
                // Same stereo-only mono fold as the CLAP branch above.
                std::memcpy (insertScratchR.data(), tempMono.data(), sizeof (float) * (size_t) numSamples);
                insertResult = nativeLv2Slot.processStereo (tempMono.data(), insertScratchR.data(),
                                             tempMono.data(), insertScratchR.data(), numSamples,
                                             owedReset, transport);
                for (int i = 0; i < numSamples; ++i)
                    tempMono[(size_t) i] = 0.5f
                        * (tempMono[(size_t) i] + insertScratchR[(size_t) i]);
            }
            else
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
            if (nativeVst3Slot.isLoaded())
            {
                // Same stereo-only mono fold as the CLAP branch above.
                std::memcpy (insertScratchR.data(), tempMono.data(), sizeof (float) * (size_t) numSamples);
                insertResult = nativeVst3Slot.processStereo (tempMono.data(), insertScratchR.data(),
                                              tempMono.data(), insertScratchR.data(), numSamples,
                                              owedReset, transport);
                for (int i = 0; i < numSamples; ++i)
                    tempMono[(size_t) i] = 0.5f
                        * (tempMono[(size_t) i] + insertScratchR[(size_t) i]);
            }
            else
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
            if (nativeAuSlot.isLoaded())
            {
                std::memcpy (insertScratchR.data(), tempMono.data(),
                             sizeof (float) * (size_t) numSamples);
                insertResult = nativeAuSlot.processStereo (tempMono.data(), insertScratchR.data(),
                                            tempMono.data(), insertScratchR.data(), numSamples,
                                            owedReset, transport);
                for (int i = 0; i < numSamples; ++i)
                    tempMono[(size_t) i] = 0.5f
                        * (tempMono[(size_t) i] + insertScratchR[(size_t) i]);
            }
            else
#endif
            if (builtinSlot.isLoaded())
            {
                // Same stereo-only mono fold as the CLAP branch above.
                std::memcpy (insertScratchR.data(), tempMono.data(), sizeof (float) * (size_t) numSamples);
                insertResult = builtinSlot.processStereo (tempMono.data(), insertScratchR.data(),
                                           tempMono.data(), insertScratchR.data(), numSamples,
                                           owedReset, transport);
                for (int i = 0; i < numSamples; ++i)
                    tempMono[(size_t) i] = 0.5f
                        * (tempMono[(size_t) i] + insertScratchR[(size_t) i]);
            }
            else
            {
                fillPluginMidiScratch (owedReset);
                insertResult = pluginSlot.processMonoBlock (tempMono.data(), numSamples, pluginMidiScratch, transport);
            }
            if (! insertBypassed)
                noteInsertPlayed ([&] { return exceeds (insertScratchL.data(), numSamples, kInsertSound); },
                                  tempMono.data(), tempMono.data(), numSamples);
        }
        else if (activeInsertMode == kInsertHardware)
        {
            // Mono path: duplicate to L+R, run the stereo hardware insert,
            // collapse back to mono by averaging. Hardware return is
            // inherently stereo (it routes to a physical input pair) so
            // the average is the most faithful mono interpretation.
            std::memcpy (insertScratchR.data(), tempMono.data(),
                          sizeof (float) * (size_t) numSamples);
            hardwareSlot.processStereoBlock (tempMono.data(), insertScratchR.data(),
                                              numSamples,
                                              deviceInputs, numDeviceInputs,
                                              deviceOutputs, numDeviceOutputs);
            for (int i = 0; i < numSamples; ++i)
                tempMono[(size_t) i] = 0.5f
                    * (tempMono[(size_t) i] + insertScratchR[(size_t) i]);
        }
        followInsertDry (numSamples, true, insertResult);
        // Crossfade pre-insert vs post-insert by the gate.
        for (int i = 0; i < numSamples; ++i)
        {
            const float g = activeInsertGain.getNextValue();
            tempMono[(size_t) i] = (1.0f - g) * insertScratchL[(size_t) i]
                                   +        g  * tempMono[(size_t) i];
        }

        // PDC: delay this track's post-insert signal so it lines up with the
        // session's deepest-latency track on every downstream route.
        {
            const auto rng = findSignedMinMax (tempMono.data(), numSamples);
            const float pk = std::max (std::abs (rng.min), std::abs (rng.max));
            meters.gatePeak = pk;
            if (insertSkipEligible)
                sourceSilent = pk <= 0.0f && ! holds;
            // Before the rest below, so a resting strip still takes a new
            // delay and goes on reporting the one it will play at. What the
            // strip calls silence is a silent gap to the delay too.
            relatchPdcIfDrained (sourceSilent ? 0.0f : pk, numSamples);
            if (insertSkipEligible && silentTailSettled (sourceSilent, numSamples, true, passByGate))
            {
                runGate (nullptr, nullptr, numSamples);
                lastProcessedPtr = tempMono.data();
                lastProcessedSamples = numSamples;
                return;
            }
            // While freeze-capturing the delay holds only what keeps the key in
            // time (relatchPdcIfDrained): the rest is an inter-track alignment
            // shift, not part of the track's audio. Baking it in would
            // double-apply it on frozen playback (which re-runs PDC), and the
            // frozen-track PDC differs anyway (bypassed plugin -> 0 native
            // latency). Playback applies the right amount once.
            if (pdcAppliedSamples > 0)
                for (int i = 0; i < numSamples; ++i)
                {
                    pdcDelayL.pushSample (tempMono[(size_t) i]);
                    // Keep the R line fed with the same signal: a mono ->
                    // stereo width flip that keeps the PDC length (so
                    // relatchPdcIfDrained never resets) would otherwise
                    // replay the R line's stale tail.
                    pdcDelayR.pushSample (tempMono[(size_t) i]);
                    pdcDelayR.popSample();
                    tempMono[(size_t) i] = pdcDelayL.popSample();
                }
        }

        runGate (tempMono.data(), nullptr, numSamples);
#if DUSKSTUDIO_HAS_DUSK_DSP
        runEq (tempMono.data(), nullptr, numSamples);
        runCompressor (tempMono.data(), nullptr, numSamples, compEnabled, keyL, keyR);
#endif
        publishKey (tempMono.data(), nullptr, numSamples);

        srcL = tempMono.data();
        srcR = tempMono.data();
        lastProcessedPtr = tempMono.data();
        lastProcessedSamples = numSamples;
    }
    else if (! chainShut)
    {
        // Stereo / MIDI path. Stereo tracks copy inL/inR into the pre-
        // allocated scratch and run the (insert) plugin in place. MIDI
        // tracks zero the scratch and let the (instrument) plugin fill it
        // from the filtered per-track MIDI events. Both then proceed
        // through the same EQ + Comp + accumulate pipeline.
        auto* L = tempStereoBuffer.channel (0);
        auto* R = tempStereoBuffer.channel (1);

        if (isFrozen)
        {
            // Frozen track: inL/inR are the pre-rendered (instrument + EQ +
            // comp) audio. Copy it in as the source; the baked plugin and the
            // EQ/comp stage below stay skipped. A HARDWARE insert still runs -
            // it is only ever engaged by an explicit post-freeze user action,
            // and the frozen WAV is an audio source like any other. A plugin
            // slot cannot run here: the strip can't tell a newly added effect
            // from a still-loaded baked native instrument, which would render
            // silence over the WAV. PDC and fader/pan/sends still run.
            if (inL != nullptr) std::memcpy (L, inL, sizeof (float) * (size_t) numSamples);
            else                dusk::audio::vecClear (L, numSamples);
            if (inR != nullptr) std::memcpy (R, inR, sizeof (float) * (size_t) numSamples);
            else                std::memcpy (R, L,   sizeof (float) * (size_t) numSamples);

            // The baked instrument's editor still opens; what its keyboard
            // plays now must not sound in a burst once the track unfreezes.
            builtinSlot.skipBlock();

            if (activeInsertMode == kInsertHardware)
            {
                jassert (numSamples <= (int) insertScratchL.size());
                std::memcpy (insertScratchL.data(), L, sizeof (float) * (size_t) numSamples);
                std::memcpy (insertScratchR.data(), R, sizeof (float) * (size_t) numSamples);
                hardwareSlot.processStereoBlock (L, R, numSamples,
                                                  deviceInputs, numDeviceInputs,
                                                  deviceOutputs, numDeviceOutputs);
                alignInsertDry (numSamples, false, hardwareSlot.getLatencySamples());
                for (int i = 0; i < numSamples; ++i)
                {
                    const float g = activeInsertGain.getNextValue();
                    L[i] = (1.0f - g) * insertScratchL[(size_t) i] + g * L[i];
                    R[i] = (1.0f - g) * insertScratchR[(size_t) i] + g * R[i];
                }
            }
            else
            {
                // Keep the insert-gate smoothers ticking so an un-freeze or a
                // hardware engage mid-session resumes click-free.
                for (int i = 0; i < numSamples; ++i)
                    activeInsertGain.getNextValue();
                insertDryAlign.skip (numSamples);
            }
        }
        else if (isMidi)
        {
            dusk::audio::vecClear (L, numSamples);
            dusk::audio::vecClear (R, numSamples);
            // Instrument plugins read MIDI and write audio. Phase invert is
            // a no-op against generated content, so we don't apply it here.
            // The instrument plugin IS the audio source - the crossfade
            // gate doesn't apply (no dry to blend with, no "empty" valid
            // for a MIDI track that has an instrument loaded). We still
            // tick the smoother to keep its state in sync in case the
            // track later flips to audio mode. A native host owns the slot
            // when loaded - same precedence as the effect-insert path.
            // Bridge the block's MIDI into dusk once for whichever native host
            // runs. This is the last hop before the instrument, so a torn copy
            // here is a hung note: the bridge is whole-block-or-nothing.
            dusk::copyEventsWhole (trackMidi, nativeMidiScratch);
#if DUSKSTUDIO_HAS_NATIVE_CLAP
            if (nativeClapSlot.isLoaded())
                nativeClapSlot.processStereo (L, R, L, R, numSamples, &nativeMidiScratch, transport);
            else
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
            if (nativeLv2Slot.isLoaded())
                nativeLv2Slot.processStereo (L, R, L, R, numSamples, &nativeMidiScratch, transport);
            else
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
            if (nativeVst3Slot.isLoaded())
                nativeVst3Slot.processStereo (L, R, L, R, numSamples, &nativeMidiScratch, transport);
            else
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
            if (nativeAuSlot.isLoaded())
                nativeAuSlot.processStereo (L, R, L, R, numSamples, &nativeMidiScratch, transport);
            else
#endif
#if DUSKSTUDIO_HAS_MULTISAMPLE
            if (nativeMultisampleSlot.isLoaded())
            {
                nativeMultisampleSlot.processStereo (L, R, L, R, numSamples, &nativeMidiScratch, transport);
                // A failure nobody hears stays with the instrument: its note may
                // still sound when the strip is heard again.
                if (auto* instrument = nativeMultisampleSlot.getInstance(); heard && instrument != nullptr)
                    multisampleReadFailures.fetch_add (instrument->takeFailedSampleReads(), std::memory_order_relaxed);
            }
            else
#endif
            if (builtinSlot.isLoaded())
                builtinSlot.processStereo (L, R, L, R, numSamples, &nativeMidiScratch, transport);
            else
            pluginSlot.processStereoBlock (L, R, numSamples, trackMidi, transport);
            noteInsertPlayed ([this]
            {
                for (const auto event : nativeMidiScratch)
                    if (event.numBytes >= 3 && (event.data[0] & 0xF0) == 0x90 && event.data[2] > 0) return true;
                return false;
            }, L, R, numSamples);
            insertOwesMidiReset = false;
            for (int i = 0; i < numSamples; ++i)
                activeInsertGain.getNextValue();
            insertDryAlign.skip (numSamples);
        }
        else
        {
            std::memcpy (L, inL, sizeof (float) * (size_t) numSamples);
            std::memcpy (R, inR, sizeof (float) * (size_t) numSamples);

            if (paramsRef->phaseInvert.load (std::memory_order_relaxed))
            {
                dusk::audio::vecNegate (L, L, numSamples);
                dusk::audio::vecNegate (R, R, numSamples);
            }

            // Invariant guard: tempStereoBuffer + insertScratchL/R sized
            // identically at prepare(); the early-return at the top of this
            // function bails on oversized blocks before this point.
            jassert (numSamples <= (int) insertScratchL.size());

            // Stash pre-insert for the crossfade gate.
            std::memcpy (insertScratchL.data(), L, sizeof (float) * (size_t) numSamples);
            std::memcpy (insertScratchR.data(), R, sizeof (float) * (size_t) numSamples);
            std::optional<dusk::ProcessedBlock> insertResult;

            if (activeInsertMode == kInsertPlugin)
            {
                const auto* owedReset = takeOwedMidiReset();
#if DUSKSTUDIO_HAS_NATIVE_CLAP
                if (nativeClapSlot.isLoaded())
                    insertResult = nativeClapSlot.processStereo (L, R, L, R, numSamples, owedReset, transport);
                else
#endif
#if DUSKSTUDIO_HAS_NATIVE_LV2
                if (nativeLv2Slot.isLoaded())
                    insertResult = nativeLv2Slot.processStereo (L, R, L, R, numSamples, owedReset, transport);
                else
#endif
#if DUSKSTUDIO_HAS_NATIVE_VST3
                if (nativeVst3Slot.isLoaded())
                    insertResult = nativeVst3Slot.processStereo (L, R, L, R, numSamples, owedReset, transport);
                else
#endif
#if DUSKSTUDIO_HAS_NATIVE_AU
                if (nativeAuSlot.isLoaded())
                    insertResult = nativeAuSlot.processStereo (L, R, L, R, numSamples, owedReset, transport);
                else
#endif
                if (builtinSlot.isLoaded())
                    insertResult = builtinSlot.processStereo (L, R, L, R, numSamples, owedReset, transport);
                else
                {
                    fillPluginMidiScratch (owedReset);
                    insertResult = pluginSlot.processStereoBlock (L, R, numSamples, pluginMidiScratch, transport);
                }
                if (! insertBypassed)
                    noteInsertPlayed ([&]
                    {
                        return exceeds (insertScratchL.data(), numSamples, kInsertSound)
                            || exceeds (insertScratchR.data(), numSamples, kInsertSound);
                    }, L, R, numSamples);
            }
            else if (activeInsertMode == kInsertHardware)
            {
                hardwareSlot.processStereoBlock (L, R, numSamples,
                                                  deviceInputs, numDeviceInputs,
                                                  deviceOutputs, numDeviceOutputs);
            }
            followInsertDry (numSamples, false, insertResult);
            // Crossfade pre vs post by the gate (empty mode collapses to
            // pre, plugin/hardware ramp from pre to their processed output).
            for (int i = 0; i < numSamples; ++i)
            {
                const float g = activeInsertGain.getNextValue();
                L[i] = (1.0f - g) * insertScratchL[(size_t) i] + g * L[i];
                R[i] = (1.0f - g) * insertScratchR[(size_t) i] + g * R[i];
            }
        }

        const bool checkAfterEq = insertFloor > 0.0f && eqEnabled;
        // PDC: delay this track's post-insert L/R to align with the session's
        // deepest-latency track (covers the MIDI-instrument branch above too -
        // its compensation is relative to its own already-scheduling-shifted
        // output, which the aggregator treats as zero latency).
        {
            const auto rL = findSignedMinMax (L, numSamples);
            const auto rR = findSignedMinMax (R, numSamples);
            const float pk = std::max ({ std::abs (rL.min), std::abs (rL.max),
                                          std::abs (rR.min), std::abs (rR.max) });
            if (! isFrozen)
                meters.gatePeak = pk;
            if (insertSkipEligible)
                sourceSilent = pk <= insertFloor && ! holds;
            relatchPdcIfDrained (sourceSilent ? 0.0f : pk, numSamples);
            if (insertSkipEligible && ! checkAfterEq
                && silentTailSettled (sourceSilent, numSamples, ! isFrozen, passByGate))
            {
                runGate (nullptr, nullptr, numSamples);
                lastProcessedPtr = L;
                lastProcessedR   = R;
                lastProcessedSamples = numSamples;
                return;
            }
            // See the mono path: while freeze-capturing the baked WAV takes no
            // inter-track compensation, and frozen playback applies it once.
            if (pdcAppliedSamples > 0)
                for (int i = 0; i < numSamples; ++i)
                {
                    pdcDelayL.pushSample (L[i]);  L[i] = pdcDelayL.popSample();
                    pdcDelayR.pushSample (R[i]);  R[i] = pdcDelayR.popSample();
                }
        }

        // The freeze render bakes the gate, EQ and compressor into the WAV.
        if (! isFrozen)
        {
            runGate (L, R, numSamples);
#if DUSKSTUDIO_HAS_DUSK_DSP
            runEq (L, R, numSamples);
#endif
        }
#if DUSKSTUDIO_HAS_DUSK_DSP
        else if (osLatencySamples > 0)
        {
            for (int i = 0; i < numSamples; ++i)
            {
                frozenAlignL.pushSample (L[i]);  L[i] = frozenAlignL.popSample();
                frozenAlignR.pushSample (R[i]);  R[i] = frozenAlignR.popSample();
            }
        }

#endif
        if (checkAfterEq)
        {
            if (sourceSilent)
            {
                const auto l = findSignedMinMax (L, numSamples);
                const auto r = findSignedMinMax (R, numSamples);
                sourceSilent = std::max ({ std::abs (l.min), std::abs (l.max),
                                           std::abs (r.min), std::abs (r.max) }) <= insertFloor;
            }
            if (silentTailSettled (sourceSilent, numSamples, ! isFrozen, passByGate))
            {
                lastProcessedPtr = L;
                lastProcessedR = R;
                lastProcessedSamples = numSamples;
                return;
            }
        }
#if DUSKSTUDIO_HAS_DUSK_DSP
        runCompressor (L, R, numSamples, compEnabled && ! isFrozen, keyL, keyR);
#endif
        publishKey (L, R, numSamples);

        srcL = L;
        srcR = R;
        // Recorder reads getLastProcessedMono() / getLastProcessedR() -
        // both pointers are valid for stereo tracks so the recorder can
        // capture both channels when printEffects is engaged.
        lastProcessedPtr = L;
        lastProcessedR   = R;
        lastProcessedSamples = numSamples;
    }

    if ((silentSkipEligible || insertSkipEligible) && sourceSilent && silentTailActive)
    {
        const auto rangeL = findSignedMinMax (srcL, numSamples);
        const auto rangeR = findSignedMinMax (srcR, numSamples);
        const float peak = std::max ({ std::abs (rangeL.min), std::abs (rangeL.max),
                                      std::abs (rangeR.min), std::abs (rangeR.max) });
        silentTailQuietSamples = peak <= std::max (insertFloor, kTailSilence)
            ? std::min (silentTailHoldSamples, silentTailQuietSamples + numSamples) : 0;
        countCompressorTail (numSamples);
    }

    if (hasTape)
        joinTapeReturn (srcL, srcR, isMidi, numSamples);

    // Offline freeze render tap: srcL/srcR are the post-EQ/comp, pre-fader
    // signal - exactly what the freeze WAV must bake. Captured regardless of
    // the pass gate below so a soloed-out render block is still written. Costs
    // nothing live (freezeCapL is nullptr unless a render set it).
    if (freezeCapL != nullptr && freezeCapR != nullptr && srcL != nullptr)
    {
        dusk::audio::vecCopy (freezeCapL, srcL, numSamples);
        const float* captureR = srcR != nullptr ? srcR : srcL;
        dusk::audio::vecCopy (freezeCapR, captureR, numSamples);
    }

    if (! passByGate)
        return;

    // Hoist the bus-active set out of the inner sample loop. The common
    // case (and the only case for a bare-bones session) is "no bus
    // assigned" - tracks pass straight to master. We branch once per
    // block on whether any bus is active OR smoothing; if not we run a
    // master-only fast path that skips the per-sample 4-bus scan and the
    // (1 - maxBusG) crossfade math entirely. Bus smoothers must still
    // tick to follow target so re-engaging a bus is click-free.
    bool anyBusActive = false;
    bool anyBusSmoothing = false;
    for (int a = 0; a < kNumBuses; ++a)
    {
        if (busGain[(size_t) a].getCurrentValue() > 0.0f) anyBusActive = true;
        if (busGain[(size_t) a].isSmoothing())            anyBusSmoothing = true;
    }
    bool anyAuxActive = false;
    bool anyAuxSmoothing = false;
    for (int a = 0; a < kNumAuxSends; ++a)
    {
        if (auxSendGain[(size_t) a].getCurrentValue() > 0.0f) anyAuxActive = true;
        if (auxSendGain[(size_t) a].isSmoothing())            anyAuxSmoothing = true;
    }

    // Post-fader / post-pan output peak, captured in whichever accumulate path
    // runs below, then published as the strip's output meter (the UI shows it
    // during playback). It's the level BEFORE the master/bus routing split, so
    // it reflects the track's contribution regardless of where it's routed.
    float outPeakL = 0.0f, outPeakR = 0.0f;
    // Both sides or neither: a live disarm (realtime bounce) nulls the pair
    // non-atomically, so one load can land each side of it.
    float* scL = stemCapL.load (std::memory_order_acquire);
    float* scR = stemCapR.load (std::memory_order_acquire);
    if (scL == nullptr || scR == nullptr)
        scL = scR = nullptr;
    const auto publishOutMeter = [this] (float pL, float pR)
    {
        currentOutLDb.store (pL > 1e-5f ? dusk::audio::gainToDecibels (pL, -100.0f) : -100.0f,
                             std::memory_order_relaxed);
        currentOutRDb.store (pR > 1e-5f ? dusk::audio::gainToDecibels (pR, -100.0f) : -100.0f,
                             std::memory_order_relaxed);
    };

    if (! anyBusActive && ! anyBusSmoothing && ! anyAuxActive && ! anyAuxSmoothing)
    {
        // Master-only fast path - no bus, no aux. The common steady state
        // for a track that's just summing direct to master. srcL == srcR
        // for mono (existing equal-power pan distributes mono -> L/R); for
        // stereo, srcL / srcR are the two channels of tempStereoBuffer
        // and pan acts as a per-channel balance.
        for (int i = 0; i < numSamples; ++i)
        {
            const float fg = faderGain.getNextValue();
            const float gL = panGainL.getNextValue() * fg;
            const float gR = panGainR.getNextValue() * fg;
            const float oL = srcL[i] * gL;
            const float oR = srcR[i] * gR;
            masterL[i] += oL;
            masterR[i] += oR;
            if (scL != nullptr) { scL[i] += oL; scR[i] += oR; }
            outPeakL = std::max (outPeakL, std::abs (oL));
            outPeakR = std::max (outPeakR, std::abs (oR));
        }
        publishOutMeter (outPeakL, outPeakR);
        return;
    }

    for (int i = 0; i < numSamples; ++i)
    {
        const float fg = faderGain.getNextValue();
        // Capture pan-only gains so we can build pre-fader stereo for the
        // aux sends without ticking the smoother twice. wetL/wetR include
        // the fader; wetLPre/wetRPre are post-pan, pre-fader (used by aux
        // sends with auxSendPre[i]==true).
        const float pL = panGainL.getNextValue();
        const float pR = panGainR.getNextValue();
        const float gL = pL * fg;
        const float gR = pR * fg;
        const float sL = srcL[i];
        const float sR = srcR[i];
        const float wetLPre = sL * pL;
        const float wetRPre = sR * pR;
        const float wetL = sL * gL;
        const float wetR = sR * gR;
        if (scL != nullptr) { scL[i] += wetL; scR[i] += wetR; }
        outPeakL = std::max (outPeakL, std::abs (wetL));
        outPeakR = std::max (outPeakR, std::abs (wetR));

        // Bus routing is EXCLUSIVE with master routing: a track assigned to
        // any bus must not also hit the master direct, otherwise the signal
        // would arrive at master twice (once direct, once via the bus's own
        // sum-into-master in AudioEngine), producing a +3 dB doubling. We
        // gate the master accumulation by (1 - maxBusGain) so a fully-on
        // bus assignment fully removes the direct send, and a mid-ramp
        // toggle produces a smooth crossfade between routes.
        float perBusG[kNumBuses];
        float maxBusG = 0.0f;
        for (int a = 0; a < kNumBuses; ++a)
        {
            perBusG[a] = busGain[(size_t) a].getNextValue();
            if (perBusG[a] > maxBusG) maxBusG = perBusG[a];
        }
        const float toMaster = std::max (0.0f, 1.0f - maxBusG);

        masterL[i] += wetL * toMaster;
        masterR[i] += wetR * toMaster;

        for (int a = 0; a < kNumBuses; ++a)
        {
            if (perBusG[a] > 0.0f)
            {
                busL[(size_t) a][i] += wetL * perBusG[a];
                busR[(size_t) a][i] += wetR * perBusG[a];
            }
        }

        // Aux sends. Each send's gain ticks every sample so a knob ramp is
        // smooth; pre/post-fader is captured per-block (auxSendPre[]). A
        // send is independent of bus-vs-master routing - turning up an aux
        // send doesn't reduce the master / bus signal, since auxes are FX
        // returns that mix back into master via their own AuxLaneStrip pass.
        for (int a = 0; a < kNumAuxSends; ++a)
        {
            const float sg = auxSendGain[(size_t) a].getNextValue();
            if (sg <= 0.0f) continue;
            if (auxSendPre[(size_t) a])
            {
                auxLaneL[(size_t) a][i] += wetLPre * sg;
                auxLaneR[(size_t) a][i] += wetRPre * sg;
            }
            else
            {
                auxLaneL[(size_t) a][i] += wetL * sg;
                auxLaneR[(size_t) a][i] += wetR * sg;
            }
        }
    }
    publishOutMeter (outPeakL, outPeakR);
}
} // namespace duskstudio
