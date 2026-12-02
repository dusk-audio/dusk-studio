#include "MasterBus.h"
#include "../foundation/Decibels.h"
#include "../foundation/ScopedNoDenormals.h"
#include <algorithm>
#include <cmath>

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

    // Clamp to the supported set. Anything else falls back to native rate.
    currentOxFactor = (oversamplingFactor == 2 || oversamplingFactor == 4)
                       ? oversamplingFactor : 1;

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

    // Master oversampler around the TubeEQ, whose tube stage aliases at native
    // rate; the wrap moves it to oversampled rate. The compressor and the tape
    // oversample internally, so they process at native rate AFTER this wrap.
    const int bsClamped = std::max (1, blockSize);
    oversampler.setFactor (currentOxFactor);
    oversampler.prepare (bsClamped);
    osLatencySamples = (currentOxFactor > 1)
        ? std::min (kMaxOsLatency, (int) std::lround (oversampler.latency()))
        : 0;

    osSkipDelayL.setMaximumDelayInSamples (kMaxOsLatency);
    osSkipDelayR.setMaximumDelayInSamples (kMaxOsLatency);
    osSkipDelayL.setDelay (osLatencySamples);
    osSkipDelayR.setDelay (osLatencySamples);
    osSkipDelayL.reset();
    osSkipDelayR.reset();

    const double prepSr = sampleRate * (double) currentOxFactor;
    const int    prepBs = bsClamped * currentOxFactor;

    tubeEQ.prepare (prepSr, prepBs, 2);
    tubeEQ.reset();

    busComp.prepare (sampleRate, bsClamped, 2);
    compAlign.prepare (bsClamped, busComp.latencySamples());
#else
    compAlign.prepare (std::max (1, blockSize), 0);
#endif
}

#if DUSKSTUDIO_HAS_DUSK_DSP
void MasterBus::updateEqParameters() noexcept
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
    p.midEnabled       = false;  // Mid Dip/Peak section disabled at master - Pultec users
                                  // typically reach for tube drive instead at the master bus.
    p.midLowFreq = 500.0f;  p.midLowPeak = 0.0f;
    p.midDipFreq = 700.0f;  p.midDip = 0.0f;
    p.midHighFreq = 3000.0f; p.midHighPeak = 0.0f;
    p.inputGain  = 0.0f;
    p.outputGain = paramsRef->eqOutputGainDb.load (std::memory_order_relaxed);
    // Fixed tube drive calibrated to ~-70 dB H2 at 0 dBFS sine input, matching
    // a UAD EQP-1A at +0 dB. With the donor TubeEQTubeStage polynomial
    // (H2 ≈ b·drive·DRIVE_SCALE·A/2, b=0.015, DRIVE_SCALE=2), drive=0.02 yields
    // 0.015·0.04·0.5 = 3e-4 -> 20·log10(3e-4) ≈ -70.5 dB H2 at 0 dBFS. H3 sits
    // ~50 dB below (polynomial physics, H3 ∝ drive²·A²). The legacy user-
    // facing Drive knob is gone - the master tube stage is now a fixed
    // "warm but not saturated" character, like a real EQP-1A at unity.
    p.tubeDrive  = 0.02f;
    p.bypass     = ! paramsRef->eqEnabled.load (std::memory_order_relaxed);
    // The core's setParameters self-gates on operator!= (marks filters dirty
    // only on an actual change), preserving the "updateFilters only on change"
    // semantics that keep the end-of-block HF inductor-Q remodulation persistent
    // - no external memcmp cache needed.
    tubeEQ.setParameters (p);
}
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
    updateEqParameters();

    // The master tube EQ is the only stage inside this wrap (the compressor and
    // the tape core oversample internally, below). When it is bypassed the
    // up/downsample round-trip is pure waste, so we skip the oversampler.
    const bool eqOn   = paramsRef != nullptr
                     && paramsRef->eqEnabled.load (std::memory_order_relaxed);
    const bool compOn = paramsRef != nullptr
                     && paramsRef->compEnabled.load (std::memory_order_relaxed);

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
    // else (factor == 1, EQ off): signal passes through.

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
