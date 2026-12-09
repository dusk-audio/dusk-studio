#include "AudioPipelineSelfTest.h"
#include "../foundation/Fs.h"
#include "../foundation/Json.h"
#include "../foundation/Text.h"
#include "audiofile/FileReader.h"
#include "../session/CompMigration.h"
#include "../session/RegionEditActions.h"
#if defined(__linux__)
 #include "alsa/AlsaAudioIODevice.h"
#endif
#include <algorithm>
#if defined(DUSKSTUDIO_HAS_PIPEWIRE)
 #include "pipewire/PipeWireAudioIODevice.h"
#endif
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <limits>

namespace duskstudio
{
namespace
{
// -6 dBFS sine reference: amplitude = 10^(-6/20) ≈ 0.5012
constexpr float kInputAmpMinusSixDb = 0.5012f;
constexpr float kToneHz             = 1000.0f;

// Tolerance bands for "matches expected" - looser for peak (sine peak isn't
// always sampled cleanly at 1 kHz / 48 kHz), tighter for RMS.
constexpr float kPeakTol = 0.025f;   // ~ ±0.2 dB
constexpr float kRmsTol  = 0.010f;

float ampToDb (float a, float ref = 1.0f)
{
    return 20.0f * std::log10 (std::max (1.0e-9f, a) / std::max (1.0e-9f, ref));
}

std::string fmtPassFail (bool pass) { return pass ? "[PASS]" : "[FAIL]"; }

void addMidi3 (dusk::MidiBuffer& buffer, std::uint8_t status,
               std::uint8_t data1, std::uint8_t data2, int samplePosition)
{
    const std::array<std::uint8_t, 3> bytes { status, data1, data2 };
    buffer.addEvent (bytes.data(), (int) bytes.size(), samplePosition);
}
} // namespace

AudioPipelineSelfTest::AudioPipelineSelfTest (AudioEngine& e,
                                              device::DeviceManager& dm,
                                              Session& s) noexcept
    : engine (e), deviceManager (dm), session (s)
{}

AudioPipelineSelfTest::SavedState AudioPipelineSelfTest::saveState() const
{
    SavedState s;
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        const auto& ts = session.track ((int) t).strip;
        const auto& tt = session.track ((int) t);
        s.faderDb[(size_t) t]      = ts.faderDb.load (std::memory_order_relaxed);
        s.pan[(size_t) t]          = ts.pan.load (std::memory_order_relaxed);
        s.mute[(size_t) t]         = ts.mute.load (std::memory_order_relaxed);
        s.solo[(size_t) t]         = ts.solo.load (std::memory_order_relaxed);
        s.recordArmed[(size_t) t]  = tt.recordArmed.load (std::memory_order_relaxed);
        s.inputMonitor[(size_t) t] = tt.inputMonitor.load (std::memory_order_relaxed);
        s.mode[(size_t) t]         = tt.mode.load (std::memory_order_relaxed);
        s.inputSource[(size_t) t]  = tt.inputSource.load (std::memory_order_relaxed);
        s.compEnabled[(size_t) t]  = ts.compEnabled.load (std::memory_order_relaxed);
        s.compMode[(size_t) t]     = ts.compMode.load (std::memory_order_relaxed);
        s.comp[(size_t) t]         = ts.comp.values();
        s.phaseInvert[(size_t) t]  = ts.phaseInvert.load (std::memory_order_relaxed);
        s.hpfEnabled[(size_t) t]   = ts.hpfEnabled.load (std::memory_order_relaxed);
        s.lfGainDb[(size_t) t]     = ts.lfGainDb.load (std::memory_order_relaxed);
        s.lmGainDb[(size_t) t]     = ts.lmGainDb.load (std::memory_order_relaxed);
        s.hmGainDb[(size_t) t]     = ts.hmGainDb.load (std::memory_order_relaxed);
        s.hfGainDb[(size_t) t]     = ts.hfGainDb.load (std::memory_order_relaxed);
        s.keySource[(size_t) t]    = ts.compKeySource.load (std::memory_order_relaxed);
    }
    for (int b = 0; b < Session::kNumBuses; ++b)
        s.busKeySource[(size_t) b] = session.bus (b).strip.compKeySource.load (std::memory_order_relaxed);
    for (int t = 0; t < Session::kNumTracks; ++t)
        for (int b = 0; b < ChannelStripParams::kNumBuses; ++b)
            s.trackBusAssign[(size_t) t][(size_t) b] =
                session.track (t).strip.busAssign[(size_t) b].load (std::memory_order_relaxed);
    for (int b = 0; b < Session::kNumBuses; ++b)
        s.busSolo[(size_t) b] = session.bus (b).strip.solo.load (std::memory_order_relaxed);
    s.masterFaderDb     = session.master().faderDb.load (std::memory_order_relaxed);
    s.masterTapeEnabled = session.master().tapeEnabled.load (std::memory_order_relaxed);
    s.masterTapeHQ      = session.master().tapeHQ.load (std::memory_order_relaxed);
    s.masterCompEnabled = session.master().compEnabled.load (std::memory_order_relaxed);
    s.masterTapeInputGainDb  = session.master().tape.inputGainDb.load (std::memory_order_relaxed);
    s.masterTapeOutputGainDb = session.master().tape.outputGainDb.load (std::memory_order_relaxed);
    s.masterTapeAutoComp     = session.master().tape.autoComp.load (std::memory_order_relaxed);
    s.oversamplingFactor = session.oversamplingFactor.load (std::memory_order_relaxed);
    return s;
}

void AudioPipelineSelfTest::restoreState (const SavedState& s)
{
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        auto& ts = session.track (t).strip;
        auto& tt = session.track (t);
        ts.faderDb.store      (s.faderDb[(size_t) t],      std::memory_order_relaxed);
        ts.pan.store          (s.pan[(size_t) t],          std::memory_order_relaxed);
        ts.mute.store         (s.mute[(size_t) t],         std::memory_order_relaxed);
        ts.solo.store         (s.solo[(size_t) t],         std::memory_order_relaxed);
        tt.recordArmed.store  (s.recordArmed[(size_t) t],  std::memory_order_relaxed);
        tt.inputMonitor.store (s.inputMonitor[(size_t) t], std::memory_order_relaxed);
        tt.mode.store         (s.mode[(size_t) t],         std::memory_order_relaxed);
        tt.inputSource.store  (s.inputSource[(size_t) t],  std::memory_order_relaxed);
        ts.compEnabled.store  (s.compEnabled[(size_t) t],  std::memory_order_relaxed);
        ts.compMode.store     (s.compMode[(size_t) t],     std::memory_order_relaxed);
        ts.comp.setValues     (s.comp[(size_t) t]);
        ts.phaseInvert.store  (s.phaseInvert[(size_t) t],  std::memory_order_relaxed);
        ts.hpfEnabled.store   (s.hpfEnabled[(size_t) t],   std::memory_order_relaxed);
        ts.lfGainDb.store     (s.lfGainDb[(size_t) t],     std::memory_order_relaxed);
        ts.lmGainDb.store     (s.lmGainDb[(size_t) t],     std::memory_order_relaxed);
        ts.hmGainDb.store     (s.hmGainDb[(size_t) t],     std::memory_order_relaxed);
        ts.hfGainDb.store     (s.hfGainDb[(size_t) t],     std::memory_order_relaxed);
        ts.compKeySource.store (s.keySource[(size_t) t],   std::memory_order_relaxed);
    }
    for (int b = 0; b < Session::kNumBuses; ++b)
        session.bus (b).strip.compKeySource.store (s.busKeySource[(size_t) b], std::memory_order_relaxed);
    for (int t = 0; t < Session::kNumTracks; ++t)
        for (int b = 0; b < ChannelStripParams::kNumBuses; ++b)
            session.track (t).strip.busAssign[(size_t) b].store (
                s.trackBusAssign[(size_t) t][(size_t) b], std::memory_order_relaxed);
    for (int b = 0; b < Session::kNumBuses; ++b)
        session.bus (b).strip.solo.store (s.busSolo[(size_t) b], std::memory_order_relaxed);
    session.master().faderDb.store     (s.masterFaderDb,     std::memory_order_relaxed);
    session.master().tapeEnabled.store (s.masterTapeEnabled, std::memory_order_relaxed);
    session.master().tapeHQ.store      (s.masterTapeHQ,      std::memory_order_relaxed);
    session.master().compEnabled.store (s.masterCompEnabled, std::memory_order_relaxed);
    session.master().tape.inputGainDb.store  (s.masterTapeInputGainDb,  std::memory_order_relaxed);
    session.master().tape.outputGainDb.store (s.masterTapeOutputGainDb, std::memory_order_relaxed);
    session.master().tape.autoComp.store     (s.masterTapeAutoComp,     std::memory_order_relaxed);
    session.oversamplingFactor.store (s.oversamplingFactor, std::memory_order_relaxed);
    // Bulk-write path bypassed the counter-aware setters; resync the RT
    // counters so anyTrackSoloed/Armed reads are correct in the test pass.
    session.recomputeRtCounters();
}

int AudioPipelineSelfTest::prepareCleanState()
{
    // Track 0: live IN, unity, pan center, all DSP neutral / bypassed.
    auto& t0  = session.track (0);
    auto& t0s = t0.strip;
    t0s.faderDb.store      (0.0f, std::memory_order_relaxed);
    t0s.pan.store          (0.0f, std::memory_order_relaxed);
    t0s.mute.store         (false, std::memory_order_relaxed);
    t0s.solo.store         (false, std::memory_order_relaxed);
    t0.recordArmed.store   (false, std::memory_order_relaxed);
    t0.inputMonitor.store  (true,  std::memory_order_relaxed);
    // Audio mode + follow-track-index input so the synthetic tests' input-0
    // injection actually reaches track 0 regardless of the loaded session
    // (a MIDI-mode or remapped-input track 0 would silence them otherwise).
    t0.mode.store          ((int) Track::Mode::Mono, std::memory_order_relaxed);
    t0.inputSource.store   (-2, std::memory_order_relaxed);
    t0s.compEnabled.store  (false, std::memory_order_relaxed);  // bypassed
    t0s.phaseInvert.store  (false, std::memory_order_relaxed);
    t0s.hpfEnabled.store   (false, std::memory_order_relaxed);
    t0s.lfGainDb.store     (0.0f,  std::memory_order_relaxed);
    t0s.lmGainDb.store     (0.0f,  std::memory_order_relaxed);
    t0s.hmGainDb.store     (0.0f,  std::memory_order_relaxed);
    t0s.hfGainDb.store     (0.0f,  std::memory_order_relaxed);
    // No bus assignment: track 0 routes DIRECT to master. Every track-0 test
    // (pass-through unity, mute, bus-solo) assumes this, so enforce it here
    // regardless of the live session's routing (which save/restoreState
    // round-trips for all tracks).
    for (int b = 0; b < ChannelStripParams::kNumBuses; ++b)
        t0s.busAssign[(size_t) b].store (false, std::memory_order_relaxed);

    // Clear bus solos too: a live session (or a test that set one) leaving a
    // bus soloed would mute track 0's direct-to-master path via the SIP gate
    // and spuriously fail every audible-track-0 test.
    for (int b = 0; b < Session::kNumBuses; ++b)
        session.bus (b).strip.solo.store (false, std::memory_order_relaxed);

    // No compressor keyed from another track: each test's strips run on
    // their own, and no key delays them.
    for (int t = 0; t < Session::kNumTracks; ++t)
        session.track (t).strip.compKeySource.store (ChannelStripParams::kNoKeySource, std::memory_order_relaxed);
    for (int b = 0; b < Session::kNumBuses; ++b)
        session.bus (b).strip.compKeySource.store (ChannelStripParams::kNoKeySource, std::memory_order_relaxed);

    // Other tracks: hard mute so they can't contribute to the master mix.
    for (int t = 1; t < Session::kNumTracks; ++t)
    {
        auto& ts = session.track (t).strip;
        ts.mute.store        (true,  std::memory_order_relaxed);
        ts.solo.store        (false, std::memory_order_relaxed);
        session.track (t).recordArmed.store  (false, std::memory_order_relaxed);
        session.track (t).inputMonitor.store (false, std::memory_order_relaxed);
    }

    // Master: unity fader, tape + comp off (so we test pure master fader;
    // resetting comp stops testMasterCompNoNoiseFloor's compEnabled=true from
    // leaking into every later test and skewing their peak measurements).
    session.master().faderDb.store     (0.0f,  std::memory_order_relaxed);
    session.master().tapeEnabled.store (false, std::memory_order_relaxed);
    session.master().tapeHQ.store      (false, std::memory_order_relaxed);
    session.master().compEnabled.store (false, std::memory_order_relaxed);

    // Bulk-write path bypassed the counter-aware setters; resync.
    session.recomputeRtCounters();

    return 0;
}

AudioPipelineSelfTest::Measurements
AudioPipelineSelfTest::runSynthetic (double sampleRate, int blockSize,
                                      int numInChannels, int numOutChannels,
                                      float inputAmp, float toneHz,
                                      int numWarmupBlocks, int numMeasureBlocks)
{
    Measurements m;

    engine.prepareForSelfTest (sampleRate, blockSize);

    // Build input buffers - sine on input 0 (where track 0 reads from);
    // silence on the rest. Phase advances across blocks so successive blocks
    // are continuous, not repeating the same window.
    std::vector<std::vector<float>> inputs ((size_t) numInChannels,
                                              std::vector<float> ((size_t) blockSize, 0.0f));
    std::vector<const float*> inputPtrs ((size_t) numInChannels, nullptr);
    for (int c = 0; c < numInChannels; ++c)
        inputPtrs[(size_t) c] = inputs[(size_t) c].data();

    std::vector<std::vector<float>> outputs ((size_t) numOutChannels,
                                               std::vector<float> ((size_t) blockSize, 0.0f));
    std::vector<float*> outputPtrs ((size_t) numOutChannels, nullptr);
    for (int c = 0; c < numOutChannels; ++c)
        outputPtrs[(size_t) c] = outputs[(size_t) c].data();

    duskstudio::device::CallbackContext ctx {};

    const double phaseInc = 2.0 * juce::MathConstants<double>::pi * (double) toneHz / sampleRate;
    double phase = 0.0;
    double rmsAcc = 0.0, rmsAccR = 0.0;
    long long countedSamples = 0;

    const int totalBlocks = numWarmupBlocks + numMeasureBlocks;
    for (int b = 0; b < totalBlocks; ++b)
    {
        // Refill input channel 0 with continuing sine wave.
        for (int s = 0; s < blockSize; ++s)
        {
            inputs[0][(size_t) s] = inputAmp * (float) std::sin (phase);
            phase += phaseInc;
            if (phase >= 2.0 * juce::MathConstants<double>::pi)
                phase -= 2.0 * juce::MathConstants<double>::pi;
        }
        // Other inputs stay at zero (already).

        // Reset outputs each block.
        for (auto& o : outputs)
            std::fill (o.begin(), o.end(), 0.0f);

        engine.audioDeviceIOCallback (
            inputPtrs.data(), numInChannels,
            outputPtrs.data(), numOutChannels,
            blockSize, ctx);

        if (b >= numWarmupBlocks)
        {
            for (int s = 0; s < blockSize; ++s)
            {
                const float l = outputs[0][(size_t) s];
                const float r = (numOutChannels > 1) ? outputs[1][(size_t) s] : 0.0f;
                if (std::abs (l) > m.peakL) m.peakL = std::abs (l);
                if (std::abs (r) > m.peakR) m.peakR = std::abs (r);
                rmsAcc  += (double) l * (double) l;
                rmsAccR += (double) r * (double) r;
                ++countedSamples;
            }
        }
    }

    if (countedSamples > 0)
    {
        m.rmsL = (float) std::sqrt (rmsAcc  / (double) countedSamples);
        m.rmsR = (float) std::sqrt (rmsAccR / (double) countedSamples);
    }
    return m;
}

std::string AudioPipelineSelfTest::testPassThroughUnity()
{
    prepareCleanState();
    constexpr int bs = 512;
    constexpr double sr = 48000.0;

    auto m = runSynthetic (sr, bs, 16, 2, kInputAmpMinusSixDb, kToneHz, 8, 8);

    // Track 0 unity, pan center: pan applies cos(pi/4) = 0.7071 to both L and R.
    // Master at unity. Expected output peak = inputAmp * 0.7071 = 0.3543.
    // Expected RMS = peak / sqrt(2) = 0.2506.
    const float expPeak = kInputAmpMinusSixDb * 0.7071f;
    const float expRms  = expPeak / 1.4142f;
    const bool peakOK  = std::abs (m.peakL - expPeak) < kPeakTol
                      && std::abs (m.peakR - expPeak) < kPeakTol;
    const bool rmsOK   = std::abs (m.rmsL  - expRms)  < kRmsTol
                      && std::abs (m.rmsR  - expRms)  < kRmsTol;
    const bool stereoOK = std::abs (m.peakL - m.peakR) < 0.01f;

    return dusk::text::format (
        "%s Pass-Through Unity (track 0 IN, fader 0 dB, pan center, master 0 dB)\n"
        "      Input -6 dBFS sine @1 kHz, %.0f Hz / %d samples, 16in/2out\n"
        "      Expected peak=%.4f (%+.2f dBFS), RMS=%.4f (%+.2f dBFS)\n"
        "      Measured L peak=%.4f (%+.2f dBFS), RMS=%.4f (%+.2f dBFS) %s\n"
        "      Measured R peak=%.4f (%+.2f dBFS), RMS=%.4f (%+.2f dBFS) %s\n"
        "      L vs R peak delta: %.4f %s",
        fmtPassFail (peakOK && rmsOK && stereoOK).c_str(),
        sr, bs,
        expPeak, ampToDb (expPeak), expRms, ampToDb (expRms),
        m.peakL, ampToDb (m.peakL), m.rmsL, ampToDb (m.rmsL),
        peakOK && rmsOK ? "" : "<-- mismatch",
        m.peakR, ampToDb (m.peakR), m.rmsR, ampToDb (m.rmsR),
        peakOK && rmsOK ? "" : "<-- mismatch",
        std::abs (m.peakL - m.peakR),
        stereoOK ? "" : "<-- L/R imbalance!");
}

