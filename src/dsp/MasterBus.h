#pragma once

#include <atomic>
#include <memory>
#include <vector>
#include "CompStageAlign.h"
#include "../foundation/IntDelayLine.h"
#include "../foundation/SmoothedValue.h"
#include "../foundation/StereoOversampler.h"
#include "../session/Session.h"

#if DUSKSTUDIO_HAS_DUSK_DSP
  #include "MasterTape.h"                    // Tape Machine 2 - master tape emulation (built-in DAF plug-in)
  #include "MultiCompStage.h"                // Multi-Comp 2 - Bus mode master comp (built-in DAF plug-in)
  #include <core/MultiQTube.hpp>             // multi-q - Pultec-style Tube EQ (framework-free donor core)
#endif

namespace duskstudio
{
// Phase 1a master bus: Pultec-style Tube EQ -> bus compressor -> tape
// saturation -> master fader. Parameters come from session.master() via
// MasterBusParams; UI mutates the atomics, the audio thread reads them.
class MasterBus
{
public:
    MasterBus();

    // Requested EQ oversampling factor (1, 2 or 4). The compressor and tape
    // keep their own settings.
    void prepare (double sampleRate, int blockSize, int oversamplingFactor = 1);
    void bind (const MasterBusParams& params) noexcept;

    void processInPlace (float* L, float* R, int numSamples) noexcept;

    // EQ latency at the prepared oversampling factor, including during bypass.
    int getOversamplingLatencySamples() const noexcept { return osLatencySamples; }

    // The master's compressor stage (see CompStageClock), which the engine
    // rewrites before each block. Unbound, the stage is off and the
    // compressor never runs.
    void setCompStage (const CompStageBlock* stage) noexcept { compStage = stage; }

#if DUSKSTUDIO_HAS_DUSK_DSP
    // The master tape and compressor, for their editors. Message thread.
    MasterTape& getTape() noexcept { return tape; }
    MultiCompStage& getCompressor() noexcept { return busComp; }
#endif

private:
    const MasterBusParams* paramsRef = nullptr;
    dusk::audio::SmoothedValue<float> faderGain { 1.0f };

#if DUSKSTUDIO_HAS_DUSK_DSP
    MasterTape                  tape;
    // Max samples per tape.processInPlace call - the core's scratch is sized to
    // the prepared block, so the process loop chunks anything larger.
    int                         tapeMaxBlock = 1;

    // TAPE on/off crossfade. The core hard-bypasses (early-returns, no ramp),
    // so toggling it would pop. We blend the pre-tape (dry) signal against the
    // processed (wet) output over 20 ms here instead. Tape is skipped entirely
    // once fully faded out, so a disengaged tape still costs ~nothing.
    dusk::audio::SmoothedValue<float> tapeMix { 0.0f }; // 0 = dry, 1 = wet
    bool                        tapeMixPrimed = false;
    std::vector<float>          tapeDryL;
    std::vector<float>          tapeDryR;
    duskaudio::MultiQTube tubeEQ;
    MultiCompStage busComp { CompStage::Bus };

    void updateEqParameters (bool enabled) noexcept;
    #if DUSKSTUDIO_HAS_MULTIQ_TUBE_RACK
    void processTubeEq (float* left, float* right, int numSamples, bool enabled) noexcept;
    #endif
#endif
    CompStageAlign compAlign;
    const CompStageBlock* compStage = nullptr;

    #if DUSKSTUDIO_HAS_MULTIQ_TUBE_RACK
    // Keep passing delayed dry while the reset EQ fills its pipeline.
    bool eqNeedsReset = false;
    int eqHoldSamples = 0;
    std::vector<float> eqHeldDryL;
    std::vector<float> eqHeldDryR;
    #else
    int currentOxFactor = 1;
    dusk::audio::StereoOversampler oversampler;
    static constexpr int kMaxOsLatency = 32;
    bool prevWrapActive = false;
    #endif

    // Feed the delay during processing so bypass can use it immediately.
    dusk::audio::IntDelayLine osSkipDelayL;
    dusk::audio::IntDelayLine osSkipDelayR;
    int osLatencySamples = 0;

    // Dry-path PDC for the tape crossfade. Tape carries its own delay when
    // engaged; delaying the dry by the same amount keeps the on/off blend
    // phase-coherent (no comb mid-fade) and seamless (no timing jump at the
    // fade ends). Resolved in prepare from the plug-in's latency, which is the
    // same on every signal path, and max sized to it. Fed
    // every block so the ring stays warm for the next toggle - a constant
    // master latency, about 2 ms at 48 kHz.
    dusk::audio::IntDelayLine tapeDryDelayL;
    dusk::audio::IntDelayLine tapeDryDelayR;
    int tapeLatencySamples = 0;

    // The tape is not run while it is out, so when it comes back its delay
    // still holds the programme from before it went out. Its first latency of
    // output is replaced by the delayed dry, and the fade in starts after it.
    bool tapeMissedInput = false;
    int  tapeHoldSamples = 0;

public:
    // The master's own delay, which the tape stage holds whether the tape is
    // engaged or not, and on a passthrough signal path, so nothing the user
    // changes there jumps the timing. A render has to trim it, the same way it
    // trims the track and aux compensation.
    int getTapeLatencySamples() const noexcept { return tapeLatencySamples; }

private:

    // VU-RMS smoother state - 300 ms tau on the audio thread, the VU standard
    // integration time the analog meter on the master strip is calibrated to.
    double sampleRateForMeter = 44100.0;
    float  vuRmsLinL = 0.0f;
    float  vuRmsLinR = 0.0f;
    // RMS smoothing coefficient precomputed for the prepared block size so the
    // per-block meter path skips std::exp on the common (full-block) callback.
    int    meterBlockSize = 0;
    float  meterRmsAlpha  = 0.0f;
};
} // namespace duskstudio
