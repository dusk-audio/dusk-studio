#include "MasterBus.h"
#include "../foundation/Decibels.h"
#include "../foundation/ScopedNoDenormals.h"
#if DUSKSTUDIO_HAS_DUSK_DSP && ! DUSKSTUDIO_HAS_MULTIQ_TUBE_RACK
 #include <daf-plugin/MultiQParams.hpp>
#endif
#include <algorithm>
#include <cmath>
#include <iterator>

namespace duskstudio
{
namespace
{
const CompStageBlock kNoCompStage {};
} // namespace

MasterBus::MasterBus() = default;

void MasterBus::bind (const MasterBusParams& params) noexcept
{
    paramsRef = &params;
}

void MasterBus::prepare (double sampleRate, int blockSize, int oversamplingFactor)
{
    sampleRateForMeter = sampleRate > 0.0 ? sampleRate : 44100.0;
    vuRmsLinL = vuRmsLinR = 0.0f;
    {
        const int bs = std::max (1, blockSize);
        meterBlockSize = bs;
        meterRmsAlpha  = std::exp (-((float) bs / (float) sampleRateForMeter) / 0.3f);
    }
    faderGain.reset (sampleRate, 0.020);
    faderGain.setCurrentAndTargetValue (1.0f);

#if DUSKSTUDIO_HAS_DUSK_DSP
    // Tape Machine 2 runs its own fixed oversampling, so the global factor does
    // not reach it.
    tapeMaxBlock = std::max (1, blockSize);
    tape.prepare (sampleRate, tapeMaxBlock);
    tapeDryL.resize ((size_t) tapeMaxBlock);
    tapeDryR.resize ((size_t) tapeMaxBlock);

    // 20 ms toggle crossfade. Primed to the live tape state on the first block
    // (prepare can't see paramsRef reliably) so loading a session with tape ON
    // doesn't fade in from dry.
    tapeMix.reset (sampleRate, 0.020);
    tapeMixPrimed = false;

    // Resolve the tape's engaged latency now that prepare() has measured it,
    // and size the dry delay to match so the crossfade is phase-coherent and
    // bit-perfect.
    tapeLatencySamples = std::max (0, tape.latencySamples());
    tapeMissedInput = false;
    tapeHoldSamples = 0;
    {
        const int maxDelay = std::max (1, tapeLatencySamples);
        tapeDryDelayL.setMaximumDelayInSamples (maxDelay);
        tapeDryDelayR.setMaximumDelayInSamples (maxDelay);
        tapeDryDelayL.setDelay (tapeLatencySamples);
        tapeDryDelayR.setDelay (tapeLatencySamples);
        tapeDryDelayL.reset();
        tapeDryDelayR.reset();
    }

    const int bsClamped = std::max (1, blockSize);
    #if DUSKSTUDIO_HAS_MULTIQ_TUBE_RACK
    const int eqMode = oversamplingFactor == 4 ? 2 : oversamplingFactor == 2 ? 1 : 0;
    tubeEQ.prepare (sampleRate, bsClamped, 2);
    tubeEQ.setOversampling (eqMode);
    osLatencySamples = static_cast<int> (std::lround (tubeEQ.oversamplingDelay (eqMode)));
    eqNeedsReset = false;
    eqHoldSamples = 0;
    eqHeldDryL.resize (static_cast<std::size_t> (osLatencySamples));
    eqHeldDryR.resize (static_cast<std::size_t> (osLatencySamples));
    const int maxEqDelay = osLatencySamples;
    #else
    currentOxFactor = (oversamplingFactor == 2 || oversamplingFactor == 4)
                       ? oversamplingFactor : 1;
    oversampler.setFactor (currentOxFactor);
    oversampler.prepare (bsClamped);
    osLatencySamples = (currentOxFactor > 1)
        ? std::min (kMaxOsLatency, (int) std::lround (oversampler.latency()))
        : 0;
    prevWrapActive = false;
    const int maxEqDelay = kMaxOsLatency;

    const double prepSr = sampleRate * (double) currentOxFactor;
    const int    prepBs = bsClamped * currentOxFactor;

    tubeEQ.prepare (prepSr, prepBs, 2);
    tubeEQ.reset();
    #endif

    osSkipDelayL.setMaximumDelayInSamples (maxEqDelay);
    osSkipDelayR.setMaximumDelayInSamples (maxEqDelay);
    osSkipDelayL.setDelay (osLatencySamples);
    osSkipDelayR.setDelay (osLatencySamples);

    busComp.prepare (sampleRate, bsClamped, 2);
    compAlign.prepare (bsClamped, busComp.latencySamples());
#else
    (void) oversamplingFactor;
    compAlign.prepare (std::max (1, blockSize), 0);
#endif
}

#if DUSKSTUDIO_HAS_DUSK_DSP
void MasterBus::updateEqParameters (bool enabled) noexcept
{
    if (paramsRef == nullptr) return;

    duskaudio::MultiQTube::Parameters p {};
    p.lfBoostGain      = paramsRef->eqLfBoost.load (std::memory_order_relaxed);
    p.lfBoostFreq      = paramsRef->eqLfFreq.load (std::memory_order_relaxed);
    p.lfAttenGain      = paramsRef->eqLfAtten.load (std::memory_order_relaxed);
    p.hfBoostGain      = paramsRef->eqHfBoost.load (std::memory_order_relaxed);
    p.hfBoostFreq      = paramsRef->eqHfBoostFreq.load (std::memory_order_relaxed);
    p.hfBoostBandwidth = paramsRef->eqHfBoostBandwidth.load (std::memory_order_relaxed);
    p.hfAttenGain      = paramsRef->eqHfAtten.load (std::memory_order_relaxed);
    p.hfAttenFreq      = paramsRef->eqHfAttenFreq.load (std::memory_order_relaxed);
    const bool midIn   = paramsRef->eqMidIn.load (std::memory_order_relaxed);
    p.midEnabled       = paramsRef->eqMidEnabled.load (std::memory_order_relaxed);
   #if DUSKSTUDIO_HAS_MULTIQ_TUBE_RACK
    p.midIn            = midIn;
   #else
    p.midEnabled       = p.midEnabled && midIn;
   #endif
    p.midLowFreq       = paramsRef->eqMidLowFreq.load (std::memory_order_relaxed);
    p.midLowPeak       = paramsRef->eqMidLowPeak.load (std::memory_order_relaxed);
    p.midDipFreq       = paramsRef->eqMidDipFreq.load (std::memory_order_relaxed);
    p.midDip           = paramsRef->eqMidDip.load (std::memory_order_relaxed);
    p.midHighFreq      = paramsRef->eqMidHighFreq.load (std::memory_order_relaxed);
    p.midHighPeak      = paramsRef->eqMidHighPeak.load (std::memory_order_relaxed);
   #if ! DUSKSTUDIO_HAS_MULTIQ_TUBE_RACK
    // The original core takes raw Hz, while the editor shows detent positions.
    const auto detent = [] (float hz, const auto& choices)
    {
        return *std::min_element (std::begin (choices), std::end (choices),
            [hz] (float a, float b) { return std::abs (a - hz) < std::abs (b - hz); });
    };
    p.midLowFreq       = detent (p.midLowFreq, mqp::kMidLowHz);
    p.midDipFreq       = detent (p.midDipFreq, mqp::kMidDipHz);
    p.midHighFreq      = detent (p.midHighFreq, mqp::kMidHighHz);
   #endif
    p.inputGain  = 0.0f;
    p.outputGain = paramsRef->eqOutputGainDb.load (std::memory_order_relaxed);
    p.tubeDrive  = 0.02f;
    p.bypass     = ! enabled;
    tubeEQ.setParameters (p);
}