std::string AudioPipelineSelfTest::testMuteSilences()
{
    prepareCleanState();
    session.track (0).strip.mute.store (true, std::memory_order_relaxed);

    auto m = runSynthetic (48000.0, 512, 16, 2, kInputAmpMinusSixDb, kToneHz, 8, 8);

    const bool silentL = m.peakL < 1.0e-4f;
    const bool silentR = m.peakR < 1.0e-4f;

    return dusk::text::format (
        "%s Mute Silences (track 0 IN + mute on)\n"
        "      Expected peak=0.0 on both channels\n"
        "      Measured L peak=%.6f, R peak=%.6f %s",
        fmtPassFail (silentL && silentR).c_str(),
        m.peakL, m.peakR,
        silentL && silentR ? "" : "<-- audio leaking past mute!");
}

std::string AudioPipelineSelfTest::testMasterFaderMinusSix()
{
    prepareCleanState();
    session.master().faderDb.store (-6.0f, std::memory_order_relaxed);

    auto m = runSynthetic (48000.0, 512, 16, 2, kInputAmpMinusSixDb, kToneHz, 12, 8);

    // Pan center -3 dB, master -6 dB; total -9 dB from input.
    // expPeak = 0.5012 * 0.7071 * 0.5012 = 0.1776
    const float expPeak = kInputAmpMinusSixDb * 0.7071f * 0.5012f;
    const bool peakOK = std::abs (m.peakL - expPeak) < kPeakTol;

    return dusk::text::format (
        "%s Master Fader -6 dB (track 0 unity + pan center, master -6 dB)\n"
        "      Expected peak=%.4f (%+.2f dBFS)\n"
        "      Measured L peak=%.4f (%+.2f dBFS) %s",
        fmtPassFail (peakOK).c_str(),
        expPeak, ampToDb (expPeak),
        m.peakL, ampToDb (m.peakL),
        peakOK ? "" : "<-- master fader not applying expected gain!");
}

std::string AudioPipelineSelfTest::testMasterCompNoNoiseFloor()
{
    prepareCleanState();
    // Engage the master bus compressor over SILENT input. Multi-Comp 2's
    // "Analog Noise" (white noise under the signal) is off by default and no
    // stage stores it. Because the master chain runs the comp every block when
    // engaged, noise left on would print a continuous floor into the output
    // (and every bounce). With it off, an engaged comp over silence stays silent.
    session.master().compEnabled.store (true, std::memory_order_relaxed);

    auto m = runSynthetic (48000.0, 512, 16, 2, 0.0f, kToneHz, 12, 8);

    const bool silentL = m.peakL < 1.0e-4f;   // -80 dBFS
    const bool silentR = m.peakR < 1.0e-4f;

    return dusk::text::format (
        "%s Master Comp No Noise Floor (comp ON, silent input)\n"
        "      Expected peak=0.0 on both channels (donor analog-noise disabled)\n"
        "      Measured L peak=%.6f (%+.2f dBFS), R peak=%.6f %s",
        fmtPassFail (silentL && silentR).c_str(),
        m.peakL, ampToDb (m.peakL), m.peakR,
        silentL && silentR ? "" : "<-- comp injecting noise into silence!");
}

std::string AudioPipelineSelfTest::testBusSoloMutesDirect()
{
    prepareCleanState();   // clears track 0's busAssign -> guaranteed direct-to-master
    // Solo bus 0 with NO track routed to it. Track 0 takes the direct-to-master
    // path, so SIP-style bus solo must mute it -> master goes silent (the soloed
    // bus is empty). Before the fix the unassigned track bypassed the bus-solo
    // gate and leaked.
    session.setBusSoloed (0, true);

    auto m = runSynthetic (48000.0, 512, 16, 2, kInputAmpMinusSixDb, kToneHz, 8, 8);

    const bool silentL = m.peakL < 1.0e-4f;
    const bool silentR = m.peakR < 1.0e-4f;

    // Restore - prepareCleanState resets track solos but not bus solos, so
    // clear it here to avoid bleeding into the next test.
    session.setBusSoloed (0, false);

    return dusk::text::format (
        "%s Bus Solo Mutes Direct (bus 0 soloed + empty, track 0 unassigned)\n"
        "      Expected silence: a direct-to-master track must not bypass bus solo\n"
        "      Measured L peak=%.6f, R peak=%.6f %s",
        fmtPassFail (silentL && silentR).c_str(),
        m.peakL, m.peakR,
        silentL && silentR ? "" : "<-- unassigned track leaking past bus solo!");
}

std::string AudioPipelineSelfTest::testChannelRoutingTwoOut()
{
    prepareCleanState();
    auto m = runSynthetic (48000.0, 512, 16, 2, kInputAmpMinusSixDb, kToneHz, 8, 4);

    // With 2 output channels, both should have signal (pan center).
    const bool bothPresent = m.peakL > 0.05f && m.peakR > 0.05f;
    return dusk::text::format (
        "%s Channel Routing 2-out (16in/2out, pan center)\n"
        "      L=%.4f R=%.4f %s",
        fmtPassFail (bothPresent).c_str(),
        m.peakL, m.peakR,
        bothPresent ? "" : "<-- one or both output channels missing signal");
}

std::string AudioPipelineSelfTest::testChannelRoutingFourOut()
{
    prepareCleanState();

    // Same synthetic test but with 4 output channels. Engine should write
    // signal to channels 0+1 (L+R) and zero/leave channels 2+3.
    constexpr int bs = 512;
    engine.prepareForSelfTest (48000.0, bs);

    std::vector<std::vector<float>> inputs (16, std::vector<float> ((size_t) bs, 0.0f));
    std::vector<const float*> inputPtrs (16, nullptr);
    for (int c = 0; c < 16; ++c) inputPtrs[(size_t) c] = inputs[(size_t) c].data();

    std::vector<std::vector<float>> outputs (4, std::vector<float> ((size_t) bs, 0.0f));
    std::vector<float*> outputPtrs (4, nullptr);
    for (int c = 0; c < 4; ++c) outputPtrs[(size_t) c] = outputs[(size_t) c].data();

    duskstudio::device::CallbackContext ctx {};
    const double phaseInc = 2.0 * juce::MathConstants<double>::pi * (double) kToneHz / 48000.0;
    double phase = 0.0;

    std::array<float, 4> peaks { 0.0f, 0.0f, 0.0f, 0.0f };
    constexpr int totalBlocks = 16;
    constexpr int warmup = 8;
    for (int b = 0; b < totalBlocks; ++b)
    {
        for (int s = 0; s < bs; ++s)
        {
            inputs[0][(size_t) s] = kInputAmpMinusSixDb * (float) std::sin (phase);
            phase += phaseInc;
            if (phase >= 2.0 * juce::MathConstants<double>::pi)
                phase -= 2.0 * juce::MathConstants<double>::pi;
        }
        for (auto& o : outputs) std::fill (o.begin(), o.end(), 0.0f);

        engine.audioDeviceIOCallback (inputPtrs.data(), 16,
                                                  outputPtrs.data(), 4, bs, ctx);

        if (b >= warmup)
        {
            for (int c = 0; c < 4; ++c)
                for (int s = 0; s < bs; ++s)
                {
                    const float a = std::abs (outputs[(size_t) c][(size_t) s]);
                    if (a > peaks[(size_t) c]) peaks[(size_t) c] = a;
                }
        }
    }

    const bool ch01HaveSignal = peaks[0] > 0.05f && peaks[1] > 0.05f;
    const bool ch23AreSilent  = peaks[2] < 1.0e-4f && peaks[3] < 1.0e-4f;

    return dusk::text::format (
        "%s Channel Routing 4-out (16in/4out, only ch 0+1 should have audio)\n"
        "      ch0=%.4f ch1=%.4f ch2=%.6f ch3=%.6f %s",
        fmtPassFail (ch01HaveSignal && ch23AreSilent).c_str(),
        peaks[0], peaks[1], peaks[2], peaks[3],
        (! ch01HaveSignal) ? "<-- L/R missing"
            : (! ch23AreSilent) ? "<-- ch2/3 should be silent (engine bleeding into extra channels?)"
            : "");
}

std::string AudioPipelineSelfTest::testMasterTapeAddsGain()
{
    // Sweeps the master tape's drive with Gain Link (autoComp) on and off. Gain
    // Link sets Output to the exact opposite of Input and matches no level, so
    // what the tape itself does, its compression at high drive included, stays
    // in the output: at every drive the linked output is the unlinked one minus
    // the drive. The two agree to under 0.001 dB at every drive; the 0.05 dB
    // tolerance stays far below the 2 dB the tape compresses by at +12 dB,
    // which a link that rode the level would miss by. At drive 0 the default
    // tape stays within 0.5 dB of unity.
   #if DUSKSTUDIO_HAS_DUSK_DSP
    prepareCleanState();
    session.master().tapeEnabled.store (true,  std::memory_order_relaxed);

    auto& tape = session.master().tape;

    constexpr float postStripPeak = 0.5012f * 0.7071f;  // 0.3544 = -9.01 dBFS

    std::string table;
    table += dusk::text::format (
        "      Pre-tape peak (track 0 -> pan center): %.4f (%+.2f dBFS)\n",
        postStripPeak, ampToDb (postStripPeak));

    static constexpr float kLinkToleranceDb    = 0.05f;
    static constexpr float kDefaultToleranceDb = 0.5f;
    static constexpr int drivesDb[] = { -12, -6, 0, +6, +12 };
    static constexpr int kNumDrives = (int) (sizeof (drivesDb) / sizeof (drivesDb[0]));
    static constexpr int kDefaultDrive = 2;
    static_assert (drivesDb[kDefaultDrive] == 0, "kDefaultDrive must index the 0 dB drive");

    float linkedDeltaDb[kNumDrives] {}, unlinkedDeltaDb[kNumDrives] {};
    for (bool linked : { true, false })
    {
        tape.autoComp.store     (linked, std::memory_order_relaxed);
        tape.outputGainDb.store (0.0f,   std::memory_order_relaxed);

        table += dusk::text::format ("      autoComp=%s\n", linked ? "ON " : "OFF");
        for (int d = 0; d < kNumDrives; ++d)
        {
            tape.inputGainDb.store ((float) drivesDb[d], std::memory_order_relaxed);
            auto m = runSynthetic (48000.0, 512, 16, 2,
                                    kInputAmpMinusSixDb, kToneHz, 24, 8);
            const float deltaDb = ampToDb (m.peakL / postStripPeak);
            table += dusk::text::format (
                "        drive=%+6.1f dB -> post-tape L=%.4f (%+.2f dBFS), "
                "delta=%+.2f dB\n",
                (float) drivesDb[d], m.peakL, ampToDb (m.peakL), deltaDb);
            (linked ? linkedDeltaDb : unlinkedDeltaDb)[d] = deltaDb;
        }
    }

    float worstLinkErrorDb = 0.0f;
    table += "      autoComp ON - (OFF - drive):\n";
    for (int d = 0; d < kNumDrives; ++d)
    {
        const float errorDb = linkedDeltaDb[d] - (unlinkedDeltaDb[d] - (float) drivesDb[d]);
        worstLinkErrorDb = std::max (worstLinkErrorDb, std::abs (errorDb));
        table += dusk::text::format ("        drive=%+6.1f dB -> %+.3f dB\n", (float) drivesDb[d], errorDb);
    }

    const float deltaAtDefault = linkedDeltaDb[kDefaultDrive];
    const bool pass = worstLinkErrorDb < kLinkToleranceDb
                   && std::abs (deltaAtDefault) < kDefaultToleranceDb;

    return dusk::text::format (
        "%s Master Tape gain audit (sweep)\n%s"
        "      Default (autoComp ON, drive 0 dB): %+.2f dB vs unity "
        "(pass if within %.1f dB)\n"
        "      autoComp ON worst |ON - (OFF - drive)| over -12..+12 dB: %.3f dB "
        "(pass if < %.2f dB at every drive point)",
        fmtPassFail (pass).c_str(),
        table.c_str(),
        deltaAtDefault, kDefaultToleranceDb,
        worstLinkErrorDb, kLinkToleranceDb);
   #else
    return std::string ("[SKIP] Master Tape gain audit - DUSKSTUDIO_HAS_DUSK_DSP not defined");
   #endif
}

namespace
{
// Goertzel sliding magnitude estimator. Returns the linear amplitude of a
// single discrete frequency component in the input buffer. O(N) per
// frequency; we only probe a handful so this is cheap compared to a full
// FFT and needs no FFT plumbing of its own.
float goertzelMagnitude (const float* x, int n, double freqHz, double sr)
{
    if (n <= 0 || sr <= 0.0) return 0.0f;
    const double k     = (double) n * freqHz / sr;
    const double omega = 2.0 * juce::MathConstants<double>::pi * k / (double) n;
    const double coeff = 2.0 * std::cos (omega);
    double q0 = 0.0, q1 = 0.0, q2 = 0.0;
    for (int i = 0; i < n; ++i)
    {
        q0 = coeff * q1 - q2 + (double) x[i];
        q2 = q1;
        q1 = q0;
    }
    const double re  = q1 - q2 * std::cos (omega);
    const double im  = q2 * std::sin (omega);
    const double mag = std::sqrt (re * re + im * im);
    return (float) (mag * 2.0 / (double) n);   // scale to amplitude
}

// Drive the engine with a tone for `warmup + measure` blocks, capture the
// last `captureSamples` L-channel samples for spectral analysis. Mirrors
// runSynthetic but exposes the raw buffer for FFT/Goertzel work.
void captureToneOutput (AudioEngine& engine, double sr, int blockSize,
                          int numInChannels, int numOutChannels,
                          float inputAmp, float toneHz,
                          int warmupBlocks, int captureSamples,
                          std::vector<float>& outBuffer)
{
    engine.prepareForSelfTest (sr, blockSize);

    std::vector<std::vector<float>> inputs ((size_t) numInChannels,
                                              std::vector<float> ((size_t) blockSize, 0.0f));
    std::vector<const float*> inputPtrs ((size_t) numInChannels, nullptr);
    for (int c = 0; c < numInChannels; ++c)
        inputPtrs[(size_t) c] = inputs[(size_t) c].data();

    std::vector<std::vector<float>> outputs ((size_t) numOutChannels,
                                               std::vector<float> ((size_t) blockSize, 0.0f));
    std::vector<float*> outputPtrs ((size_t) numOutChannels, nullptr);
    for (int c = 0; c < numOutChannels; ++c)
        outputPtrs[(size_t) c] = outputs[(size_t) c].data();

    duskstudio::device::CallbackContext ctx {};
    const double phaseInc = 2.0 * juce::MathConstants<double>::pi * (double) toneHz / sr;
    double phase = 0.0;

    outBuffer.clear();
    outBuffer.reserve ((size_t) captureSamples);

    const int measureBlocks = (captureSamples + blockSize - 1) / blockSize;
    const int totalBlocks   = warmupBlocks + measureBlocks;
    for (int b = 0; b < totalBlocks; ++b)
    {
        for (int s = 0; s < blockSize; ++s)
        {
            inputs[0][(size_t) s] = inputAmp * (float) std::sin (phase);
            phase += phaseInc;
            if (phase >= 2.0 * juce::MathConstants<double>::pi)
                phase -= 2.0 * juce::MathConstants<double>::pi;
        }
        for (auto& o : outputs) std::fill (o.begin(), o.end(), 0.0f);
        engine.audioDeviceIOCallback (
            inputPtrs.data(), numInChannels,
            outputPtrs.data(), numOutChannels,
            blockSize, ctx);
        if (b >= warmupBlocks)
            for (int s = 0; s < blockSize
                              && (int) outBuffer.size() < captureSamples; ++s)
                outBuffer.push_back (outputs[0][(size_t) s]);
    }
}

// The DSP lane of `lanes` that runs track t.
int dspLaneOf (int t, int lanes)
{
    int lane = 0;
    while (lane + 1 < lanes && AudioEngine::dspLaneFirstTrack (lane + 1, lanes) <= t) ++lane;
    return lane;
}

// A track the pool tests can drive with a tone: not frozen, and with neither a
// hardware insert nor anything loaded in its insert. Stopped, a frozen track
// has no source, a hardware insert runs outside the lanes, and a loaded slot
// may be an instrument that makes nothing of the tone or an effect that does
// not repeat itself.
bool isPlainTrack (const AudioEngine& engine, Session& session, int t)
{
    const auto& strip = engine.getChannelStrip (t);
    const bool anythingLoaded = strip.getPluginSlot().isLoaded() || strip.isBuiltinLoaded()
        || strip.isNativeClapLoaded() || strip.isNativeLv2Loaded() || strip.isNativeVst3Loaded()
        || strip.isNativeAuLoaded() || strip.isNativeMultisampleLoaded();
    return ! session.track (t).frozen.load (std::memory_order_acquire)
        && strip.insertMode.load (std::memory_order_relaxed) != ChannelStrip::kInsertHardware
        && ! anythingLoaded;
}

// A strip compressor setting as the old core took it, which the comp cases
// were written in.
struct LegacyStripComp
{
    float optoPeakRed, optoGain;
    float fetInput, fetOutput, fetAttackMs;
    int   fetRatio;
    float fetReleaseMs;
    float vcaThresholdDb, vcaRatio, vcaOutputDb;
};

// Sets the strip's Multi-Comp 2 values to what a format-11 session holding
// `old` migrates to, over the strip defaults.
void setStripComp (ChannelStripParams& strip, const LegacyStripComp& old)
{
    auto& comp = strip.comp;
    comp.resetToDefaults (CompStage::Strip);
    comp.set (CompParamId::OptoPeakReduction, legacycomp::optoPeakReduction (old.optoPeakRed));
    comp.set (CompParamId::OptoGain,          legacycomp::optoGain (old.optoGain));
    comp.set (CompParamId::FetInput,          legacycomp::fetInput (old.fetInput));
    comp.set (CompParamId::FetOutput,         legacycomp::fetOutput (old.fetOutput));
    comp.set (CompParamId::FetAttack,         legacycomp::fetAttack (old.fetAttackMs, old.fetRatio));
    comp.set (CompParamId::FetRelease,        legacycomp::fetRelease (old.fetReleaseMs));
    comp.set (CompParamId::FetRatio,          (float) old.fetRatio);
    comp.set (CompParamId::VcaThreshold,      legacycomp::vcaThreshold (old.vcaThresholdDb));
    comp.set (CompParamId::VcaCompression,    legacycomp::vcaCompression (old.vcaRatio));
    comp.set (CompParamId::VcaOutput,         legacycomp::vcaOutput (old.vcaOutputDb));
}
} // namespace

std::string AudioPipelineSelfTest::testCompEachMode()
{
    // -18 dBFS @ 1 kHz through each comp mode on track 0. Goertzel measures
    // fundamental + first 4 harmonics; the 17 kHz bin acts as a "no-signal-
    // expected-here" alias floor (with 4x oversampling + half-band downsampler,
    // anything above ~6 kHz harmonic content should be deeply attenuated).
    //
    // Pass criteria per mode:
    //   * Fundamental > -25 dBFS (comp + saturation should not crush below this)
    //   * Alias floor at 17 kHz < -60 dBFS (donor saturation aliasing budget)
    //
    // Settings per mode are moderate (similar to real-world tracking use).
    constexpr double sr = 48000.0;
    constexpr int    bs = 512;
    constexpr int    captureSamples = 8192;
    constexpr int    warmupBlocks   = 32;     // ~340 ms; smoothers + envelopes settle
    constexpr float  inputAmp       = 0.1259f;   // -18 dBFS

    struct ModeSpec { int idx; const char* label; };
    const ModeSpec modes[] = {
        { 0, "Opto" }, { 1, "FET" }, { 2, "VCA" }
    };

    std::string table;
    bool allPass = true;

    for (const auto& m : modes)
    {
        prepareCleanState();
        auto& t0s = session.track (0).strip;
        t0s.compEnabled.store (true, std::memory_order_relaxed);
        t0s.compMode   .store (m.idx, std::memory_order_relaxed);

        // Moderate, mode-appropriate settings so all 3 actually engage on a
        // -18 dBFS sine + audibly compress without slamming the donor's
        // hard ±2.0 clip: the old core's values as a format-11 session holding
        // them plays them now.
        setStripComp (t0s, { 50.0f, 60.0f, 12.0f, 0.0f, 1.0f, 1, 200.0f,
                             -24.0f, 4.0f, 0.0f });

        std::vector<float> buf;
        captureToneOutput (engine, sr, bs, 16, 2, inputAmp, kToneHz,
                            warmupBlocks, captureSamples, buf);

        const int n = (int) buf.size();
        const float fund   = goertzelMagnitude (buf.data(), n, 1000.0,  sr);
        const float h2     = goertzelMagnitude (buf.data(), n, 2000.0,  sr);
        const float h3     = goertzelMagnitude (buf.data(), n, 3000.0,  sr);
        const float h4     = goertzelMagnitude (buf.data(), n, 4000.0,  sr);
        const float h5     = goertzelMagnitude (buf.data(), n, 5000.0,  sr);
        const float alias  = goertzelMagnitude (buf.data(), n, 17000.0, sr);
        const float harmonicRms = std::sqrt (h2*h2 + h3*h3 + h4*h4 + h5*h5);
        const float thd     = fund > 0.0f ? harmonicRms / fund : 0.0f;

        const bool fundOk  = ampToDb (fund)  > -25.0f;
        const bool aliasOk = ampToDb (alias) < -60.0f;
        const bool pass    = fundOk && aliasOk;
        if (! pass) allPass = false;

        table += dusk::text::format (
            "      %s  fund=%+6.2f dBFS  H2=%+6.2f  H3=%+6.2f  H4=%+6.2f  "
            "H5=%+6.2f  THD=%5.2f%%  alias17k=%+7.2f dBFS  %s\n",
            m.label,
            ampToDb (fund),
            ampToDb (h2),
            ampToDb (h3),
            ampToDb (h4),
            ampToDb (h5),
            thd * 100.0f,
            ampToDb (alias),
            pass ? "OK" : "FAIL");
    }

    return dusk::text::format (
        "%s Channel comp (Opto / FET / VCA) on -18 dBFS @ 1 kHz\n%s",
        fmtPassFail (allPass).c_str(),
        table.c_str());
}

std::string AudioPipelineSelfTest::testCompHeavyGR()
{
    // Heavy gain-reduction stress: push each mode to its aggressive corner
    // and measure how much harmonic + alias energy comes out. This run is
    // CHARACTERIZATION ONLY (no pass/fail) - distortion under heavy GR is
    // partially inherent (fast-attack envelope chatter, asymmetric sat) and
    // partially side-effect (donor hard clip when makeup pushes hot). The
    // table tells us which.
    //
    // Drive level raised to -6 dBFS so heavy comp settings actually engage.
    constexpr double sr = 48000.0;
    constexpr int    bs = 512;
    constexpr int    captureSamples = 8192;
    constexpr int    warmupBlocks   = 48;
    constexpr float  inputAmp       = 0.5012f;   // -6 dBFS, hot

    struct Spec
    {
        int idx; const char* label;
        // mode-specific extreme settings, in the old core's terms
        LegacyStripComp settings;
    };
    const Spec specs[] = {
        // Opto: max peak-red + high gain = LA-2A "slammed" sound
        { 0, "Opto-extreme",  { 100.0f, 80.0f, 0.0f, 0.0f, 1.0f, 0, 200.0f,
                                0.0f, 4.0f, 0.0f } },
        // FET: +40 dB input drive + ALL ratio = 1176 "British Mode" smash
        { 1, "FET-allbutton", { 50.0f, 50.0f, 40.0f, -10.0f, 0.02f, 4, 50.0f,
                                0.0f, 4.0f, 0.0f } },
        // VCA: -36 dB thresh + 20:1 ratio + +12 dB makeup = brick limiter
        { 2, "VCA-brick",     { 50.0f, 50.0f, 0.0f, 0.0f, 1.0f, 0, 200.0f,
                                -36.0f, 20.0f, 12.0f } }
    };

    std::string table;
    for (const auto& s : specs)
    {
        prepareCleanState();
        auto& t0s = session.track (0).strip;
        t0s.compEnabled.store (true, std::memory_order_relaxed);
        t0s.compMode   .store (s.idx, std::memory_order_relaxed);
        setStripComp (t0s, s.settings);

        std::vector<float> buf;
        captureToneOutput (engine, sr, bs, 16, 2, inputAmp, kToneHz,
                            warmupBlocks, captureSamples, buf);

        const int n = (int) buf.size();
        const float fund  = goertzelMagnitude (buf.data(), n, 1000.0,  sr);
        const float h2    = goertzelMagnitude (buf.data(), n, 2000.0,  sr);
        const float h3    = goertzelMagnitude (buf.data(), n, 3000.0,  sr);
        const float h4    = goertzelMagnitude (buf.data(), n, 4000.0,  sr);
        const float h5    = goertzelMagnitude (buf.data(), n, 5000.0,  sr);
        const float alias = goertzelMagnitude (buf.data(), n, 17000.0, sr);
        const float harmonicRms = std::sqrt (h2*h2 + h3*h3 + h4*h4 + h5*h5);
        const float thd = fund > 0.0f ? harmonicRms / fund : 0.0f;
        float peak = 0.0f;
        for (float v : buf) if (std::abs (v) > peak) peak = std::abs (v);

        table += dusk::text::format (
            "      %s  peak=%+6.2f  fund=%+6.2f  H2=%+6.2f  H3=%+6.2f  "
            "H4=%+6.2f  H5=%+6.2f  THD=%6.2f%%  alias17k=%+7.2f\n",
            s.label,
            ampToDb (peak),
            ampToDb (fund),
            ampToDb (h2),
            ampToDb (h3),
            ampToDb (h4),
            ampToDb (h5),
            thd * 100.0f,
            ampToDb (alias));
    }

    return dusk::text::format (
        "[INFO] Channel comp heavy-GR characterization (-6 dBFS in, extreme settings)\n%s"
        "      Heavy-GR distortion is partly intrinsic (envelope chatter,\n"
        "      asymmetric saturation) and partly side-effect (donor clip if\n"
        "      makeup pushes hot). 17 kHz floor < -50 dBFS = OS doing its job.",
        table.c_str());
}

std::string AudioPipelineSelfTest::testCompPerTrack()
{
    // Wiring uniformity: run the same Opto-comp config on each of the 16
    // tracks one at a time. Output peaks must agree within tolerance,
    // otherwise something is wired differently per-track (regression).
    constexpr double sr = 48000.0;
    constexpr int    bs = 512;
    constexpr int    captureSamples = 4096;
    constexpr int    warmupBlocks   = 24;
    constexpr float  inputAmp       = 0.1259f;

    float peaks[Session::kNumTracks] {};
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        // Unmute target track, mute the rest. Inputs land on track t when
        // its inputSource follows the track index (-2 = follow).
        for (int i = 0; i < Session::kNumTracks; ++i)
        {
            auto& ts = session.track (i).strip;
            ts.faderDb     .store (0.0f, std::memory_order_relaxed);
            ts.pan         .store (0.0f, std::memory_order_relaxed);
            ts.mute        .store (i != t, std::memory_order_relaxed);
            ts.solo        .store (false, std::memory_order_relaxed);
            ts.compEnabled .store (i == t, std::memory_order_relaxed);
            ts.compMode    .store (0, std::memory_order_relaxed);   // Opto
            ts.comp.resetToDefaults (CompStage::Strip);
            ts.comp.set (CompParamId::OptoPeakReduction, legacycomp::optoPeakReduction (50.0f));
            ts.comp.set (CompParamId::OptoGain, legacycomp::optoGain (60.0f));
            // Force every tested track direct-to-master; a live bus assignment
            // would route it through bus EQ/comp/fader and skew the per-track
            // peak comparison. (saveState/restoreState round-trip the routing.)
            for (int b = 0; b < ChannelStripParams::kNumBuses; ++b)
                ts.busAssign[(size_t) b].store (false, std::memory_order_relaxed);
            session.track (i).inputMonitor.store (i == t, std::memory_order_relaxed);
            session.track (i).recordArmed .store (false, std::memory_order_relaxed);
            session.track (i).inputSource .store (t, std::memory_order_relaxed);
        }
        session.recomputeRtCounters();

        // Drive input channel t (track t reads from input t when source is
        // explicit). captureToneOutput puts the sine on input 0, so we
        // temporarily route track t to follow input 0 via inputSource=0.
        session.track (t).inputSource.store (0, std::memory_order_relaxed);

        std::vector<float> buf;
        captureToneOutput (engine, sr, bs, 16, 2, inputAmp, kToneHz,
                            warmupBlocks, captureSamples, buf);

        float peak = 0.0f;
        for (float v : buf) if (std::abs (v) > peak) peak = std::abs (v);
        peaks[t] = peak;
    }

    float minP = peaks[0], maxP = peaks[0];
    for (int t = 1; t < Session::kNumTracks; ++t)
    {
        minP = std::min (minP, peaks[t]);
        maxP = std::max (maxP, peaks[t]);
    }
    const float spreadDb = (minP > 0.0f)
                              ? std::abs (ampToDb (maxP) - ampToDb (minP))
                              : 999.0f;
    const bool pass = spreadDb < 0.5f && minP > 0.01f;

    return dusk::text::format (
        "%s Comp wiring uniformity across 16 tracks (Opto)\n"
        "      peak min=%+6.2f dBFS  max=%+6.2f dBFS  spread=%.3f dB "
        "(pass if spread < 0.5 dB AND min > -40 dBFS)",
        fmtPassFail (pass).c_str(),
        ampToDb (minP),
        ampToDb (maxP),
        spreadDb);
}

std::string AudioPipelineSelfTest::probeUMC1820AlsaFormat()
{
    // Explicitly open the UMC1820 on the native ALSA backend (raw hw: PCM) so
    // the device-open stderr line shows the negotiated format/bit depth for
    // the exact hardware the user selects in the dialog. Fails honestly with
    // the backend's EBUSY guidance when another audio server holds the device.
    std::string out;
    out += "--- UMC1820 ALSA Direct Open Probe ---\n";

    // ALSA-specific by construction (forces the ALSA backend, probes a
    // hardware-name it exposes). Skip entirely when ALSA isn't registered so
    // the probe never switches the active backend to a type that doesn't exist.
    bool alsaAvailable = false;
    for (auto* t : deviceManager.getAvailableDeviceTypes())
        if (t != nullptr && t->getTypeName() == "ALSA") { alsaAvailable = true; break; }
    if (! alsaAvailable)
    {
        out += "  (ALSA backend not available - probe skipped)\n";
        return out;
    }

    auto* origTypeObj = deviceManager.getCurrentDeviceType();
    const std::string origType = origTypeObj != nullptr ? origTypeObj->getTypeName() : std::string();
    // What is restored is saved as the user's choice: the chosen setup, not
    // the clock a held graph happens to run.
    const auto origSetup = deviceManager.getChosenSetup();

    deviceManager.setCurrentDeviceType ("ALSA", true);

    // The native backend enumerates one entry per hw:CARD,DEV PCM, named
    // "<card>, <pcm>" - no surround-mode aliases.
    const std::vector<std::string> candidates {
        "UMC1820, USB Audio"
    };

    for (const auto& name : candidates)
    {
        auto setup = deviceManager.getSetup();
        setup.outputDeviceName        = name;
        setup.useDefaultInputChannels = true;
        setup.useDefaultOutputChannels = true;

        const auto err = deviceManager.setSetup (setup, /*treatAsChosen*/ true);
        if (! err.empty())
        {
            out += "  " + name + ": ERROR " + err + "\n";
            // A busy hw: device (held by PipeWire/JACK) fails the channel
            // probe, which surfaces as zero selectable channels rather than
            // EBUSY - annotate so it doesn't read as a mask bug.
            if (dusk::text::contains (err, "no input or output channels"))
                out += "      (device likely held by another audio server - the channel probe saw 0 channels)\n";
            continue;
        }

        if (auto* dev = deviceManager.getCurrentDevice())
        {
            out += dusk::text::format (
                "  %s\n      OPENED rate=%.0f buf=%d in=%d out=%d "
                "(see [Dusk Studio/ALSA] opened line in stderr for format/bits)\n",
                name.c_str(),
                dev->getCurrentSampleRate(),
                dev->getCurrentBufferSizeSamples(),
                dev->getActiveInputChannels().count(),
                dev->getActiveOutputChannels().count());
        }
        else
        {
            out += "  " + name + ": OPEN-FAILED (getCurrentDevice() == nullptr)\n";
        }
    }

    deviceManager.setCurrentDeviceType (origType, true);
    if (const auto err = deviceManager.setSetup (origSetup, true); ! err.empty())
        out += "  (restore FAILED: " + err + ")\n";
    return out;
}