  #if DUSKSTUDIO_HAS_MULTIQ_TUBE_RACK
void MasterBus::processTubeEq (float* left, float* right, int numSamples, bool enabled) noexcept
{
    if (! enabled)
    {
        eqNeedsReset = true;
        for (int i = 0; i < numSamples; ++i)
        {
            osSkipDelayL.pushSample (left[i]);
            osSkipDelayR.pushSample (right[i]);
            left[i] = osSkipDelayL.popSample();
            right[i] = osSkipDelayR.popSample();
        }
        return;
    }

    if (eqNeedsReset)
    {
        tubeEQ.reset();
        eqNeedsReset = false;
        eqHoldSamples = osLatencySamples;
    }

    const int hold = std::min (numSamples, eqHoldSamples);
    eqHoldSamples -= hold;
    for (int i = 0; i < hold; ++i)
    {
        osSkipDelayL.pushSample (left[i]);
        osSkipDelayR.pushSample (right[i]);
        eqHeldDryL[static_cast<std::size_t> (i)] = osSkipDelayL.popSample();
        eqHeldDryR[static_cast<std::size_t> (i)] = osSkipDelayR.popSample();
    }
    for (int i = hold; i < numSamples; ++i)
    {
        osSkipDelayL.pushSample (left[i]);
        osSkipDelayR.pushSample (right[i]);
        osSkipDelayL.popSample();
        osSkipDelayR.popSample();
    }
    updateEqParameters (true);
    float* channels[] { left, right };
    tubeEQ.process (channels, 2, numSamples);
    std::copy_n (eqHeldDryL.begin(), hold, left);
    std::copy_n (eqHeldDryR.begin(), hold, right);
}
  #endif
#endif

void MasterBus::processInPlace (float* L, float* R, int numSamples) noexcept
{
    dusk::audio::ScopedNoDenormals noDenormals;

    // JACK and the ALSA backend both hand out empty blocks across device
    // transitions; the meter stores at the bottom would drop to -inf on one.
    if (numSamples == 0) return;

    const bool tapeOn = paramsRef != nullptr
                       && paramsRef->tapeEnabled.load (std::memory_order_relaxed);

    if (paramsRef != nullptr)
    {
        // Reads liveFaderDb (post-automation), not faderDb. Off mode
        // leaves them equal; Read/Touch routes the lane value into
        // liveFaderDb each block from AudioEngine's automation block.
        const float faderDb = paramsRef->liveFaderDb.load (std::memory_order_relaxed);
        const float gain = (faderDb <= ChannelStripParams::kFaderInfThreshDb)
                           ? 0.0f
                           : dusk::audio::decibelsToGain (faderDb);
        faderGain.setTargetValue (gain);
    }

#if DUSKSTUDIO_HAS_DUSK_DSP
    const bool eqOn   = paramsRef != nullptr
                     && paramsRef->eqEnabled.load (std::memory_order_relaxed);
    const bool compOn = paramsRef != nullptr
                     && paramsRef->compEnabled.load (std::memory_order_relaxed);

    #if DUSKSTUDIO_HAS_MULTIQ_TUBE_RACK
    processTubeEq (L, R, numSamples, eqOn);
    #else
    updateEqParameters (eqOn);
    const bool wrapActive = currentOxFactor > 1 && eqOn;
    if (wrapActive && ! prevWrapActive)
        oversampler.reset();
    prevWrapActive = wrapActive;

    if (wrapActive)
    {
        // Keep the skip ring warm (see header) - push the pre-wrap signal,
        // discard the pops.
        if (osLatencySamples > 0)
        {
            for (int i = 0; i < numSamples; ++i)
            {
                osSkipDelayL.pushSample (L[i]);  osSkipDelayL.popSample();
                osSkipDelayR.pushSample (R[i]);  osSkipDelayR.popSample();
            }
        }

        // Oversampled path. Wrap the TubeEQ inside the up/down so its
        // saturation is band-limited before downsampling. It was prepped at
        // oversampled rate / block size in prepare().
        auto up = oversampler.processSamplesUp (L, R, numSamples);
        float* eqPtrs[2] = { up.L, up.R };
        tubeEQ.process (eqPtrs, 2, up.numSamples);
        oversampler.processSamplesDown (L, R, numSamples);
    }
    else if (eqOn)
    {
        // Native-rate path (factor == 1). The tube EQ has no block-size limit.
        float* eqPtrs[2] = { L, R };
        tubeEQ.process (eqPtrs, 2, numSamples);
    }
    else if (currentOxFactor > 1 && osLatencySamples > 0)
    {
        // EQ bypassed -> oversampler skipped. Delay by its latency so the
        // master's latency stays invariant to the EQ toggle.
        for (int i = 0; i < numSamples; ++i)
        {
            osSkipDelayL.pushSample (L[i]);  L[i] = osSkipDelayL.popSample();
            osSkipDelayR.pushSample (R[i]);  R[i] = osSkipDelayR.popSample();
        }
    }
    #endif

    if (paramsRef != nullptr && (compOn || compAlign.compressorRunning() || busComp.editorOpen()))
        busComp.pushParameters (paramsRef->comp, true, 0);
    compAlign.process (L, R, numSamples, compStage != nullptr ? *compStage : kNoCompStage,
                       compOn, &busComp);

    if (paramsRef != nullptr)
        paramsRef->meterGrDb.store (compAlign.compressorRunning() ? busComp.gainReductionDb() : 0.0f,
                                     std::memory_order_relaxed);
#endif

#if DUSKSTUDIO_HAS_DUSK_DSP
    if (paramsRef != nullptr)
        tape.pushParameters (paramsRef->tape);

    // The tape handles its own internal oversampling. The master owns the
    // on/off crossfade rather than the plug-in's own bypass, which would keep
    // the tape running: blend the dry (pre-tape) signal against the wet
    // output over 20 ms. Tape is run only while audible - fully on, or still
    // fading - so a disengaged tape costs ~nothing. Chunked to tapeMaxBlock
    // because the core's internal scratch is sized to the prepared block.
    const float tapeTarget = tapeOn ? 1.0f : 0.0f;
    if (! tapeMixPrimed)
    {
        tapeMix.setCurrentAndTargetValue (tapeTarget);
        tapeMixPrimed = true;
    }
    tapeMix.setTargetValue (tapeTarget);

    const bool blending = tapeMix.isSmoothing();
    const bool runTape  = tapeOn || blending;            // wet needed this block
    const bool alignDry = tapeLatencySamples > 0;        // the tape core's own delay

    if (! runTape)
        tapeMissedInput = true;
    else if (tapeMissedInput)
    {
        tapeMissedInput = false;
        tapeHoldSamples = tapeLatencySamples;
    }

    // The tape core reports a constant latency at every oversampling factor, so
    // the dry alignment below runs whenever a tape is prepared. A core that
    // reported none would let a faded-out stage cost nothing.
    if (runTape || alignDry)
    {
        for (int offset = 0; offset < numSamples; offset += tapeMaxBlock)
        {
            const int n = std::min (tapeMaxBlock, numSamples - offset);
            float* Lc = L + offset;
            float* Rc = R + offset;

            // Capture the dry (pre-tape) signal and push it through a matching
            // delay, fed EVERY block so the ring stays warm and the next toggle
            // is seamless. The plain-copy branch is what a zero-latency core
            // would take, and is only needed while blending.
            if (alignDry)
            {
                for (int i = 0; i < n; ++i)
                {
                    tapeDryDelayL.pushSample (Lc[i]);
                    tapeDryDelayR.pushSample (Rc[i]);
                    tapeDryL[(size_t) i] = tapeDryDelayL.popSample();
                    tapeDryR[(size_t) i] = tapeDryDelayR.popSample();
                }
            }
            else if (blending)
            {
                std::copy (Lc, Lc + n, tapeDryL.begin());
                std::copy (Rc, Rc + n, tapeDryR.begin());
            }

            if (runTape)
                tape.processInPlace (Lc, Rc, n);

            const float* dryL = tapeDryL.data();
            const float* dryR = tapeDryR.data();
            const int hold = runTape ? std::min (n, tapeHoldSamples) : 0;
            tapeHoldSamples -= hold;
            if (! runTape)
            {
                // Fully off -> emit the delayed dry so master latency stays
                // constant (no timing jump on re-engage).
                std::copy (dryL, dryL + n, Lc);
                std::copy (dryR, dryR + n, Rc);
            }
            else if (blending || hold > 0)
            {
                std::copy (dryL, dryL + hold, Lc);
                std::copy (dryR, dryR + hold, Rc);
                for (int i = hold; i < n; ++i)
                {
                    const float g = tapeMix.getNextValue();   // 0 = dry, 1 = wet
                    Lc[i] = dryL[i] * (1.0f - g) + Lc[i] * g;
                    Rc[i] = dryR[i] * (1.0f - g) + Rc[i] * g;
                }
            }
            // else fully on -> Lc/Rc already hold the wet output.
        }
    }
#endif

    // Master mute + mono-sum live alongside the fader gain: same loop,
    // no extra pass over the buffer. Both are read once at block top
    // (relaxed: UI clicks are message-thread, one-block stale read is
    // benign). Mute zeros L+R + bypasses the meter writes since a
    // muted bus's RMS smoothing should also fall to silence cleanly.
    const bool muteOn = paramsRef != nullptr
                       && paramsRef->mute.load (std::memory_order_relaxed);
    const bool monoOn = paramsRef != nullptr
                       && paramsRef->monoSum.load (std::memory_order_relaxed);

    float postPeakL = 0.0f, postPeakR = 0.0f;
    float sumSqL = 0.0f, sumSqR = 0.0f;
    for (int i = 0; i < numSamples; ++i)
    {
        const float g = faderGain.getNextValue();
        float lv = L[i] * g;
        float rv = R[i] * g;
        if (monoOn)
        {
            const float m = 0.5f * (lv + rv);
            lv = m;
            rv = m;
        }
        if (muteOn)
        {
            lv = 0.0f;
            rv = 0.0f;
        }
        L[i] = lv;
        R[i] = rv;
        const float aL = std::fabs (lv);
        const float aR = std::fabs (rv);
        if (aL > postPeakL) postPeakL = aL;
        if (aR > postPeakR) postPeakR = aR;
        sumSqL += lv * lv;
        sumSqR += rv * rv;
    }

    if (paramsRef != nullptr)
    {
        const auto toDb = [] (float a) { return a > 1.0e-5f
            ? dusk::audio::gainToDecibels (a, -100.0f) : -100.0f; };
        paramsRef->meterPostMasterLDb.store (toDb (postPeakL), std::memory_order_relaxed);
        paramsRef->meterPostMasterRDb.store (toDb (postPeakR), std::memory_order_relaxed);

        const float invN    = 1.0f / (float) std::max (1, numSamples);
        const float rmsBlkL = std::sqrt (sumSqL * invN);
        const float rmsBlkR = std::sqrt (sumSqR * invN);
        const float alpha   = (numSamples == meterBlockSize)
                                ? meterRmsAlpha
                                : std::exp (-((float) numSamples / (float) sampleRateForMeter) / 0.3f);
        vuRmsLinL = alpha * vuRmsLinL + (1.0f - alpha) * rmsBlkL;
        vuRmsLinR = alpha * vuRmsLinR + (1.0f - alpha) * rmsBlkR;
        paramsRef->meterPostMasterRmsL.store (vuRmsLinL, std::memory_order_relaxed);
        paramsRef->meterPostMasterRmsR.store (vuRmsLinR, std::memory_order_relaxed);
    }
}
} // namespace duskstudio