std::string AudioPipelineSelfTest::testCloneTrackNativeInsert()
{
#if ! DUSKSTUDIO_HAS_NATIVE_CLAP
    return "[SKIP] Clone track native insert: no native CLAP support in this build";
#else
    const char* fixturePath = std::getenv ("DUSKSTUDIO_CLAP_STATE_FIXTURE");
    if (fixturePath == nullptr || *fixturePath == '\0')
        return "[SKIP] Clone track native insert: DUSKSTUDIO_CLAP_STATE_FIXTURE unset";

    constexpr double sr = 48000.0;
    constexpr int blockSize = 64;
    constexpr int srcIdx = 6;
    constexpr int dstIdx = 7;
    constexpr const char* fixtureId = "studio.dusk.test.multi-bus";

    prepareCleanState();
    engine.prepareForSelfTest (sr, blockSize);

    auto& srcTrack = session.track (srcIdx);
    auto& dstTrack = session.track (dstIdx);
    auto& srcStrip = engine.getChannelStrip (srcIdx);
    auto& dstStrip = engine.getChannelStrip (dstIdx);

    const auto savedSrcName = srcTrack.name;
    const auto savedDstName = dstTrack.name;
    const auto savedSrcPath = srcTrack.nativeClapPath;
    const auto savedDstPath = dstTrack.nativeClapPath;
    const auto savedSrcId = srcTrack.nativeClapPluginId;
    const auto savedDstId = dstTrack.nativeClapPluginId;
    const auto savedSrcState = srcTrack.nativeClapStateBase64;
    const auto savedDstState = dstTrack.nativeClapStateBase64;

    auto restore = [&]
    {
        srcStrip.unloadNativeClap();
        dstStrip.unloadNativeClap();
        srcTrack.name = savedSrcName;
        dstTrack.name = savedDstName;
        srcTrack.nativeClapPath = savedSrcPath;
        dstTrack.nativeClapPath = savedDstPath;
        srcTrack.nativeClapPluginId = savedSrcId;
        dstTrack.nativeClapPluginId = savedDstId;
        srcTrack.nativeClapStateBase64 = savedSrcState;
        dstTrack.nativeClapStateBase64 = savedDstState;
    };

    std::vector<std::string> failures;
    auto expect = [&failures] (bool condition, const char* message)
    {
        if (! condition) failures.emplace_back (message);
        return condition;
    };

    const auto fixture = std::filesystem::u8path (fixturePath);
    std::string error;
    if (! srcStrip.getNativeClapSlot().load (fixture, sr, blockSize, error, fixtureId))
    {
        restore();
        return "[FAIL] Clone track native insert: could not load the fixture (" + error + ")";
    }

    // Drive the plug-in so its state diverges from the one it loads with,
    // otherwise a clone that dropped the blob entirely would still compare
    // equal to a freshly constructed destination.
    std::array<float, blockSize> left {};
    std::array<float, blockSize> right {};
    for (int i = 0; i < 4; ++i)
        srcStrip.getNativeClapSlot().processStereo (
            left.data(), right.data(), left.data(), right.data(), blockSize);

    engine.publishPluginStateForSave (true);
    const auto sourceState = srcTrack.nativeClapStateBase64;
    expect (srcTrack.nativeClapPath.toStdString() == fixture.u8string(),
            "source path was not published");
    expect (sourceState.isNotEmpty(), "source state was empty before the clone");

    CloneTrackAction clone (session, engine, srcIdx, dstIdx);
    if (! expect (clone.perform(), "perform() refused the clone"))
    {
        restore();
        return "[FAIL] Clone track native insert: " + failures.front();
    }

    expect (dstTrack.nativeClapPath.toStdString() == fixture.u8string(),
            "clone did not carry the plug-in path");
    expect (dstTrack.nativeClapPluginId == fixtureId,
            "clone did not carry the plug-in ID");
    expect (dstTrack.nativeClapStateBase64 == sourceState,
            "clone did not carry the plug-in state");
    expect (dstStrip.isNativeClapLoaded(), "clone left the destination slot offline");
    expect (dstTrack.name == savedSrcName + " (copy)", "clone did not tag the name");
    expect (srcTrack.nativeClapStateBase64 == sourceState,
            "clone disturbed the source state");

    expect (clone.undo(), "undo() refused");
    expect (dstTrack.nativeClapPath == savedDstPath,
            "undo did not restore the destination path");
    expect (dstTrack.nativeClapPluginId == savedDstId,
            "undo did not restore the destination plug-in ID");
    expect (dstTrack.nativeClapStateBase64 == savedDstState,
            "undo did not restore the destination state");
    expect (! dstStrip.isNativeClapLoaded(),
            "undo left a plug-in on the destination slot");
    expect (dstTrack.name == savedDstName, "undo did not restore the destination name");
    expect (srcTrack.nativeClapStateBase64 == sourceState,
            "undo disturbed the source state");

    restore();

    if (failures.empty())
        return "[OK] Clone track native insert: CLAP identity and state clone and undo";
    return "[FAIL] Clone track native insert: "
             + dusk::text::joinIntoString (failures, "; ");
#endif
}

std::string AudioPipelineSelfTest::testBackendsOpenCleanly()
{
    std::string out;
    out += "--- Backend Open Tests ---\n";

    // Capture the user's chosen setup to restore: the restore saves it, and a
    // held graph's clock is not theirs.
    auto* origTypeObj = deviceManager.getCurrentDeviceType();
    const std::string origType = origTypeObj != nullptr ? origTypeObj->getTypeName() : std::string();
    const auto origSetup = deviceManager.getChosenSetup();

    const auto types = deviceManager.getAvailableDeviceTypes();
    for (auto* type : types)
    {
        if (type == nullptr) continue;

        type->scanForDevices();
        const auto outDevs = type->getDeviceNames (false);
        const auto inDevs  = type->getDeviceNames (true);

        out += dusk::text::format ("  Backend: %s | %d out devs, %d in devs\n",
                                   type->getTypeName().c_str(),
                                   (int) outDevs.size(), (int) inDevs.size());
        for (const auto& d : outDevs) out += "      out: " + d + "\n";
        for (const auto& d : inDevs)  out += "      in:  " + d + "\n";

        // Try opening the type's default device. A backend switch selects
        // nothing on its own (pick-backend -> pick-device contract), so name
        // the type's default device explicitly.
        deviceManager.setCurrentDeviceType (type->getTypeName(), /*treatAsChosen*/ true);
        {
            device::DeviceSetup pick;
            const int outIdx = type->getDefaultDeviceIndex (false);
            const int inIdx  = type->getDefaultDeviceIndex (true);
            if (outIdx >= 0 && outIdx < (int) outDevs.size()) pick.outputDeviceName = outDevs[(size_t) outIdx];
            if (inIdx  >= 0 && inIdx  < (int) inDevs.size())  pick.inputDeviceName  = inDevs[(size_t) inIdx];
            pick.useDefaultInputChannels  = true;
            pick.useDefaultOutputChannels = true;
            if (const auto err = deviceManager.setSetup (pick, /*treatAsChosen*/ true); ! err.empty())
                out += "      setSetup: " + err + "\n";
        }
        if (auto* dev = deviceManager.getCurrentDevice())
        {
            out += dusk::text::format (
                "      OPENED  rate=%.0f buf=%d in=%d out=%d\n",
                dev->getCurrentSampleRate(),
                dev->getCurrentBufferSizeSamples(),
                dev->getActiveInputChannels().count(),
                dev->getActiveOutputChannels().count());
        }
        else
        {
            out += "      OPEN-FAILED (deviceManager.getCurrentDevice() returned nullptr)\n";
        }
    }

    // Restore.
    deviceManager.setCurrentDeviceType (origType, /*treatAsChosen*/ true);
    if (const auto err = deviceManager.setSetup (origSetup, /*treatAsChosen*/ true); ! err.empty())
        out += "  (restore FAILED: " + err + ")\n";
    else
        out += "  (restored original setup: " + origType + ")\n";
    return out;
}

std::string AudioPipelineSelfTest::testParallelMatchesSerial()
{
    using std::max;
    using std::min;
    constexpr int    bs = 256, numIn = 16, numOut = 2;
    constexpr double sr = 48000.0;
    // Long warmup so every strip's IIR transient (notably the low-freq HPF,
    // which has a slow settle) fully decays before measuring - otherwise two
    // serial runs measured mid-transient differ and the baseline is noisy.
    constexpr int    warmup = 256, measure = 16;
    constexpr int    activeTracks = 16;        // spread across every worker lane

    // Mirror the engine's own cap. 0 workers on hosts with < 3 cores - there the
    // parallel path is the serial path, so the comparison is trivially equal.
    const int testWorkers = max (0, min (juce::SystemStats::getNumCpus() - 2, 15));

    // Active strips: monitor input (sine on every input channel), HPF + per-track-
    // distinct 4-band EQ + fader so each lane carries decorrelated, non-trivial DSP
    // output - making the serial-vs-parallel reduce a real float-reassociation test,
    // not an all-zeros sum. Comp stays OFF deliberately: the donor compressor's
    // envelope is not guaranteed to reset bit-identically across two prepare calls,
    // and over a sustained tone a slow release would make even two SERIAL runs
    // differ. EQ/IIR filters DO fully reset in prepare (see the IIR idempotency unit
    // test), so per-strip output is deterministic and the test isolates the sum
    // ordering, which is the only thing the worker pool changes.
    prepareCleanState();
    for (int t = 0; t < activeTracks; ++t)
    {
        auto& tr = session.track (t);
        auto& ts = tr.strip;
        tr.mode.store         ((int) Track::Mode::Mono, std::memory_order_relaxed);
        tr.inputSource.store  (-2, std::memory_order_relaxed);   // follow track index
        tr.inputMonitor.store (true, std::memory_order_relaxed);
        ts.mute.store         (false, std::memory_order_relaxed);
        ts.compEnabled.store  (false, std::memory_order_relaxed);
        ts.hpfEnabled.store   (true,  std::memory_order_relaxed);
        ts.lfGainDb.store     ((float) (t % 5) - 2.0f, std::memory_order_relaxed);
        ts.lmGainDb.store     (1.0f - (float) (t % 4), std::memory_order_relaxed);
        ts.hmGainDb.store     ((float) (t % 3) - 1.0f, std::memory_order_relaxed);
        ts.hfGainDb.store     (2.0f - (float) (t % 3), std::memory_order_relaxed);
        ts.faderDb.store      (-3.0f, std::memory_order_relaxed);
        ts.pan.store          (((float) (t % 7) - 3.0f) / 6.0f, std::memory_order_relaxed);
        // Route direct to master regardless of the loaded session's routing, so
        // the active strips deterministically feed the mix the test measures.
        for (int b = 0; b < ChannelStripParams::kNumBuses; ++b)
            ts.busAssign[(size_t) b].store (false, std::memory_order_relaxed);
    }
    session.recomputeRtCounters();

    auto capture = [&] (int workers, std::vector<float>& outL, std::vector<float>& outR)
    {
        // prepareForSelfTest reconciles the pool from env/desiredWorkers; override
        // it AFTER so the requested count sticks. Both runs reset identical DSP
        // state here (workers change only the sum order, never per-strip state).
        engine.prepareForSelfTest (sr, bs);
        engine.setWorkerCountForTest (workers);

        std::vector<std::vector<float>> ins ((size_t) numIn, std::vector<float> ((size_t) bs, 0.0f));
        std::vector<const float*> inP ((size_t) numIn);
        for (int c = 0; c < numIn; ++c) inP[(size_t) c] = ins[(size_t) c].data();
        std::vector<std::vector<float>> outs ((size_t) numOut, std::vector<float> ((size_t) bs, 0.0f));
        std::vector<float*> outP ((size_t) numOut);
        for (int c = 0; c < numOut; ++c) outP[(size_t) c] = outs[(size_t) c].data();

        duskstudio::device::CallbackContext ctx {};
        const double inc = 2.0 * juce::MathConstants<double>::pi * (double) kToneHz / sr;
        std::vector<double> phase ((size_t) numIn, 0.0);
        outL.clear(); outR.clear();

        for (int b = 0; b < warmup + measure; ++b)
        {
            for (int c = 0; c < numIn; ++c)
            {
                double ph = phase[(size_t) c] + (double) c * 0.13;  // per-channel offset
                for (int s = 0; s < bs; ++s)
                {
                    ins[(size_t) c][(size_t) s] = kInputAmpMinusSixDb * (float) std::sin (ph);
                    ph += inc;
                }
                phase[(size_t) c] += inc * (double) bs;
            }
            for (auto& o : outs) std::fill (o.begin(), o.end(), 0.0f);
            engine.audioDeviceIOCallback (inP.data(), numIn, outP.data(), numOut, bs, ctx);
            if (b >= warmup)
                for (int s = 0; s < bs; ++s)
                {
                    outL.push_back (outs[0][(size_t) s]);
                    outR.push_back (outs[1][(size_t) s]);
                }
        }
    };

    std::vector<float> sL, sR, s2L, s2R, pL, pR;
    capture (0, sL, sR);
    capture (0, s2L, s2R);             // self-consistency: two serial runs must match
    capture (testWorkers, pL, pR);
    engine.setWorkerCountForTest (0);   // leave the engine serial for later tests

    // NaN once a sample in either capture is not finite, which fails every bound
    // the difference is held to; std::max on its own would drop it.
    auto maxAbsDiff = [] (const std::vector<float>& aL, const std::vector<float>& aR,
                          const std::vector<float>& bL, const std::vector<float>& bR)
    {
        const size_t m = std::min (aL.size(), bL.size());
        float d = 0.0f;
        for (size_t i = 0; i < m; ++i)
        {
            const float l = std::abs (aL[i] - bL[i]), r = std::abs (aR[i] - bR[i]);
            if (! std::isfinite (l) || ! std::isfinite (r))
                return std::numeric_limits<float>::quiet_NaN();
            d = std::max ({ d, l, r });
        }
        return d;
    };

    const size_t n = min (sL.size(), pL.size());
    float peak = 0.0f;
    for (size_t i = 0; i < n; ++i)
        peak = std::max ({peak, std::abs (sL[i]), std::abs (sR[i])});

    const float serialDiff   = maxAbsDiff (sL, sR, s2L, s2R);
    const float parallelDiff = maxAbsDiff (sL, sR, pL, pR);

    // The real invariant: enabling workers must not change the mix any more than
    // re-running serial does. We compare parallelDiff against the serial-vs-serial
    // baseline (not an absolute floor) because the serial path itself isn't
    // bit-deterministic across two prepare+drive cycles - and a buggy reduce
    // (dropped/double-counted strip, wrong lane partition) would push parallelDiff
    // to ~unity, far past serialDiff + the pure 16-way sum-reorder term.
    constexpr float kReassocTol = 2.0e-5f;
    const bool sizeOK    = sL.size() == pL.size() && sL.size() == s2L.size() && n > 0;
    const bool signalOK  = peak > 1.0e-3f;                  // we actually drove signal
    const bool matchOK   = testWorkers == 0 || parallelDiff <= serialDiff + kReassocTol;
    const bool pass      = sizeOK && signalOK && matchOK;

    return dusk::text::format (
        "%s Parallel Matches Serial (%d active tracks, %d workers vs serial)\n"
        "      serial-vs-serial = %.3e   serial-vs-parallel = %.3e   (reassoc tol %.1e, peak %.4f)%s",
        fmtPassFail (pass).c_str(),
        activeTracks, testWorkers,
        (double) serialDiff, (double) parallelDiff, (double) kReassocTol, (double) peak,
        testWorkers == 0 ? "  [host < 3 cores: parallel == serial by construction]"
        : ! signalOK      ? "  <-- no signal reached the mix"
        : ! matchOK       ? "  <-- parallel diverged from serial beyond the serial baseline"
                          : "");
}

std::string AudioPipelineSelfTest::testPoolDispatchRule()
{
    static constexpr int    bs = 256, numIn = 16, numOut = 2, numBlocks = 48;
    static constexpr double sr = 48000.0;
    static constexpr double kTwoPi = 6.283185307179586;
    static constexpr float  kReassocTol = 2.0e-5f;

    engine.prepareForSelfTest (sr, bs);
    engine.setWorkerCountForTest (AudioEngine::getMaxWorkerCount());
    const int workers = engine.activeDspWorkersForTest();
    if (workers == 0)
    {
        engine.setWorkerCountForTest (0);
        return "[PASS] Pool Dispatch Rule: SKIPPED (host < 3 cores: no worker pool)";
    }
    const int lanes = workers + 1;

    // Busy tracks monitor a tone through distinct EQ. Every other track is a
    // muted audio track, whose chain does not run whatever it holds.
    std::vector<int> candidates;
    for (int t = 0; t < Session::kNumTracks; ++t)
        if (isPlainTrack (engine, session, t))
            candidates.push_back (t);
    if (candidates.size() < 16)
    {
        engine.setWorkerCountForTest (0);
        return "[PASS] Pool Dispatch Rule: SKIPPED (fewer than 16 tracks free of a freeze or a loaded insert)";
    }

    const auto configure = [this] (const std::vector<int>& busy)
    {
        prepareCleanState();
        for (int t = 0; t < Session::kNumTracks; ++t)
        {
            auto& tr = session.track (t);
            tr.mode.store         ((int) Track::Mode::Mono, std::memory_order_relaxed);
            tr.inputMonitor.store (false, std::memory_order_relaxed);
            tr.strip.mute.store   (true, std::memory_order_relaxed);
        }
        for (const int t : busy)
        {
            auto& tr = session.track (t);
            auto& ts = tr.strip;
            tr.inputSource.store  (t % numIn, std::memory_order_relaxed);
            tr.inputMonitor.store (true, std::memory_order_relaxed);
            ts.mute.store         (false, std::memory_order_relaxed);
            ts.compEnabled.store  (false, std::memory_order_relaxed);
            ts.hpfEnabled.store   (true,  std::memory_order_relaxed);
            ts.lfGainDb.store     ((float) (t % 5) - 2.0f, std::memory_order_relaxed);
            ts.lmGainDb.store     (1.0f - (float) (t % 4), std::memory_order_relaxed);
            ts.hmGainDb.store     ((float) (t % 3) - 1.0f, std::memory_order_relaxed);
            ts.hfGainDb.store     (2.0f - (float) (t % 3), std::memory_order_relaxed);
            ts.faderDb.store      (-3.0f, std::memory_order_relaxed);
            ts.pan.store          (((float) (t % 7) - 3.0f) / 6.0f, std::memory_order_relaxed);
            for (int b = 0; b < ChannelStripParams::kNumBuses; ++b)
                ts.busAssign[(size_t) b].store (false, std::memory_order_relaxed);
        }
        session.recomputeRtCounters();
    };

    struct Capture
    {
        std::vector<float> l, r;
        int pooled     = 0;   // blocks the pool ran
        int offRule    = 0;   // blocks run on more or fewer lanes than the rule gives
        int maxBusy    = 0;   // most strips that ran their chain in one block
        int maxLanes   = 0;   // most lanes one block ran on, the audio thread's included
        int idleWakes  = 0;   // wake-ups of workers no block dispatched
        int extraWakes = 0;   // wake-ups past the blocks that dispatched a worker
    };
    // toggled >= 0 mutes that track for every other run of 8 blocks.
    const auto capture = [&] (int poolWorkers, bool everyBlock, int toggled)
    {
        Capture c;
        engine.prepareForSelfTest (sr, bs);
        engine.setWorkerCountForTest (poolWorkers);
        engine.setPoolDispatchForcedForTest (everyBlock);

        std::vector<std::vector<float>> ins ((size_t) numIn, std::vector<float> ((size_t) bs, 0.0f));
        std::vector<const float*> inP ((size_t) numIn);
        for (int ch = 0; ch < numIn; ++ch) inP[(size_t) ch] = ins[(size_t) ch].data();
        std::vector<std::vector<float>> outs ((size_t) numOut, std::vector<float> ((size_t) bs, 0.0f));
        std::vector<float*> outP ((size_t) numOut);
        for (int ch = 0; ch < numOut; ++ch) outP[(size_t) ch] = outs[(size_t) ch].data();
        duskstudio::device::CallbackContext ctx {};
        const double inc = kTwoPi * (double) kToneHz / sr;

        // Every worker the pool holds, parked ones included. A worker counts a
        // wake before it acknowledges it, and the setup above waited for every
        // acknowledgement, so none from before the capture lands inside it.
        std::vector<std::uint32_t> wakesAt ((size_t) workers);
        std::vector<int> dispatchedBlocks ((size_t) workers, 0);
        for (int w = 0; w < workers; ++w)
            wakesAt[(size_t) w] = engine.dspWorkerWakesForTest (w);

        for (int b = 0; b < numBlocks; ++b)
        {
            if (toggled >= 0)
                session.track (toggled).strip.mute.store ((b / 8) % 2 == 1, std::memory_order_relaxed);
            for (int ch = 0; ch < numIn; ++ch)
                for (int s = 0; s < bs; ++s)
                    ins[(size_t) ch][(size_t) s] = kInputAmpMinusSixDb
                        * (float) std::sin (inc * (double) (b * bs + s) + 0.13 * (double) ch);
            for (auto& o : outs) std::fill (o.begin(), o.end(), 0.0f);

            const auto before = engine.getPoolDispatchCount();
            engine.audioDeviceIOCallback (inP.data(), numIn, outP.data(), numOut, bs, ctx);
            const bool pooled = engine.getPoolDispatchCount() != before;

            const int ran = engine.getLastPoolLanesForTest();

            int busy = 0;
            for (int t = 0; t < Session::kNumTracks; ++t)
            {
                const auto& strip = engine.getChannelStrip (t);
                if (strip.insertMode.load (std::memory_order_relaxed) != ChannelStrip::kInsertHardware
                    && strip.getLastProcessedSamples() > 0)
                    ++busy;
            }
            const int wantLanes = poolWorkers == 0 ? 0
                                : everyBlock      ? lanes
                                : busy >= 2       ? std::min (busy, lanes)
                                                  : 0;
            c.maxBusy  = std::max (c.maxBusy, busy);
            c.maxLanes = std::max (c.maxLanes, ran);
            c.pooled += pooled ? 1 : 0;
            if (pooled != (wantLanes >= 2) || ran != wantLanes)
                ++c.offRule;
            for (int w = 0; w + 1 < ran; ++w)
                ++dispatchedBlocks[(size_t) w];
            c.l.insert (c.l.end(), outs[0].begin(), outs[0].end());
            c.r.insert (c.r.end(), outs[1].begin(), outs[1].end());
        }
        engine.setPoolDispatchForcedForTest (false);

        // The last block's dispatched workers may not have counted their wake
        // yet; none counts one it was not dispatched for.
        for (int w = 0; w < workers; ++w)
        {
            const int woke = (int) (engine.dspWorkerWakesForTest (w) - wakesAt[(size_t) w]);
            if (dispatchedBlocks[(size_t) w] == 0)
                c.idleWakes += woke;
            else
                c.extraWakes += std::max (0, woke - dispatchedBlocks[(size_t) w]);
        }
        return c;
    };

    // NaN once a sample in either capture is not finite, as in testParallelMatchesSerial.
    const auto maxAbsDiff = [] (const Capture& a, const Capture& b)
    {
        float d = 0.0f;
        for (size_t i = 0; i < std::min (a.l.size(), b.l.size()); ++i)
        {
            const float l = std::abs (a.l[i] - b.l[i]), r = std::abs (a.r[i] - b.r[i]);
            if (! std::isfinite (l) || ! std::isfinite (r))
                return std::numeric_limits<float>::quiet_NaN();
            d = std::max ({ d, l, r });
        }
        return a.l.size() == b.l.size() ? d : 1.0f;
    };

    // The busy strips run one to a lane, up to every lane the pool holds, so
    // neighbouring tracks no longer share one. The counts in between take
    // some of the workers and leave the rest asleep.
    const int first = candidates.front(), last = candidates.back();
    const auto firstOf = [&candidates] (int n)
    {
        return std::vector<int> (candidates.begin(), candidates.begin() + n);
    };
    struct Case { std::string name; std::vector<int> busy; int toggled; };
    std::vector<Case> cases {
        { "no strip busy",                    {},                     -1 },
        { "1 strip busy",                     { first },              -1 },
        { "2 neighbouring strips busy",       firstOf (2),            -1 },
        { "2 strips busy, first and last",    { first, last },        -1 },
    };
    for (const int n : { 3, lanes - 1, lanes })
        if (n > 2 && (cases.size() == 4 || (int) cases.back().busy.size() < n))
            cases.push_back ({ std::to_string (n) + " neighbouring strips busy", firstOf (n), -1 });
    cases.push_back ({ "16 strips busy",                       firstOf (16),      -1 });
    cases.push_back ({ "first and last, last muted by turns",  { first, last },   last });

    bool pass = true;
    std::string detail;
    for (const auto& c : cases)
    {
        configure (c.busy);
        const int busy       = (int) c.busy.size();
        const int wantLanes  = busy >= 2 ? std::min (busy, lanes) : 0;
        const int wantPooled = wantLanes < 2 ? 0 : c.toggled >= 0 ? numBlocks / 2 : numBlocks;

        const auto serialA = capture (0, false, c.toggled);
        const auto serialB = capture (0, false, c.toggled);
        const auto rule    = capture (workers, false, c.toggled);
        const auto every   = capture (workers, true, c.toggled);

        float peak = 0.0f;
        for (size_t i = 0; i < serialA.l.size(); ++i)
            peak = std::max ({ peak, std::abs (serialA.l[i]), std::abs (serialA.r[i]) });
        const float baseline     = maxAbsDiff (serialA, serialB);
        const float ruleVsEvery  = maxAbsDiff (rule, every);
        const float ruleVsSerial = maxAbsDiff (rule, serialA);

        const float tolerance = rule.pooled > 0 ? kReassocTol : 0.0f;
        const int idleWakes = serialA.idleWakes + serialB.idleWakes + rule.idleWakes + every.idleWakes;
        const int extraWakes = rule.extraWakes + every.extraWakes;
        const bool ok = serialA.pooled == 0 && serialB.pooled == 0
                     && rule.offRule == 0 && every.offRule == 0
                     && rule.pooled == wantPooled && every.pooled == numBlocks
                     && rule.maxBusy == busy && rule.maxLanes == wantLanes && every.maxLanes == lanes
                     && idleWakes == 0 && extraWakes == 0
                     && ruleVsEvery <= baseline + tolerance
                     && ruleVsSerial <= baseline + tolerance
                     && (c.busy.empty() || peak > 1.0e-3f);
        pass = pass && ok;
        detail += dusk::text::format (
            "\n      %-36s busy %2d, on %d lane(s), pool ran %2d/%d blocks (%d/%d when every block goes), "
            "idle workers woken %d, rule vs every-block %.3e, rule vs serial %.3e, serial vs serial %.3e%s",
            c.name.c_str(), rule.maxBusy, rule.maxLanes, rule.pooled, numBlocks, every.pooled, numBlocks,
            idleWakes + extraWakes, (double) ruleVsEvery, (double) ruleVsSerial, (double) baseline,
            ok ? "" : "  <-- off the rule or off the every-block mix");
    }
    engine.setWorkerCountForTest (0);

    return dusk::text::format (
        "%s Pool Dispatch Rule (%d workers): the pool runs a block only when 2+ strips are busy, on one lane "
        "each up to all %d, waking no other worker, with the mix it makes when every block goes to every lane%s",
        fmtPassFail (pass).c_str(), workers, lanes, detail.c_str());
}

std::string AudioPipelineSelfTest::testHardwareInsertLeavesOffLanes()
{
    static constexpr int    bs = 256, numIn = 16, numOut = 4, sendL = 2, sendR = 3;
    static constexpr int    holdBlocks = 4, numBlocks = 40;
    static constexpr double sr = 48000.0;
    static constexpr double kTwoPi = 6.283185307179586;

    engine.prepareForSelfTest (sr, bs);
    engine.setWorkerCountForTest (AudioEngine::getMaxWorkerCount());
    const int workers = engine.activeDspWorkersForTest();
    if (workers == 0)
    {
        engine.setWorkerCountForTest (0);
        return "[PASS] Hardware Insert Leaves Off Lanes: SKIPPED (host < 3 cores: no worker pool)";
    }
    const int lanes = workers + 1;

    // The first and last plain tracks sit in different lanes, and both send
    // their hardware insert on one device output pair.
    std::vector<int> plain;
    for (int t = 0; t < Session::kNumTracks; ++t)
        if (isPlainTrack (engine, session, t))
            plain.push_back (t);
    if (plain.size() < 2 || dspLaneOf (plain.front(), lanes) == dspLaneOf (plain.back(), lanes))
    {
        engine.setWorkerCountForTest (0);
        return "[PASS] Hardware Insert Leaves Off Lanes: SKIPPED (no two plain tracks in different lanes)";
    }
    const std::array<int, 2> pair { plain.front(), plain.back() };

    prepareCleanState();
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        session.track (t).inputMonitor.store (false, std::memory_order_relaxed);
        session.track (t).strip.mute.store (true, std::memory_order_relaxed);
    }
    std::array<int, 2> savedInsertMode {};
    std::array<HardwareInsertRouting, 2> savedRouting {};
    std::array<int, 2> savedAutomationMode {};
    for (size_t i = 0; i < pair.size(); ++i)
    {
        const int t = pair[i];
        auto& tr = session.track (t);
        tr.mode.store         ((int) Track::Mode::Mono, std::memory_order_relaxed);
        tr.inputSource.store  (t % numIn, std::memory_order_relaxed);
        tr.inputMonitor.store (true, std::memory_order_relaxed);
        tr.strip.mute.store   (false, std::memory_order_relaxed);
        // Off, so a mute lane in Read mode cannot override the manual mute above.
        savedAutomationMode[i] = tr.automationMode.load (std::memory_order_relaxed);
        tr.automationMode.store ((int) AutomationMode::Off, std::memory_order_relaxed);
        for (int b = 0; b < ChannelStripParams::kNumBuses; ++b)
            tr.strip.busAssign[(size_t) b].store (false, std::memory_order_relaxed);
        savedRouting[i] = *tr.hardwareInsert.routing.read();
        tr.hardwareInsert.routing.publish (std::make_unique<HardwareInsertRouting> (
            HardwareInsertRouting { sendL, sendR, 0, 1, 0, 0 }));
        auto& strip = engine.getChannelStrip (t);
        savedInsertMode[i] = strip.insertMode.load (std::memory_order_acquire);
        strip.insertMode.store (ChannelStrip::kInsertHardware, std::memory_order_release);
    }
    session.recomputeRtCounters();

    // Every block goes to the pool, so a strip the engine does not hold back
    // runs in a worker lane.
    engine.prepareForSelfTest (sr, bs);
    engine.setWorkerCountForTest (workers);
    engine.setPoolDispatchForcedForTest (true);

    std::vector<std::vector<float>> ins ((size_t) numIn, std::vector<float> ((size_t) bs, 0.0f));
    std::vector<const float*> inP ((size_t) numIn);
    for (int ch = 0; ch < numIn; ++ch) inP[(size_t) ch] = ins[(size_t) ch].data();
    std::vector<std::vector<float>> outs ((size_t) numOut, std::vector<float> ((size_t) bs, 0.0f));
    std::vector<float*> outP ((size_t) numOut);
    for (int ch = 0; ch < numOut; ++ch) outP[(size_t) ch] = outs[(size_t) ch].data();
    duskstudio::device::CallbackContext ctx {};
    const double inc = kTwoPi * (double) kToneHz / sr;

    int pooled = 0, hardwareBlocks = 0, leavingBlocks = 0, inLanes = 0;
    float sendPeak = 0.0f;
    for (int b = 0; b < numBlocks; ++b)
    {
        if (b == holdBlocks)
            for (const int t : pair)
                engine.getChannelStrip (t).insertMode.store (ChannelStrip::kInsertEmpty,
                                                             std::memory_order_release);
        for (int ch = 0; ch < numIn; ++ch)
            for (int s = 0; s < bs; ++s)
                ins[(size_t) ch][(size_t) s] = kInputAmpMinusSixDb
                    * (float) std::sin (inc * (double) (b * bs + s) + 0.13 * (double) ch);
        for (auto& o : outs) std::fill (o.begin(), o.end(), 0.0f);

        const auto before = engine.getPoolDispatchCount();
        engine.audioDeviceIOCallback (inP.data(), numIn, outP.data(), numOut, bs, ctx);
        pooled += engine.getPoolDispatchCount() != before ? 1 : 0;

        for (const int t : pair)
        {
            const auto& strip = engine.getChannelStrip (t);
            if (strip.getLastProcessedSamples() == 0
                || strip.getActiveInsertMode() != ChannelStrip::kInsertHardware)
                continue;
            ++hardwareBlocks;
            if (strip.insertMode.load (std::memory_order_acquire) != ChannelStrip::kInsertHardware)
                ++leavingBlocks;
            if (! engine.stripHeldOnAudioThreadForTest (t))
                ++inLanes;
        }
        for (const int ch : { sendL, sendR })
            for (const float v : outs[(size_t) ch])
                sendPeak = std::max (sendPeak, std::abs (v));
    }
    engine.setPoolDispatchForcedForTest (false);
    engine.setWorkerCountForTest (0);

    bool settled = true;
    for (size_t i = 0; i < pair.size(); ++i)
    {
        const int t = pair[i];
        auto& strip = engine.getChannelStrip (t);
        settled = settled && strip.getActiveInsertMode() == ChannelStrip::kInsertEmpty;
        strip.insertMode.store (savedInsertMode[i], std::memory_order_release);
        session.track (t).hardwareInsert.routing.publish (
            std::make_unique<HardwareInsertRouting> (savedRouting[i]));
        session.track (t).automationMode.store (savedAutomationMode[i], std::memory_order_relaxed);
    }

    const bool pass = inLanes == 0 && leavingBlocks > 0 && settled
                   && pooled == numBlocks && sendPeak > 1.0e-3f;
    return dusk::text::format (
        "%s Hardware Insert Leaves Off Lanes (%d workers): tracks %d and %d in lanes %d and %d leave "
        "their hardware inserts on one send pair with the pool taking every block; %d of %d blocks "
        "that ran a hardware insert ran in a worker lane (want 0), %d ran it through the crossfade out, "
        "pool ran %d/%d blocks, send peak %.3f%s",
        fmtPassFail (pass).c_str(), workers, pair[0] + 1, pair[1] + 1,
        dspLaneOf (pair[0], lanes), dspLaneOf (pair[1], lanes), inLanes, hardwareBlocks,
        leavingBlocks, pooled, numBlocks, (double) sendPeak, settled ? "" : ", an insert never left");
}

std::string AudioPipelineSelfTest::testMidiPlayAlongMonitor()
{
    // Regression guard: an armed, input-monitored MIDI track must sound the
    // live controller in ALL transport states - Stopped, Playing, and Stopped
    // again. Guards against the playback branch dropping live input - the
    // disk-playback routing branch must merge live input on top of scheduled
    // notes so play-along sounds while the transport rolls.
    //
    // Observable: session.track(0).midiActivity, set true whenever a block
    // routes any event into the track's per-track MIDI buffer (the buffer the
    // instrument would receive). No instrument needed - the routing decision
    // is what regressed, and midiActivity is its direct proxy.
    prepareCleanState();

    const int vkbIdx = engine.getVirtualKeyboardInputIndex();

    // Snapshot the MIDI atoms the outer runAll save/restore doesn't cover.
    auto& t0 = session.track (0);
    const int   savedMidiIdx = t0.midiInputIndex.load (std::memory_order_relaxed);
    const int   savedMidiCh  = t0.midiChannel.load (std::memory_order_relaxed);
    const bool  savedActivity = t0.midiActivity.load (std::memory_order_relaxed);

    if (vkbIdx < 0)
    {
        return std::string ("[PASS] MIDI play-along monitor: SKIPPED "
                            "(no virtual-keyboard input available headlessly)");
    }

    const double sr = 48000.0;
    const int    bs = 256;
    const int    numIn = 2, numOut = 2;

    engine.prepareForSelfTest (sr, bs);

    // Track 0: armed, input-monitored MIDI track listening to the virtual
    // keyboard (the synthetic input this test injects into), omni channel.
    t0.mode.store           ((int) Track::Mode::Midi, std::memory_order_relaxed);
    t0.inputMonitor.store   (true, std::memory_order_relaxed);
    t0.recordArmed.store    (true, std::memory_order_relaxed);
    t0.midiInputIndex.store (vkbIdx, std::memory_order_relaxed);
    t0.midiChannel.store    (0, std::memory_order_relaxed);
    // Other tracks non-MIDI so only track 0 can raise midiActivity.
    for (int t = 1; t < Session::kNumTracks; ++t)
        session.track (t).mode.store ((int) Track::Mode::Mono, std::memory_order_relaxed);
    session.recomputeRtCounters();

    std::vector<std::vector<float>> inb ((size_t) numIn, std::vector<float> ((size_t) bs, 0.0f));
    std::vector<const float*> inp ((size_t) numIn, nullptr);
    for (int c = 0; c < numIn; ++c) inp[(size_t) c] = inb[(size_t) c].data();
    std::vector<std::vector<float>> outb ((size_t) numOut, std::vector<float> ((size_t) bs, 0.0f));
    std::vector<float*> outp ((size_t) numOut, nullptr);
    for (int c = 0; c < numOut; ++c) outp[(size_t) c] = outb[(size_t) c].data();
    duskstudio::device::CallbackContext ctx {};

    auto runBlock = [&] ()
    {
        for (auto& o : outb) std::fill (o.begin(), o.end(), 0.0f);
        engine.audioDeviceIOCallback (inp.data(), numIn, outp.data(),
                                                  numOut, bs, ctx);
    };

    // Probe one transport state. Seek to 0 first so every probe measures at a
    // deterministic playhead (guards against future seeded content latching
    // activity off disk events), then run a few settle blocks so the stop/seek
    // hanging-note flush clears and the playhead reaches a contiguous steady
    // state (a flush block raises midiActivity on its own and would mask the
    // real signal). Reset the latch and run ONE empty block: it must STILL read
    // false, proving the flush is inert before the live note is injected - so
    // the measured latch reflects the injected note, not lingering flush
    // inertia. Then inject a fresh note (consumed in a single block) and read.
    bool flushInert = true;
    auto probe = [&] (Transport::State st) -> bool
    {
        engine.getTransport().setPlayhead (0);
        engine.getTransport().setState (st);
        for (int i = 0; i < 4; ++i)
            runBlock();

        t0.midiActivity.store (false, std::memory_order_relaxed);
        runBlock();   // no injection - the flush must have gone quiet by now
        if (t0.midiActivity.load (std::memory_order_relaxed))
            flushInert = false;

        dusk::MidiBuffer m;
        addMidi3 (m, 0x90, 60, 100, 0);
        engine.stageTestMidiInjection (vkbIdx, std::move (m));
        t0.midiActivity.store (false, std::memory_order_relaxed);
        runBlock();
        return t0.midiActivity.load (std::memory_order_relaxed);
    };

    const bool stoppedBefore = probe (Transport::State::Stopped);
    const bool playing       = probe (Transport::State::Playing);
    const bool stoppedAfter  = probe (Transport::State::Stopped);

    // Restore the atoms outside SavedState's scope; the outer runAll restore
    // handles mode / IN / arm for every track.
    engine.getTransport().setState (Transport::State::Stopped);
    t0.midiInputIndex.store (savedMidiIdx, std::memory_order_relaxed);
    t0.midiChannel.store    (savedMidiCh,  std::memory_order_relaxed);
    t0.midiActivity.store   (savedActivity, std::memory_order_relaxed);

    const bool pass = stoppedBefore && playing && stoppedAfter && flushInert;
    return dusk::text::format (
        "%s MIDI play-along monitor (armed + IN MIDI track, live note each state)\n"
        "      stopped=%s  playing=%s  stopped-again=%s  flush-inert=%s %s",
        fmtPassFail (pass).c_str(),
        stoppedBefore ? "sound" : "SILENT",
        playing       ? "sound" : "SILENT",
        stoppedAfter  ? "sound" : "SILENT",
        flushInert    ? "yes"   : "NO",
        pass ? "" : "<-- live MIDI dropped (play-along must sound while rolling)");
}

std::string AudioPipelineSelfTest::testAudioPlayAlongSends()
{
    // Regression guard for the audio twin of the MIDI play-along fix: an
    // input-monitored (IN) audio track must feed its aux sends in every
    // transport state. Playing forces the disk-playback source branch; the
    // live-audio overlay merges the input on top of the disk take so the strip,
    // and its sends, process both while rolling.
    //
    // Observable: aux lane 0's post meter. The lane is left empty (no plugin),
    // so it dry-passes whatever the strip sends into it; a silent send makes
    // the lane's input-silent skip engage and pin the meter at -100 dBFS, while
    // any real send drives it well above the floor.
    prepareCleanState();

    const double sr = 48000.0;
    const int    bs = 256;
    const int    numIn = 2, numOut = 2;

    engine.prepareForSelfTest (sr, bs);

    auto& t0 = session.track (0);
    auto& ts0 = t0.strip;
    auto& aux0 = session.auxLane (0).params;

    // Snapshot the atoms the outer runAll restore doesn't cover. Aux 0's return
    // level / mute / automation mode all steer meterPostL, so normalise them to
    // a known empty-lane-at-unity state for the probe and restore afterwards.
    const float savedSend    = ts0.auxSendDb[0].load (std::memory_order_relaxed);
    const bool  savedAuxMute = aux0.mute.load (std::memory_order_relaxed);
    const float savedAuxRet  = aux0.returnLevelDb.load (std::memory_order_relaxed);
    const int   savedAuxMode = aux0.automationMode.load (std::memory_order_relaxed);
    const int   savedTrkMode = t0.automationMode.load (std::memory_order_relaxed);

    // The dry-pass assumption above only holds with aux 0's insert slots empty;
    // a plugin / hardware insert left by the loaded session would reshape the
    // send and mask a dropped monitor path. Snapshot each slot's mode, force it
    // empty for the probe, restore afterward.
    auto& auxStrip0 = engine.getAuxLaneStrip (0);
    std::array<int, AuxLaneStrip::kMaxPlugins> savedInsertMode {};
    for (int s = 0; s < AuxLaneStrip::kMaxPlugins; ++s)
    {
        savedInsertMode[(size_t) s] = auxStrip0.insertMode[(size_t) s].load (std::memory_order_acquire);
        auxStrip0.insertMode[(size_t) s].store (AuxLaneStrip::kInsertEmpty, std::memory_order_release);
    }

    // Track 0's own channel-strip insert sits upstream of the aux send (it runs
    // pre-EQ), so a plugin / hardware insert left by the loaded session would
    // reshape the monitored signal before it reaches the send and mask a dropped
    // path just as an aux insert would. prepareCleanState resets the strip's
    // params but not its DSP insert slot - neutralise it here, restore after.
    auto& chStrip0 = engine.getChannelStrip (0);
    const int savedTrkInsertMode = chStrip0.insertMode.load (std::memory_order_acquire);
    chStrip0.insertMode.store (ChannelStrip::kInsertEmpty, std::memory_order_release);

    // Track 0: mono, input-monitored, listening to input channel 0, sending to
    // aux lane 0 at unity. Other tracks muted so only track 0 can drive aux 0.
    t0.mode.store         ((int) Track::Mode::Mono, std::memory_order_relaxed);
    t0.inputSource.store  (0, std::memory_order_relaxed);
    t0.inputMonitor.store (true, std::memory_order_relaxed);
    t0.recordArmed.store  (false, std::memory_order_relaxed);
    // Off so Read/Touch automation on the loaded session's track 0 can't
    // override the manual fader / mute / send set below.
    t0.automationMode.store ((int) AutomationMode::Off, std::memory_order_relaxed);
    ts0.mute.store        (false, std::memory_order_relaxed);
    ts0.faderDb.store     (0.0f, std::memory_order_relaxed);
    ts0.auxSendDb[0].store (0.0f, std::memory_order_relaxed);
    aux0.mute.store           (false, std::memory_order_relaxed);
    aux0.returnLevelDb.store  (0.0f,  std::memory_order_relaxed);   // unity return
    aux0.automationMode.store (0,     std::memory_order_relaxed);   // Off: honour the manual return/mute above
    // Snapshot + neutralise each other track's automation mode. Read/Touch mute
    // automation on the loaded session would otherwise un-mute the track at the
    // current playhead during the Playing probe and let it drive aux 0, defeating
    // the isolation. Restored below (SavedState doesn't round-trip automationMode).
    std::array<int, Session::kNumTracks> savedOtherTrkMode {};
    for (int t = 1; t < Session::kNumTracks; ++t)
    {
        auto& tt = session.track (t);
        savedOtherTrkMode[(size_t) t] = tt.automationMode.load (std::memory_order_relaxed);
        tt.inputMonitor.store (false, std::memory_order_relaxed);
        tt.strip.mute.store (true, std::memory_order_relaxed);
        tt.automationMode.store ((int) AutomationMode::Off, std::memory_order_relaxed);
    }
    session.recomputeRtCounters();

    std::vector<std::vector<float>> inb ((size_t) numIn, std::vector<float> ((size_t) bs, 0.0f));
    std::vector<const float*> inp ((size_t) numIn, nullptr);
    for (int c = 0; c < numIn; ++c) inp[(size_t) c] = inb[(size_t) c].data();
    std::vector<std::vector<float>> outb ((size_t) numOut, std::vector<float> ((size_t) bs, 0.0f));
    std::vector<float*> outp ((size_t) numOut, nullptr);
    for (int c = 0; c < numOut; ++c) outp[(size_t) c] = outb[(size_t) c].data();
    duskstudio::device::CallbackContext ctx {};

    const double inc = 2.0 * juce::MathConstants<double>::pi * 1000.0 / sr;
    double phase = 0.0;

    auto probe = [&] (Transport::State st) -> float
    {
        engine.getTransport().setPlayhead (0);
        engine.getTransport().setState (st);
        // A few settle blocks so the send-gain / return smoothers reach the
        // steady state before the meter is read.
        for (int b = 0; b < 8; ++b)
        {
            for (int s = 0; s < bs; ++s)
            {
                inb[0][(size_t) s] = 0.5f * (float) std::sin (phase);
                phase += inc;
            }
            for (auto& o : outb) std::fill (o.begin(), o.end(), 0.0f);
            engine.audioDeviceIOCallback (inp.data(), numIn, outp.data(),
                                                      numOut, bs, ctx);
        }
        return aux0.meterPostL.load (std::memory_order_relaxed);
    };

    // Isolate the monitored-input send path: the meter must reflect the live
    // overlay alone, never a disk take on track 0. Empty track 0's playback
    // source and rebuild the readers via play()'s prep path so streams[0] is
    // null (no disk audio) in both transport states - otherwise a stray disk
    // region would prop the meter up and mask a dropped send while rolling.
    auto savedRegions      = std::move (t0.regions);
    t0.regions.clear();
    const bool savedFrozen = t0.frozen.load (std::memory_order_acquire);
    t0.frozen.store (false, std::memory_order_release);
    engine.getPlaybackEngine().preparePlayback();

    const float stoppedDb = probe (Transport::State::Stopped);
    const float playingDb  = probe (Transport::State::Playing);

    // Restore.
    engine.getTransport().setState (Transport::State::Stopped);
    engine.getPlaybackEngine().stopPlayback();   // tear down the probe's temp readers
    t0.frozen.store (savedFrozen, std::memory_order_release);
    t0.regions = std::move (savedRegions);
    engine.getPlaybackEngine().preparePlayback(); // rebuild track 0 from its restored regions
    ts0.auxSendDb[0].store (savedSend, std::memory_order_relaxed);
    aux0.mute.store           (savedAuxMute, std::memory_order_relaxed);
    aux0.returnLevelDb.store  (savedAuxRet,  std::memory_order_relaxed);
    aux0.automationMode.store (savedAuxMode, std::memory_order_relaxed);
    t0.automationMode.store   (savedTrkMode, std::memory_order_relaxed);
    for (int t = 1; t < Session::kNumTracks; ++t)
        session.track (t).automationMode.store (savedOtherTrkMode[(size_t) t], std::memory_order_relaxed);
    for (int s = 0; s < AuxLaneStrip::kMaxPlugins; ++s)
        auxStrip0.insertMode[(size_t) s].store (savedInsertMode[(size_t) s], std::memory_order_release);
    chStrip0.insertMode.store (savedTrkInsertMode, std::memory_order_release);

    constexpr float kFloorDb = -60.0f;
    const bool stoppedOK = stoppedDb > kFloorDb;
    const bool playingOK = playingDb  > kFloorDb;
    const bool pass = stoppedOK && playingOK;
    return dusk::text::format (
        "%s Audio play-along sends (IN audio track feeds aux 0 each state)\n"
        "      stopped=%.1f dB  playing=%.1f dB  (floor %.0f dB) %s",
        fmtPassFail (pass).c_str(),
        (double) stoppedDb, (double) playingDb, (double) kFloorDb,
        pass ? "" : "<-- monitored send dropped (must feed aux while rolling)");
}

std::string AudioPipelineSelfTest::testLoopRecordTakeStacking()
{
    constexpr double sr = 48000.0;
    constexpr int blockSize = 180;
    constexpr int numInputs = 2;
    constexpr int numOutputs = 2;

    const int vkbIdx = engine.getVirtualKeyboardInputIndex();
    if (vkbIdx < 0)
        return "[FAIL] Loop-record take stacking: no virtual-keyboard input available";

    prepareCleanState();
    engine.prepareForSelfTest (sr, blockSize);

    auto& audioTrack = session.track (0);
    auto& midiTrack  = session.track (1);
    const auto savedDir = session.getSessionDirectory();
    const auto savedAudioRegions = audioTrack.regions;
    const auto savedAudioTakes = audioTrack.takes;
    const auto savedMidiRegions = midiTrack.midiRegions.current();
    const int savedMidiInput = midiTrack.midiInputIndex.load (std::memory_order_relaxed);
    const int savedMidiChannel = midiTrack.midiChannel.load (std::memory_order_relaxed);
    const bool savedCountIn = session.countInEnabled.load (std::memory_order_relaxed);
    const float savedBpm = session.tempoBpm.load (std::memory_order_relaxed);
    const int savedBeatsPerBar = session.beatsPerBar.load (std::memory_order_relaxed);
    auto& transport = engine.getTransport();
    const auto savedTransportState = transport.getState();
    const auto savedPlayhead = transport.getPlayhead();
    const bool savedLoopEnabled = transport.isLoopEnabled();
    const auto savedLoopStart = transport.getLoopStart();
    const auto savedLoopEnd = transport.getLoopEnd();
    const bool savedPunchEnabled = transport.isPunchEnabled();
    const auto savedPunchIn = transport.getPunchIn();
    const auto savedPunchOut = transport.getPunchOut();
    const auto savedLastRecordPoint = session.lastRecordPointSamples.load (
        std::memory_order_relaxed);

    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto testDirPath = dusk::fs::tempDir()
                           / ("dusk-loop-record-selftest-" + std::to_string (nonce));
    std::error_code fsError;
    const bool madeDir = std::filesystem::create_directory (testDirPath, fsError);
    const decltype (savedDir) testDir (testDirPath.u8string());

    bool alignedStart = false;
    bool wrappedPlayhead = false;
    bool audioMetadata = false;
    bool audioPayload = false;
    bool midiMetadata = false;
    bool midiPayload = false;
    bool noSyntheticCcs = false;
    bool recorderInactive = false;
    bool midiRecoveryWritten = false;
    std::int64_t wavFrames = 0;

    if (madeDir)
    {
        session.setSessionDirectory (testDir);
        audioTrack.regions.clear();
        audioTrack.takes.clear();
        midiTrack.midiRegions.publish (std::make_unique<std::vector<MidiRegion>>());

        audioTrack.mode.store ((int) Track::Mode::Mono, std::memory_order_relaxed);
        audioTrack.inputSource.store (-2, std::memory_order_relaxed); // follow track -> input 0
        audioTrack.inputMonitor.store (false, std::memory_order_relaxed);
        audioTrack.recordArmed.store (true, std::memory_order_relaxed);
        audioTrack.strip.mute.store (true, std::memory_order_relaxed);

        midiTrack.mode.store ((int) Track::Mode::Midi, std::memory_order_relaxed);
        midiTrack.midiInputIndex.store (vkbIdx, std::memory_order_relaxed);
        midiTrack.midiChannel.store (0, std::memory_order_relaxed);
        midiTrack.inputMonitor.store (false, std::memory_order_relaxed);
        midiTrack.recordArmed.store (true, std::memory_order_relaxed);
        midiTrack.strip.mute.store (true, std::memory_order_relaxed);
        session.recomputeRtCounters();

        // Record is pressed inside the loop. The gesture aligns to the
        // effective loop/punch start, then the one-bar count-in rolls back by
        // exactly 48 samples.
        session.countInEnabled.store (true, std::memory_order_relaxed);
        session.tempoBpm.store (60000.0f, std::memory_order_relaxed);
        session.beatsPerBar.store (1, std::memory_order_relaxed);
        transport.setLoopRange (1000, 1128);
        transport.setLoopEnabled (true);
        transport.setPunchRange (1002, 1127);
        transport.setPunchEnabled (true);
        transport.setPlayhead (1040);

        std::array<std::array<float, blockSize>, numInputs> firstInputs {};
        std::array<std::array<float, blockSize>, numInputs> secondInputs {};
        for (int s = 0; s < blockSize; ++s)
        {
            firstInputs[0][(size_t) s] = (float) (s + 1) * 0.001f;
            secondInputs[0][(size_t) s] = (float) (s + 201) * 0.001f;
        }
        std::array<const float*, numInputs> inputPtrs {
            firstInputs[0].data(), firstInputs[1].data()
        };
        std::array<std::array<float, blockSize>, numOutputs> outputs {};
        std::array<float*, numOutputs> outputPtrs {
            outputs[0].data(), outputs[1].data()
        };

        dusk::MidiBuffer originalCallback;
        addMidi3 (originalCallback, 0x90, 40, 100, 0);
        addMidi3 (originalCallback, 0x80, 40,   0, 1);
        addMidi3 (originalCallback, 0x90, 60, 100, 48);
        addMidi3 (originalCallback, 0x80, 60,   0, 52);
        addMidi3 (originalCallback, 0x90, 67, 100, 173);
        addMidi3 (originalCallback, 0x80, 67,   0, 174);
        addMidi3 (originalCallback, 0x90, 64, 100, 176);
        addMidi3 (originalCallback, 0x80, 64,   0, 179);

        engine.record();
        alignedStart = session.lastRecordPointSamples.load (
                           std::memory_order_relaxed) == 1002
                    && transport.getPlayhead() == 954;
        engine.stageTestMidiInjection (vkbIdx, std::move (originalCallback));
        duskstudio::device::CallbackContext ctx {};
        engine.audioDeviceIOCallback (inputPtrs.data(), numInputs,
                                      outputPtrs.data(), numOutputs,
                                      blockSize, ctx);
        const bool firstWrap = transport.getPlayhead() == 1006;

        inputPtrs = { secondInputs[0].data(), secondInputs[1].data() };
        engine.audioDeviceIOCallback (inputPtrs.data(), numInputs,
                                      outputPtrs.data(), numOutputs,
                                      blockSize, ctx);
        wrappedPlayhead = firstWrap && transport.getPlayhead() == 1058;

        // Avoid adding the probe to the user's undo history.
        transport.setState (Transport::State::Stopped);
        engine.getRecordManager().stopRecording (transport.getPlayhead());
        recorderInactive = ! engine.getRecordManager().isActive();
        engine.getPlaybackEngine().stopPlayback();

        const auto& takes = audioTrack.takes;
        if (audioTrack.regions.size() == 1 && takes.size() == 3)
        {
            const auto& current = audioTrack.regions.front();
            const auto passIs = [] (const AudioTake& take, std::int64_t offset,
                                    std::int64_t length, int ordinal, bool partial)
            {
                return take.timelineStart == 1002 && take.sourceOffset == offset
                    && take.lengthInSamples == length
                    && take.provenance.loopPassOrdinal == ordinal
                    && take.provenance.partialPass == partial;
            };
            audioMetadata = current.timelineStart == 1002
                         && current.sourceOffset == 250
                         && current.lengthInSamples == 56
                         && current.provenance.loopPassOrdinal == 3
                         && current.provenance.partialPass
                         && current.takeId == takes[2].id
                         && passIs (takes[0], 0, 125, 1, false)
                         && passIs (takes[1], 125, 125, 2, false)
                         && passIs (takes[2], 250, 56, 3, true)
                         && takes[0].file == current.file && takes[1].file == current.file;

            auto reader = dusk::audio::FileReader::open (
                std::filesystem::u8path (current.file.getFullPathName().toStdString()));
            if (reader != nullptr)
            {
                wavFrames = reader->info().numFrames;
                std::array<float, 306> samples {};
                float* channels[1] = { samples.data() };
                if (reader->read (channels, 1, 0, (std::int64_t) samples.size())
                    == (std::int64_t) samples.size())
                {
                    std::vector<float> expected;
                    expected.reserve (samples.size());
                    expected.insert (expected.end(), firstInputs[0].begin() + 48,
                                     firstInputs[0].begin() + 173);
                    expected.insert (expected.end(), firstInputs[0].begin() + 176,
                                     firstInputs[0].end());
                    expected.insert (expected.end(), secondInputs[0].begin(),
                                     secondInputs[0].begin() + 121);
                    expected.insert (expected.end(), secondInputs[0].begin() + 124,
                                     secondInputs[0].end());
                    audioPayload = wavFrames == (std::int64_t) expected.size()
                                && expected.size() == samples.size();
                    for (size_t i = 0; i < expected.size() && audioPayload; ++i)
                        audioPayload = std::abs (samples[i] - expected[i]) < 1.0e-4f;
                }
            }
        }

        const auto& midiRegions = midiTrack.midiRegions.current();
        if (midiRegions.size() == 1)
        {
            const auto& current = midiRegions.front();
            midiMetadata = current.timelineStart == 1002
                        && current.lengthInSamples == 125
                        && current.provenance.loopPassOrdinal == 2
                        && ! current.provenance.partialPass
                        && current.previousTakes.size() == 1
                        && current.previousTakes[0].provenance.loopPassOrdinal == 1
                        && ! current.previousTakes[0].provenance.partialPass;
            midiPayload = current.notes.size() == 1
                       && current.notes[0].noteNumber == 64
                       && current.previousTakes[0].notes.size() == 1
                       && current.previousTakes[0].notes[0].noteNumber == 60;
            noSyntheticCcs = current.ccs.empty()
                          && current.previousTakes[0].ccs.empty();
        }

        const bool recoveryDrained = engine.flushMidiRecoveryFiles (testDirPath);
        std::error_code takeError;
        const auto takeDir = testDirPath / "midi" / "takes";
        int midiTakeFiles = 0;
        for (std::filesystem::directory_iterator it (takeDir, takeError), end;
             ! takeError && it != end; it.increment (takeError))
            if (it->path().extension() == ".mid" && it->file_size (takeError) > 0 && ! takeError)
                ++midiTakeFiles;
        midiRecoveryWritten = recoveryDrained && ! takeError && midiTakeFiles >= 2;
    }

    // Restore the state not covered by runAll's SavedState before the backend
    // probes reattach the real device. The outer restore handles the per-track
    // mode/arm/monitor/mute atoms changed above.
    transport.setState (savedTransportState);
    transport.setPlayhead (savedPlayhead);
    transport.setLoopRange (savedLoopStart, savedLoopEnd);
    transport.setLoopEnabled (savedLoopEnabled);
    transport.setPunchRange (savedPunchIn, savedPunchOut);
    transport.setPunchEnabled (savedPunchEnabled);
    session.countInEnabled.store (savedCountIn, std::memory_order_relaxed);
    session.tempoBpm.store (savedBpm, std::memory_order_relaxed);
    session.beatsPerBar.store (savedBeatsPerBar, std::memory_order_relaxed);
    session.lastRecordPointSamples.store (savedLastRecordPoint,
                                          std::memory_order_relaxed);
    midiTrack.midiInputIndex.store (savedMidiInput, std::memory_order_relaxed);
    midiTrack.midiChannel.store (savedMidiChannel, std::memory_order_relaxed);
    audioTrack.regions = savedAudioRegions;
    audioTrack.takes = savedAudioTakes;
    midiTrack.midiRegions.publish (
        std::make_unique<std::vector<MidiRegion>> (savedMidiRegions));
    session.setSessionDirectory (savedDir);
    engine.getPlaybackEngine().preparePlayback();
    if (madeDir) std::filesystem::remove_all (testDirPath, fsError);

    const bool pass = madeDir && alignedStart && wrappedPlayhead && audioMetadata
                   && audioPayload && midiMetadata && midiPayload
                   && noSyntheticCcs && recorderInactive && midiRecoveryWritten && ! fsError;
    return dusk::text::format (
        "%s Loop-record take stacking (aligned start, two callbacks, punch + seam)\n"
        "      start=%s  playhead=%s  audio-meta=%s  wav=%lldf/%s  "
        "midi-meta=%s  midi=%s  raw-only=%s  inactive=%s  recovery=%s  cleanup=%s %s",
        fmtPassFail (pass).c_str(),
        alignedStart ? "1002" : "WRONG",
        wrappedPlayhead ? "1058" : "WRONG",
        audioMetadata ? "ok" : "FAIL",
        (long long) wavFrames, audioPayload ? "ok" : "FAIL",
        midiMetadata ? "ok" : "FAIL",
        midiPayload ? "60->64" : "FAIL",
        noSyntheticCcs ? "yes" : "NO",
        recorderInactive ? "yes" : "NO",
        midiRecoveryWritten ? "ok" : "FAIL",
        fsError ? "FAIL" : "ok",
        pass ? "" : "<-- loop capture orchestration regressed");
}

std::string AudioPipelineSelfTest::runAll()
{
    if (! engine.getTransport().isStopped() || engine.getRecordManager().isActive())
        return "[FAIL] Audio pipeline self-test refused: stop recording and transport first";

    std::vector<std::string> report;
    report.push_back ("=== Dusk Studio Audio Pipeline Self-Test ===");
    report.push_back ("Time: " + juce::Time::getCurrentTime().toString (true, true).toStdString());
    {
        const auto setup = deviceManager.getSetup();
        auto* typeObj = deviceManager.getCurrentDeviceType();
        const std::string backend = typeObj != nullptr ? typeObj->getTypeName() : std::string();
        report.push_back (dusk::text::format (
            "Active backend: %s, %s out, %s in, %.0f Hz, %d-sample buffer",
            backend.c_str(),
            setup.outputDeviceName.c_str(),
            setup.inputDeviceName.c_str(),
            setup.sampleRate,
            setup.bufferSize));
    }
    report.push_back ("");

    // Save state, detach engine.
    const auto savedSession = saveState();
    engine.detachAudioCallback();

    report.push_back ("--- Synthetic Engine Pipeline Tests (no hardware) ---");
    report.push_back (testPassThroughUnity());
    report.push_back (testMuteSilences());
    report.push_back (testMasterFaderMinusSix());
    report.push_back (testMasterCompNoNoiseFloor());
    report.push_back (testBusSoloMutesDirect());
    report.push_back (testChannelRoutingTwoOut());
    report.push_back (testChannelRoutingFourOut());
    report.push_back (testMasterTapeAddsGain());
    report.push_back (testCompEachMode());
    report.push_back (testCompHeavyGR());
    report.push_back (testCompPerTrack());
    report.push_back (testParallelMatchesSerial());
    report.push_back (testPoolDispatchRule());
    report.push_back (testHardwareInsertLeavesOffLanes());
    report.push_back (testMidiPlayAlongMonitor());
    report.push_back (testAudioPlayAlongSends());
    report.push_back (testLoopRecordTakeStacking());
    report.push_back (testCloneTrackNativeInsert());
    report.push_back ("");

   #if defined(__linux__)
    // Pure-logic self-test for the Dusk Studio-owned ALSA backend. Covers the
    // converter math, channel-mask routing, hw:CARD,DEV parsing, and the
    // periods-knob clamping. Real-device opens of the backend are
    // exercised by the backend cycle below.
    report.push_back (AlsaAudioIODevice::runSelfTest());
    report.push_back ("");
   #endif

   #if defined(DUSKSTUDIO_HAS_PIPEWIRE)
    // Pure-logic self-test for the native PipeWire backend: active-channel
    // counting (drives port creation) and node.latency string formatting. No
    // live graph needed; a real-device open is exercised by the backend cycle.
    report.push_back (PipeWireAudioIODevice::runSelfTest());
    report.push_back ("");
   #endif

    // Re-attach the engine BEFORE the backend cycle. Without an audio callback
    // registered, every setCurrentDeviceType / setSetup below
    // opens the hardware PCM and the device thread streams whatever's in the
    // kernel/driver buffer (uninitialised memory, stale samples, PipeWire-graph
    // residue) - the "test button distortion" speakers hear on each transition.
    // With the engine attached the audio thread writes a silent master mix, so
    // transitions are clean - BUT a restored armed/monitored track would route
    // live input straight to the speakers while each device is open. So probe
    // with monitoring forced OFF on every track, then restore the user's real
    // session once the cycle (which opens real devices) is done.
    for (int t = 0; t < Session::kNumTracks; ++t)
    {
        session.track (t).inputMonitor.store (false, std::memory_order_relaxed);
        session.track (t).recordArmed.store  (false, std::memory_order_relaxed);
        // Clearing monitor/arm stops LIVE input, but a self-generating plugin
        // (drone synth, noise box) on an unmuted track would still reach the
        // speakers while real devices are open. Hard-mute + clear solo for
        // unconditional silence (same enforcement prepareCleanState uses for the
        // synthetic tests). restoreState(savedSession) below reverts both.
        session.track (t).strip.mute.store (true,  std::memory_order_relaxed);
        session.track (t).strip.solo.store (false, std::memory_order_relaxed);
    }
    // Bus solos too: a soloed bus gates the master mix via the SIP solo logic,
    // so leave none set while probing.
    for (int b = 0; b < Session::kNumBuses; ++b)
        session.bus (b).strip.solo.store (false, std::memory_order_relaxed);
    // Aux returns too: a self-generating plugin or a decaying reverb/delay tail
    // on an unmuted aux lane sums into the master while real devices are open.
    // SavedState doesn't capture aux, so snapshot + restore the mute here.
    std::array<bool, Session::kNumAuxLanes> savedAuxMute {};
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
    {
        savedAuxMute[(size_t) a] = session.auxLane (a).params.mute.load (std::memory_order_relaxed);
        session.auxLane (a).params.mute.store (true, std::memory_order_relaxed);
    }
    session.recomputeRtCounters();
    // The synthetic tests force the engine serial (setWorkerCountForTest(0));
    // restore the live configured worker pool before re-attaching.
    engine.applyDesiredWorkers();
    engine.reattachAudioCallback();

    report.push_back (testBackendsOpenCleanly());
    report.push_back ("");
   #if defined(__linux__)
    // Selects the ALSA device type by name and reopens real hw: PCMs. There is
    // no such type on macOS / Windows, so the probe would churn the user's
    // device for a report it cannot produce.
    report.push_back (probeUMC1820AlsaFormat());
   #endif

    // Probe done (devices opened/closed) - reinstate the user's real session.
    restoreState (savedSession);
    for (int a = 0; a < Session::kNumAuxLanes; ++a)
        session.auxLane (a).params.mute.store (savedAuxMute[(size_t) a], std::memory_order_relaxed);

    report.push_back ("");
    report.push_back ("=== End of Self-Test ===");
    return dusk::text::joinIntoString (report, "\n");
}

std::string AudioPipelineSelfTest::runPerfBenchmark (const std::string& label,
                                                      double sampleRate, int blockSize,
                                                      int numActiveTracks,
                                                      bool eqEnabled, bool compEnabled,
                                                      bool tapeOn, int oversamplingFactor,
                                                      int numWarmupBlocks, int numMeasureBlocks,
                                                      int workerCount, bool everyBlockToPool,
                                                      int firstActiveTrack,
                                                      bool instrumentTracks,
                                                      bool keyedPairs)
{
    // Configure session for the requested load. prepareCleanState mutes
    // tracks 1..15 - un-mute the requested count and force a non-trivial
    // signal flow (un-bypassed comp / EQ where requested).
    prepareCleanState();
    if (firstActiveTrack > 0)
    {
        session.track (0).strip.mute.store (true, std::memory_order_relaxed);
        session.track (0).inputMonitor.store (false, std::memory_order_relaxed);
    }

    // Global ox factor is consumed at engine.prepareForSelfTest time below,
    // so set it here before the prepare call.
    const int oxClamped = (oversamplingFactor == 2 || oversamplingFactor == 4) ? oversamplingFactor : 1;
    session.oversamplingFactor.store (oxClamped, std::memory_order_relaxed);

    std::array<bool, Session::kNumTracks> previousEq {};
    for (int t = firstActiveTrack; t < firstActiveTrack + numActiveTracks; ++t)
    {
        auto& s = session.track (t).strip;
        s.mute.store        (false, std::memory_order_relaxed);
        s.faderDb.store     (-6.0f, std::memory_order_relaxed);
        s.pan.store         (0.0f,  std::memory_order_relaxed);
        s.compEnabled.store (compEnabled, std::memory_order_relaxed);
        s.hpfEnabled.store  (eqEnabled,   std::memory_order_relaxed);
        // Slightly off-flat EQ so the BritishEQProcessor coefficients are
        // not all unity (which the impl might short-circuit).
        s.lfGainDb.store    (eqEnabled ? 1.5f  : 0.0f, std::memory_order_relaxed);
        s.lmGainDb.store    (eqEnabled ? -1.0f : 0.0f, std::memory_order_relaxed);
        s.hmGainDb.store    (eqEnabled ? 1.0f  : 0.0f, std::memory_order_relaxed);
        s.hfGainDb.store    (eqEnabled ? 2.0f  : 0.0f, std::memory_order_relaxed);
        session.track (t).inputMonitor.store (true, std::memory_order_relaxed);
        if (instrumentTracks)
        {
            previousEq[(size_t) t] = s.eqEnabled.exchange (eqEnabled, std::memory_order_relaxed);
            session.track (t).mode.store ((int) Track::Mode::Midi, std::memory_order_relaxed);
        }
    }
    if (instrumentTracks)
        session.recomputeRtCounters();
    // Every second active track's compressor keyed from the track before it.
    if (keyedPairs)
        for (int t = firstActiveTrack + 1; t < firstActiveTrack + numActiveTracks; t += 2)
            session.setTrackKeySource (t, t - 1);
    session.master().tapeEnabled.store (tapeOn, std::memory_order_relaxed);
    // tapeHQ is legacy - global oversampling factor is now the source of truth.
    session.master().tapeHQ.store      (false, std::memory_order_relaxed);

    engine.prepareForSelfTest (sampleRate, blockSize);

    // prepareForSelfTest reconciled the pool to env/desiredWorkers; override it
    // so the caller can benchmark a specific worker count. <0 = leave as-is.
    if (workerCount >= 0)
        engine.setWorkerCountForTest (workerCount);
    engine.setPoolDispatchForcedForTest (everyBlockToPool);

    // The built-in synth on every active track, with no note played: what a
    // session of instrument tracks costs while nothing sounds.
    const auto unloadInstruments = [this, instrumentTracks, firstActiveTrack, numActiveTracks, &previousEq]
    {
        if (! instrumentTracks) return;
        for (int t = firstActiveTrack; t < firstActiveTrack + numActiveTracks; ++t)
        {
            engine.getStrip (t).unloadBuiltin();
            session.track (t).strip.eqEnabled.store (previousEq[(size_t) t], std::memory_order_relaxed);
            session.track (t).mode.store ((int) Track::Mode::Mono, std::memory_order_relaxed);
        }
        session.recomputeRtCounters();
    };
    if (instrumentTracks)
        for (int t = firstActiveTrack; t < firstActiveTrack + numActiveTracks; ++t)
        {
            std::string error;
            if (! engine.getStrip (t).loadBuiltin ("dusk.builtin.synth", error))
            {
                unloadInstruments();
                return label + ": (the built-in synth did not load: " + error + ")";
            }
        }

    // Per-input synthetic sine. Different freq per channel so each EQ band
    // sees real energy and the comp's detector isn't running on identical
    // signal across channels.
    constexpr int kInChannels  = 16;
    constexpr int kOutChannels = 2;
    std::vector<std::vector<float>> inputs ((size_t) kInChannels,
                                              std::vector<float> ((size_t) blockSize, 0.0f));
    std::vector<const float*> inputPtrs ((size_t) kInChannels, nullptr);
    for (int c = 0; c < kInChannels; ++c)
        inputPtrs[(size_t) c] = inputs[(size_t) c].data();

    std::vector<std::vector<float>> outputs ((size_t) kOutChannels,
                                               std::vector<float> ((size_t) blockSize, 0.0f));
    std::vector<float*> outputPtrs ((size_t) kOutChannels, nullptr);
    for (int c = 0; c < kOutChannels; ++c)
        outputPtrs[(size_t) c] = outputs[(size_t) c].data();

    duskstudio::device::CallbackContext ctx {};

    std::vector<double> phase ((size_t) kInChannels, 0.0);
    std::vector<double> phaseInc ((size_t) kInChannels, 0.0);
    for (int c = 0; c < kInChannels; ++c)
        phaseInc[(size_t) c] =
            2.0 * juce::MathConstants<double>::pi * (200.0 + 50.0 * c) / sampleRate;
    constexpr float inputAmp = 0.1f;

    const int totalBlocks = numWarmupBlocks + numMeasureBlocks;
    std::vector<double> times;
    times.reserve ((size_t) numMeasureBlocks);
    std::uint64_t pooledAtMeasure = engine.getPoolDispatchCount();

    for (int b = 0; b < totalBlocks; ++b)
    {
        if (b == numWarmupBlocks)
            pooledAtMeasure = engine.getPoolDispatchCount();
        for (int c = 0; c < kInChannels; ++c)
        {
            for (int s = 0; s < blockSize; ++s)
            {
                inputs[(size_t) c][(size_t) s] = inputAmp * (float) std::sin (phase[(size_t) c]);
                phase[(size_t) c] += phaseInc[(size_t) c];
                if (phase[(size_t) c] >= 2.0 * juce::MathConstants<double>::pi)
                    phase[(size_t) c] -= 2.0 * juce::MathConstants<double>::pi;
            }
        }

        const auto t0 = juce::Time::getHighResolutionTicks();
        engine.audioDeviceIOCallback (
            inputPtrs.data(), kInChannels,
            outputPtrs.data(), kOutChannels,
            blockSize, ctx);
        const auto t1 = juce::Time::getHighResolutionTicks();

        if (b >= numWarmupBlocks)
        {
            const double seconds = juce::Time::highResolutionTicksToSeconds (t1 - t0);
            times.push_back (seconds * 1.0e6);  // micros
        }
    }

    const auto pooled = (int) (engine.getPoolDispatchCount() - pooledAtMeasure);
    engine.setPoolDispatchForcedForTest (false);
    unloadInstruments();
    if (times.empty())
        return label + ": (no measurement blocks)";

    std::sort (times.begin(), times.end());
    const double median = times[times.size() / 2];
    const double p95    = times[(size_t) ((double) times.size() * 0.95)];
    const double p99    = times[(size_t) ((double) times.size() * 0.99)];
    const double maxV   = times.back();
    const double minV   = times.front();
    const double budgetUs = 1.0e6 * (double) blockSize / sampleRate;

    int overruns = 0;
    for (auto v : times) if (v > budgetUs) ++overruns;
    const double headroomPctMedian = 100.0 * (1.0 - median / budgetUs);

    PerfRow row;
    row.section = perfSection;
    row.label = dusk::text::trim (label);
    row.sampleRate = sampleRate;
    row.blockSize = blockSize;
    row.medianUs = median;
    row.p95Us = p95;
    row.p99Us = p99;
    row.maxUs = maxV;
    row.minUs = minV;
    row.budgetUs = budgetUs;
    row.overruns = overruns;
    row.blocks = (int) times.size();
    row.pooled = pooled;
    perfRows.push_back (std::move (row));

    return dusk::text::format (
        "%s %s  median=%.1f us  p95=%.1f us  p99=%.1f us  max=%.1f us  min=%.1f us  "
        "(budget=%.1f us, headroom@median=%.1f%%, overruns=%d/%d, pooled=%d/%d)",
        overruns > 0 ? "[OVER]" : "[OK]",
        label.c_str(),
        median, p95, p99, maxV, minV,
        budgetUs, headroomPctMedian,
        overruns, (int) times.size(),
        pooled, (int) times.size());
}

std::string AudioPipelineSelfTest::perfRowsJson() const
{
    auto rows = dusk::json::Json::array();
    for (const auto& r : perfRows)
        rows.push_back ({ { "section", r.section },     { "label", r.label },
                          { "sample_rate", r.sampleRate }, { "block_size", r.blockSize },
                          { "median_us", r.medianUs },  { "p95_us", r.p95Us },
                          { "p99_us", r.p99Us },        { "max_us", r.maxUs },
                          { "min_us", r.minUs },        { "budget_us", r.budgetUs },
                          { "overruns", r.overruns },   { "blocks", r.blocks },
                          { "pooled", r.pooled } });
    return dusk::json::Json { { "suite", "engine-perf" }, { "version", 1 }, { "rows", std::move (rows) } }
        .dump (1) + "\n";
}

std::string AudioPipelineSelfTest::runPerfSuite()
{
    perfRows.clear();
    std::vector<std::string> report;
    const auto beginSection = [&] (const std::string& name)
    {
        report.push_back ("--- " + name + " ---");
        perfSection = dusk::text::trim (name);
    };
    report.push_back ("=== Dusk Studio Engine Perf Benchmark ===");
    report.push_back ("Time: " + juce::Time::getCurrentTime().toString (true, true).toStdString());
    report.push_back ("Measures pure-engine callback wall time across configs.");
    report.push_back ("All callbacks driven directly via audioDeviceIOCallback;");
    report.push_back ("no audio device, no PipeWire, no ALSA - engine DSP only.");
    report.push_back ("");

    const auto saved = saveState();
    engine.detachAudioCallback();

    constexpr int warm = 32;
    constexpr int meas = 512;

    struct Config
    {
        const char* label;
        double sr;
        int    bs;
    };
    const Config configs[] = {
        { "48k/128 ", 48000.0, 128 },
        { "48k/256 ", 48000.0, 256 },
        { "48k/512 ", 48000.0, 512 },
        { "96k/256 ", 96000.0, 256 },
        { "96k/512 ", 96000.0, 512 },
        { "96k/1024", 96000.0, 1024 },
    };

    for (const auto& cfg : configs)
    {
        beginSection (cfg.label);
        report.push_back (runPerfBenchmark ("idle (1 track, EQ off, comp off)            ",
                                       cfg.sr, cfg.bs, 1, false, false, false, /*ox*/ 1,
                                       warm, meas));
        // EQ-only and comp-only on 16ch isolates where the per-channel cost lives.
        report.push_back (runPerfBenchmark ("16ch EQ only  (comp off)                    ",
                                       cfg.sr, cfg.bs, 16, true,  false, false, /*ox*/ 1,
                                       warm, meas));
        report.push_back (runPerfBenchmark ("16ch comp only (EQ off)                     ",
                                       cfg.sr, cfg.bs, 16, false, true,  false, /*ox*/ 1,
                                       warm, meas));
        // ASCII-only labels - these go straight into a TextEditor display
        // and would mojibake without UTF-8 wrapping. "x" reads naturally.
        report.push_back (runPerfBenchmark ("16ch + EQ + comp (full mixer) @1x           ",
                                       cfg.sr, cfg.bs, 16, true,  true,  false, /*ox*/ 1,
                                       warm, meas));
        report.push_back (runPerfBenchmark ("16ch + EQ + comp + tape on    @1x           ",
                                       cfg.sr, cfg.bs, 16, true,  true,  true,  /*ox*/ 1,
                                       warm, meas));
        report.push_back (runPerfBenchmark ("16ch + EQ + comp + tape on    @2x           ",
                                       cfg.sr, cfg.bs, 16, true,  true,  true,  /*ox*/ 2,
                                       warm, meas));
        report.push_back (runPerfBenchmark ("16ch + EQ + comp + tape on    @4x           ",
                                       cfg.sr, cfg.bs, 16, true,  true,  true,  /*ox*/ 4,
                                       warm, meas));
        report.push_back ("");
    }

    beginSection ("Idle instruments (48k/256, EQ bypassed, comp @1x)");
    report.push_back (runPerfBenchmark ("16 instrument tracks, no notes              ",
                                   48000.0, 256, 16, false, true, false, /*ox*/ 1,
                                   warm, meas, /*workers*/ -1, false, 0, /*instruments*/ true));
    report.push_back ("");

    beginSection ("Idle instruments (48k/256, EQ + comp @1x)");
    report.push_back (runPerfBenchmark ("16 instrument tracks, no notes              ",
                                   48000.0, 256, 16, true, true, false, /*ox*/ 1,
                                   warm, meas, /*workers*/ -1, false, 0, /*instruments*/ true));
    report.push_back ("");

    // Multicore scaling: the heavy full-mixer config (the one that actually
    // saturates a core) at serial vs cores-2 workers. The two median figures
    // are the real speedup - e.g. a 4-core Pi 5 with 2 workers should roughly
    // halve the per-block strip-DSP time. Worker count 0 = serial; > 0 fans the
    // 24 strips across the pool.
    const int parW = std::max (0, std::min (juce::SystemStats::getNumCpus() - 2, 15));
    if (parW > 0)
    {
        beginSection ("Multicore scaling (48k/256, 16ch + EQ + comp @1x)");
        report.push_back (runPerfBenchmark ("serial (0 workers)                          ",
                                       48000.0, 256, 16, true, true, false, /*ox*/ 1,
                                       warm, meas, /*workers*/ 0));
        report.push_back (runPerfBenchmark (std::to_string (parW) + " worker"
                                          + (parW == 1 ? "" : "s")
                                          + " (cores-2)" + std::string (22, ' '),
                                       48000.0, 256, 16, true, true, false, /*ox*/ 1,
                                       warm, meas, /*workers*/ parW));
        report.push_back ("  (divide serial median by parallel median for the speedup)");
        report.push_back ("");

        // The full mixer with every second strip's compressor keyed from the
        // strip before it: each pair runs on one lane, the source first, and
        // every strip carries one compressor latency more.
        beginSection ("Sidechain (48k/256, 16ch + EQ + comp @1x)");
        report.push_back (runPerfBenchmark ("8 keyed pairs, serial (0 workers)           ",
                                       48000.0, 256, 16, true, true, false, /*ox*/ 1,
                                       warm, meas, /*workers*/ 0, false, 0, false, /*keyed*/ true));
        report.push_back (runPerfBenchmark ("8 keyed pairs, " + std::to_string (parW) + " worker"
                                          + (parW == 1 ? "" : "s") + std::string (22, ' '),
                                       48000.0, 256, 16, true, true, false, /*ox*/ 1,
                                       warm, meas, /*workers*/ parW, false, 0, false, /*keyed*/ true));
        report.push_back ("");

        // One busy strip keeps a block off the pool; two run on two lanes,
        // with one worker woken. The every-block rows wake every lane, each
        // running its own range of tracks. The two strips are the first two
        // tracks of the first of those ranges that holds two. Before the pool
        // ran one lane per busy strip they shared a lane; the labels still
        // say so, as recorded perf rows are matched by label.
        const auto padded = [] (std::string label)
        {
            label.resize (std::max<size_t> (label.size(), 44), ' ');
            return label;
        };
        const int lanes = parW + 1;
        int pairLane = 0;
        while (pairLane + 1 < lanes
               && AudioEngine::dspLaneFirstTrack (pairLane + 1, lanes)
                      - AudioEngine::dspLaneFirstTrack (pairLane, lanes) < 2)
            ++pairLane;
        const int firstTrack = AudioEngine::dspLaneFirstTrack (pairLane, lanes);
        const std::string pool = std::to_string (parW) + " worker" + (parW == 1 ? "" : "s");
        for (const int bs : { 256, 1024 })
        {
            beginSection ("Multicore with one or two busy strips (48k/" + std::to_string (bs)
                          + ", EQ + comp @1x)");
            for (const int busy : { 1, 2 })
            {
                const std::string strips = busy == 1 ? "1 strip, " : "2 strips in one lane, ";
                report.push_back (runPerfBenchmark (padded (strips + "serial (0 workers)"),
                                                    48000.0, bs, busy, true, true, false, /*ox*/ 1,
                                                    warm, meas, /*workers*/ 0, false, firstTrack));
                report.push_back (runPerfBenchmark (padded (strips + pool),
                                                    48000.0, bs, busy, true, true, false, /*ox*/ 1,
                                                    warm, meas, /*workers*/ parW, false, firstTrack));
                report.push_back (runPerfBenchmark (padded (strips + pool + ", every block pooled"),
                                                    48000.0, bs, busy, true, true, false, /*ox*/ 1,
                                                    warm, meas, /*workers*/ parW, /*every block*/ true, firstTrack));
            }
            report.push_back ("");
        }
        // Leave the engine serial for any later use.
        engine.setWorkerCountForTest (0);
    }
    else
    {
        report.push_back ("--- Multicore scaling: host has < 3 cores; serial only ---");
        report.push_back ("");
    }

    restoreState (saved);
    // The perf sweep forces the engine serial; restore the configured pool.
    engine.applyDesiredWorkers();
    engine.reattachAudioCallback();

    report.push_back ("=== End of Engine Perf Benchmark ===");
    return dusk::text::joinIntoString (report, "\n");
}
} // namespace duskstudio
