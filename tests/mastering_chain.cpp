#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "dsp/MasteringChain.h"
#include "dsp/BrickwallLimiter.h"
#include "engine/builtin/DafPlugin.h"
#include "session/Session.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <string>
#include <vector>

using Catch::Matchers::WithinAbs;
using duskstudio::CompBandField;
using duskstudio::CompParamId;
using duskstudio::compBandParam;

TEST_CASE ("Mastering EQ and limiter bypass preserve stereo at their reported latency",
           "[MasteringChain][BrickwallLimiter][mastering][eq]")
{
    static constexpr int kBlock = 256;
    static constexpr int kBlocks = 20;
    static constexpr double kRate = 44100.0;
    static constexpr double kPi = 3.141592653589793;
    std::vector<float> sourceL (kBlocks * kBlock), sourceR (kBlocks * kBlock);
    for (std::size_t i = 0; i < sourceL.size(); ++i)
    {
        const double t = static_cast<double> (i) / kRate;
        sourceL[i] = static_cast<float> (0.22 * std::sin (2 * kPi * 20000.0 * t));
        sourceR[i] = static_cast<float> (0.3 * std::sin (2 * kPi * 19500.0 * t + 0.6)
                                       + 0.1 * std::sin (2 * kPi * 1000.0 * t));
    }
    auto run = [&] (auto& stage, auto changeDelay)
    {
        auto l = sourceL;
        auto r = sourceR;
        const int initialLatency = stage.getLatencySamples();
        for (int block = 0; block < kBlocks; ++block)
        {
            if (block == 4) stage.setEnabled (false);
            if (block == 12) changeDelay();
            if (block == 17) stage.setEnabled (true);
            const int latency = stage.getLatencySamples();
            if (block < 12) CHECK (latency == initialLatency);
            const auto start = static_cast<std::size_t> (block * kBlock);
            stage.processInPlace (l.data() + start, r.data() + start, kBlock);
            if (block >= 9 && block < 17)
            {
                const auto input = start - static_cast<std::size_t> (latency);
                for (std::size_t i = 0; i < kBlock; ++i)
                {
                    REQUIRE_THAT (l[start + i], WithinAbs (sourceL[input + i], 1.0e-7f));
                    REQUIRE_THAT (r[start + i], WithinAbs (sourceR[input + i], 1.0e-7f));
                }
            }
        }
        CHECK (std::all_of (l.begin(), l.end(), [] (float value) { return std::isfinite (value); }));
        CHECK (std::all_of (r.begin(), r.end(), [] (float value) { return std::isfinite (value); }));
    };

    SECTION ("flat engaged stages preserve the top octave at CD rate")
    {
        auto checkFlat = [&] (auto& stage)
        {
            stage.prepare (kRate, kBlock);
            stage.setEnabled (true);
            auto l = sourceL;
            auto r = sourceR;
            for (int block = 0; block < kBlocks; ++block)
                stage.processInPlace (l.data() + block * kBlock, r.data() + block * kBlock, kBlock);

            const auto latency = static_cast<std::size_t> (stage.getLatencySamples());
            REQUIRE (latency < 5 * kBlock);
            for (std::size_t i = 5 * kBlock; i < l.size(); ++i)
            {
                REQUIRE_THAT (l[i], WithinAbs (sourceL[i - latency], 3.0e-4f));
                REQUIRE_THAT (r[i], WithinAbs (sourceR[i - latency], 3.0e-4f));
            }
        };
        SECTION ("EQ")
        {
            duskstudio::MasteringDigitalEq eq;
            checkFlat (eq);
        }
        SECTION ("limiter below threshold")
        {
            duskstudio::BrickwallLimiter limiter;
            checkFlat (limiter);
        }
    }
    SECTION ("the EQ preserves the dry tone with a nonzero band gain")
    {
        duskstudio::MasteringDigitalEq eq;
        eq.prepare (kRate, kBlock);
        eq.setBandGainDb (4, -6.0f);
        eq.setEnabled (true);
        CHECK (eq.getLatencySamples() == 67);
        run (eq, [] {});
    }
    SECTION ("the limiter's dry delay follows lookahead without drive or clipping")
    {
        duskstudio::BrickwallLimiter limiter;
        limiter.prepare (kRate, kBlock);
        limiter.setInputDriveDb (12.0f);
        limiter.setCeilingDb (-12.0f);
        CHECK (limiter.getLatencySamples() == 155);
        run (limiter, [&limiter] { limiter.setLookaheadMs (7.5f); });
        CHECK (limiter.getLatencySamples() == 398);
    }
}

TEST_CASE ("MasteringChain: latest scope window wraps and resets on prepare", "[MasteringChain][scope]")
{
    constexpr int capacity = 16384, block = 512;
    duskstudio::MasteringParams params;
    params.compEnabled.store (false);
    params.limiterEnabled.store (false);
    duskstudio::MasteringChain chain;
    chain.bind (params);
    std::vector<float> window (capacity + 1, -7.0f);
    REQUIRE (chain.readScopeLatest (window.data(), capacity) == 0);
    chain.prepare (48000.0, block);
    REQUIRE_THAT (chain.getScopeSampleRate(), WithinAbs (48000.0, 1.0e-6));
    REQUIRE (chain.readScopeLatest (nullptr, capacity) == 0);
    REQUIRE (chain.readScopeLatest (window.data(), 0) == 0);
    REQUIRE (chain.readScopeLatest (window.data(), -1) == 0);
    REQUIRE_THAT (window.front(), WithinAbs (-7.0f, 1.0e-7f));
    REQUIRE (chain.readScopeLatest (window.data(), capacity + 1) == capacity);
    for (int n = 0; n < capacity; ++n)
        REQUIRE_THAT (window[(std::size_t) n], WithinAbs (0.0f, 1.0e-7f));
    REQUIRE_THAT (window.back(), WithinAbs (-7.0f, 1.0e-7f));

    duskstudio::MasteringDigitalEq reference;
    reference.prepare (48000.0, block);
    reference.setEnabled (false);
    std::array<float, block> left {}, right {}, expectedLeft {}, expectedRight {};
    std::vector<float> expected;
    for (int batch = 0; batch < 40; ++batch)
    {
        for (int n = 0; n < block; ++n)
        {
            const int sample = batch * block + n;
            left[(std::size_t) n] = (float) ((sample * 37) % 2047 - 1023) * 0.0001f;
            right[(std::size_t) n] = (float) ((sample * 17) % 1021 - 510) * 0.0002f;
        }
        expectedLeft = left; expectedRight = right;
        reference.processInPlace (expectedLeft.data(), expectedRight.data(), block);
        for (int n = 0; n < block; ++n)
            expected.push_back (0.5f * (expectedLeft[(std::size_t) n] + expectedRight[(std::size_t) n]));
        chain.processInPlace (left.data(), right.data(), block, false);
    }
    REQUIRE (chain.readScopeLatest (window.data(), capacity + 1) == capacity);
    for (int n = 0; n < capacity; ++n)
        REQUIRE_THAT (window[(std::size_t) n], WithinAbs (expected[expected.size() - capacity + (std::size_t) n], 1.0e-7f));
    REQUIRE_THAT (window.back(), WithinAbs (-7.0f, 1.0e-7f));
    REQUIRE (chain.readScopeLatest (window.data(), 17) == 17);
    for (std::size_t n = 0; n < 17; ++n)
        REQUIRE_THAT (window[n], WithinAbs (expected[expected.size() - 17 + n], 1.0e-7f));
    chain.processInPlace (left.data(), right.data(), 0, false);
    REQUIRE (chain.readScopeLatest (window.data(), 1) == 1);
    REQUIRE_THAT (window.front(), WithinAbs (expected.back(), 1.0e-7f));

    chain.prepare (96000.0, 64);
    REQUIRE_THAT (chain.getScopeSampleRate(), WithinAbs (96000.0, 1.0e-6));
    REQUIRE (chain.readScopeLatest (window.data(), capacity) == capacity);
    for (int n = 0; n < capacity; ++n)
        REQUIRE_THAT (window[(std::size_t) n], WithinAbs (0.0f, 1.0e-7f));
}

#if DUSKSTUDIO_HAS_DUSK_DSP
namespace
{
int paramIndex (duskstudio::MultiCompStage& stage, const std::string& symbol)
{
    const auto& descs = stage.plugin().params();
    for (std::size_t i = 0; i < descs.size(); ++i)
        if (descs[i].symbol == symbol)
            return (int) i;
    return -1;
}

// The plain number Multi-Comp 2 prints for a host value: "2 kHz" reads 2000.
double printed (const duskstudio::MultiCompStage& stage, CompParamId id, float host)
{
    const auto text = stage.valueText (id, host);
    CAPTURE (text);
    char* end = nullptr;
    const double number = std::strtod (text.c_str(), &end);
    REQUIRE (end != text.c_str());
    return text.find ("kHz") != std::string::npos ? number * 1000.0 : number;
}
} // namespace
#endif

TEST_CASE ("Appendix A: active multiband compressor defaults and control ranges",
           "[MasteringChain][appendix]")
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    // The session's defaults are what the compressor plays, read in the
    // plug-in's own units; its ranges are the host ranges the session clamps to.
    duskstudio::MasteringParams params;
    duskstudio::MasteringChain chain;
    chain.bind (params);
    chain.prepare (48000.0, 512);
    auto& stage = chain.getCompressor();
    REQUIRE (stage.kind() == duskstudio::CompStage::Multiband);
    const int mode = paramIndex (stage, "mode");
    REQUIRE (mode >= 0);
    REQUIRE_THAT (stage.plugin().getParameterValue ((std::uint32_t) mode), WithinAbs (7, 0));
    REQUIRE_THAT (params.comp.get (CompParamId::AutoMakeup), WithinAbs (0, 0));

    auto check = [&] (CompParamId id, double low, double high, double initial)
    {
        const auto& spec = duskstudio::compParamSpec (id);
        CAPTURE (spec.symbol);
        const auto about = [] (double want) { return WithinAbs (want, std::max (0.05, std::abs (want) * 0.005)); };
        CHECK_THAT (printed (stage, id, spec.hostMin), about (low));
        CHECK_THAT (printed (stage, id, spec.hostMax), about (high));
        CHECK_THAT (printed (stage, id, params.comp.get (id)), about (initial));
    };
    auto checkSwitch = [&] (CompParamId id, float initial)
    {
        const auto& spec = duskstudio::compParamSpec (id);
        CAPTURE (spec.symbol);
        CHECK (spec.integer);
        CHECK_THAT (spec.hostMin, WithinAbs (0, 0));
        CHECK_THAT (spec.hostMax, WithinAbs (1, 0));
        CHECK_THAT (params.comp.get (id), WithinAbs (initial, 0));
    };

    check (CompParamId::MbCrossover1, 20, 500, 200);
    check (CompParamId::MbCrossover2, 200, 5000, 2000);
    check (CompParamId::MbCrossover3, 2000, 16000, 8000);
    check (CompParamId::MbOutput, -24, 24, 0);
    check (CompParamId::MbMix, 0, 100, 100);
    for (int band = 0; band < duskstudio::kCompBandCount; ++band)
    {
        CAPTURE (band);
        check (compBandParam (band, CompBandField::Threshold), -60, 0, -20);
        check (compBandParam (band, CompBandField::Ratio), 1, 20, 4);
        check (compBandParam (band, CompBandField::Attack), 0.1, 100, 10);
        check (compBandParam (band, CompBandField::Release), 10, 1000, 100);
        check (compBandParam (band, CompBandField::Makeup), -12, 12, 0);
        checkSwitch (compBandParam (band, CompBandField::Enabled), 1.0f);
        checkSwitch (compBandParam (band, CompBandField::Solo), 0.0f);
        checkSwitch (compBandParam (band, CompBandField::Bypass), 0.0f);
    }
#else
    SKIP ("requires the mastering compressor donor");
#endif
}

namespace
{
constexpr double kSr    = 48000.0;
constexpr int    kBlock = 512;

float peak (const float* v, int n)
{
    float p = 0.0f;
    for (int i = 0; i < n; ++i) p = std::max (p, std::abs (v[i]));
    return p;
}

double driveSine (duskstudio::MasteringChain& chain, double phase, double freqHz,
                  float amp, int blocks,
                  std::vector<float>* captureL = nullptr,
                  int captureFromBlock = 0,
                  std::vector<float>* captureR = nullptr)
{
    const double inc = 2.0 * juce::MathConstants<double>::pi * freqHz / kSr;
    std::vector<float> L (kBlock), R (kBlock);
    for (int b = 0; b < blocks; ++b)
    {
        for (int i = 0; i < kBlock; ++i)
        {
            const float s = amp * (float) std::sin (phase);
            phase += inc;
            L[(size_t) i] = s;
            R[(size_t) i] = s;
        }
        chain.processInPlace (L.data(), R.data(), kBlock);
        if (b >= captureFromBlock)
        {
            if (captureL != nullptr) captureL->insert (captureL->end(), L.begin(), L.end());
            if (captureR != nullptr) captureR->insert (captureR->end(), R.begin(), R.end());
        }
    }
    return phase;
}
} // namespace

TEST_CASE ("MasteringChain: silence in -> silence out", "[MasteringChain]")
{
    duskstudio::MasteringParams params;   // limiter ON by default; EQ/comp off
    duskstudio::MasteringChain chain;
    chain.prepare (kSr, kBlock);
    chain.bind (params);

    std::vector<float> L (kBlock, 0.0f), R (kBlock, 0.0f);
    float outPeak = 0.0f;
    // The limiter's lookahead delay line starts cold; flush it before
    // measuring so the residual zeros from cold state don't mask a noise floor.
    for (int b = 0; b < 12; ++b)
    {
        std::fill (L.begin(), L.end(), 0.0f);
        std::fill (R.begin(), R.end(), 0.0f);
        chain.processInPlace (L.data(), R.data(), kBlock);
        if (b >= 4)
            outPeak = std::max (outPeak, std::max (peak (L.data(), kBlock),
                                                   peak (R.data(), kBlock)));
    }

    REQUIRE (outPeak < 1.0e-4f);
}

TEST_CASE ("MasteringChain: latency is the EQ oversampler, the comp and the limiter", "[MasteringChain]")
{
    duskstudio::MasteringChain chain;
    chain.prepare (kSr, kBlock);

    duskstudio::BrickwallLimiter limRef;
    limRef.prepare (kSr, kBlock);
    duskstudio::MasteringDigitalEq eqRef;
    eqRef.prepare (kSr, kBlock);

    int compLatency = 0;
#if DUSKSTUDIO_HAS_DUSK_DSP
    compLatency = chain.getCompressor().latencySamples();
    REQUIRE (compLatency > 0);
#endif

    // EQ, comp and limiter are in series; the chain reports the sum.
    REQUIRE (chain.getLatencySamples() > 0);
    REQUIRE (chain.getLatencySamples()
             == eqRef.getLatencySamples() + compLatency + limRef.getLatencySamples());
}

TEST_CASE ("MasteringChain: comp over silent input adds no noise floor",
           "[MasteringChain]")
{
    // Mirror of AudioPipelineSelfTest::testMasterCompNoNoiseFloor — the donor
    // comp's analog-noise generator must stay disabled so an engaged comp over
    // silence stays silent (no continuous -67 dB floor into every bounce).
    duskstudio::MasteringParams params;
    params.compEnabled.store (true, std::memory_order_relaxed);
    params.limiterEnabled.store (false, std::memory_order_relaxed);   // isolate the comp

    duskstudio::MasteringChain chain;
    chain.prepare (kSr, kBlock);
    chain.bind (params);

    std::vector<float> L (kBlock, 0.0f), R (kBlock, 0.0f);
    float outPeak = 0.0f;
    for (int b = 0; b < 16; ++b)
    {
        std::fill (L.begin(), L.end(), 0.0f);
        std::fill (R.begin(), R.end(), 0.0f);
        chain.processInPlace (L.data(), R.data(), kBlock);
        if (b >= 4)
            outPeak = std::max (outPeak, std::max (peak (L.data(), kBlock),
                                                   peak (R.data(), kBlock)));
    }

    REQUIRE (outPeak < 1.0e-4f);   // -80 dBFS
}

TEST_CASE ("MasteringChain: hot input stays finite and at/below the ceiling",
           "[MasteringChain]")
{
    duskstudio::MasteringParams params;
    params.limiterEnabled.store (true, std::memory_order_relaxed);
    params.limiterCeilingDb.store (-1.0f, std::memory_order_relaxed);
    params.limiterDriveDb.store (6.0f, std::memory_order_relaxed);

    duskstudio::MasteringChain chain;
    chain.prepare (kSr, kBlock);
    chain.bind (params);

    const float ceiling = juce::Decibels::decibelsToGain (-1.0f);
    const float amp = juce::Decibels::decibelsToGain (6.0f);   // hot, +6 dBFS

    std::vector<float> capturedL, capturedR;
    driveSine (chain, 0.0, 1000.0, amp, 24, &capturedL, 12, &capturedR);   // capture steady state

    REQUIRE (capturedL.size() == capturedR.size());
    REQUIRE_FALSE (capturedL.empty());

    float steadyPeakL = 0.0f, steadyPeakR = 0.0f;
    for (float x : capturedL) { REQUIRE (std::isfinite (x)); steadyPeakL = std::max (steadyPeakL, std::abs (x)); }
    for (float x : capturedR) { REQUIRE (std::isfinite (x)); steadyPeakR = std::max (steadyPeakR, std::abs (x)); }

    // 4x oversampled FIR ripple ⇒ ~0.3 dB tolerance above the linear ceiling
    // (same allowance the BrickwallLimiter true-peak test uses). Both channels
    // must stay finite + at/below the ceiling — a right-only regression
    // wouldn't show if we only checked L.
    REQUIRE (steadyPeakL <= ceiling * 1.04f);
    REQUIRE (steadyPeakR <= ceiling * 1.04f);
}

TEST_CASE ("MasteringChain: limiter meters distinguish stereo input, output and held reduction", "[MasteringChain]")
{
    duskstudio::MasteringParams params;
    params.limiterCeilingDb.store (-6.0f);
    duskstudio::MasteringChain chain;
    chain.bind (params);
    chain.prepare (kSr, kBlock);

    std::array<float, kBlock> left, right;
    float inputPeakDb = -100.0f, outputPeak = 0.0f, deepestReduction = 0.0f;
    const auto process = [&] (float l, float r)
    {
        left.fill (l);
        right.fill (r);
        chain.processInPlace (left.data(), right.data(), kBlock);
        inputPeakDb = std::max ({ inputPeakDb, params.meterLimiterInputLDb.load(), params.meterLimiterInputRDb.load() });
        outputPeak = std::max ({ outputPeak, peak (left.data(), kBlock), peak (right.data(), kBlock) });
        deepestReduction = std::max (deepestReduction, -chain.getLimiter().getCurrentGrDb());
    };
    for (int block = 0; block < 24; ++block)
        process (-2.0f, 0.5f);

    REQUIRE_THAT (params.meterLimiterInputLDb.load(), WithinAbs (6.02, 0.05));
    REQUIRE_THAT (params.meterLimiterInputRDb.load(), WithinAbs (-6.02, 0.05));
    REQUIRE_THAT (params.meterPostMasterLDb.load(), WithinAbs (20.0 * std::log10 (peak (left.data(), kBlock)), 0.001));
    REQUIRE_THAT (params.meterPostMasterRDb.load(), WithinAbs (20.0 * std::log10 (peak (right.data(), kBlock)), 0.001));
    REQUIRE (deepestReduction >= 11.9f);

    for (int block = 0; block < 32; ++block)
        process (0.0f, 0.0f);

    REQUIRE (params.meterLimiterInputLDb.load() < -90.0f);
    REQUIRE (params.meterPostMasterRDb.load() < -90.0f);
    chain.prepare (kSr, kBlock);
    REQUIRE_THAT (params.heldLimiterInputDb.load(), WithinAbs (inputPeakDb, 0.001));
    REQUIRE_THAT (params.heldLimiterOutputDb.load(), WithinAbs (20.0 * std::log10 (outputPeak), 0.001));
    REQUIRE_THAT (params.heldLimiterReductionDb.load(), WithinAbs (deepestReduction, 0.001));

    chain.resetLoudness();
    REQUIRE (params.heldLimiterInputDb.load() < -90.0f);
    REQUIRE (params.heldLimiterOutputDb.load() < -90.0f);
    REQUIRE_THAT (params.heldLimiterReductionDb.load(), WithinAbs (0.0, 0.001));
}

TEST_CASE ("MasteringChain: phase capture observes the stereo output without changing it",
           "[MasteringChain][phase]")
{
    duskstudio::MasteringParams params;
    params.limiterDriveDb.store (6.0f, std::memory_order_relaxed);
    duskstudio::MasteringChain measured, reference;
    measured.bind (params);
    reference.bind (params);
    measured.prepare (kSr, kBlock);
    reference.prepare (kSr, kBlock);
    const int latency = measured.getLatencySamples();
    REQUIRE (latency == reference.getLatencySamples());
    std::vector<float> left (kBlock), right (kBlock), refL (kBlock), refR (kBlock);
    std::vector<float> feedL (kBlock), feedR (kBlock);
    auto& feed = measured.getPhaseFeed();
    duskstudio::PhaseAnalysisFeed::Chunk previous;
    float outputPeak = 0.0f, stereoDifference = 0.0f;
    for (int block = 0; block < 24; ++block)
    {
        for (int i = 0; i < kBlock; ++i)
        {
            const double time = (block * kBlock + i) / kSr;
            left[(size_t) i] = refL[(size_t) i] = 1.5f * (float) std::sin (time * 6283.185307);
            right[(size_t) i] = refR[(size_t) i] = 0.75f * (float) std::cos (time * 4398.229715);
        }
        measured.processInPlace (left.data(), right.data(), kBlock);
        reference.processInPlace (refL.data(), refR.data(), kBlock, false);
        const auto chunk = feed.read (feedL.data(), feedR.data(), kBlock);
        REQUIRE (chunk.samples == kBlock);
        REQUIRE_THAT (chunk.sampleRate, WithinAbs (kSr, 1.0e-6));
        if (block > 0)
        {
            REQUIRE (chunk.generation == previous.generation);
            REQUIRE (chunk.sequence == previous.sequence + kBlock);
        }
        for (int i = 0; i < kBlock; ++i)
        {
            const auto index = (size_t) i;
            REQUIRE_THAT (feedL[index], WithinAbs (left[index], 1.0e-6));
            REQUIRE_THAT (feedR[index], WithinAbs (right[index], 1.0e-6));
            REQUIRE_THAT (left[index], WithinAbs (refL[index], 1.0e-6));
            REQUIRE_THAT (right[index], WithinAbs (refR[index], 1.0e-6));
            outputPeak = std::max (outputPeak, std::abs (left[index]));
            stereoDifference = std::max (stereoDifference, std::abs (left[index] - right[index]));
        }
        previous = chunk;
    }
    REQUIRE (outputPeak > 0.1f);
    REQUIRE (stereoDifference > 0.1f);
    REQUIRE (measured.getLatencySamples() == latency);
    REQUIRE (reference.getPhaseFeed().pendingSamples() == 0);

    measured.processInPlace (left.data(), right.data(), kBlock, false);
    REQUIRE (feed.pendingSamples() == 0);
    measured.processInPlace (left.data(), right.data(), kBlock);
    const auto resumed = feed.read (feedL.data(), feedR.data(), kBlock);
    REQUIRE (resumed.samples == kBlock);
    REQUIRE (resumed.generation != previous.generation);
    REQUIRE (resumed.sequence == 0);

    measured.processInPlace (left.data(), right.data(), kBlock);
    measured.prepare (96000.0, kBlock);
    measured.processInPlace (left.data(), right.data(), kBlock);
    const auto old = feed.read (feedL.data(), feedR.data(), kBlock);
    REQUIRE (old.samples == kBlock);
    REQUIRE (old.generation == resumed.generation);
    REQUIRE_THAT (old.sampleRate, WithinAbs (kSr, 1.0e-6));
    const auto prepared = feed.read (feedL.data(), feedR.data(), kBlock);
    REQUIRE (prepared.samples == kBlock);
    REQUIRE (prepared.generation != old.generation);
    REQUIRE_THAT (prepared.sampleRate, WithinAbs (96000.0, 1.0e-6));
}

#if DUSKSTUDIO_HAS_DUSK_DSP
namespace
{
constexpr int kImpulseAt = 100;
constexpr bool kCompStates[] = { false, true, false };

// Thresholds at the top of their range, so the comp passes a quiet signal
// unreduced.
void prepareTransparent (duskstudio::MasteringChain& chain, duskstudio::MasteringParams& params)
{
    for (int band = 0; band < duskstudio::kCompBandCount; ++band)
        params.comp.set (compBandParam (band, CompBandField::Threshold), 0.0f);
    chain.bind (params);
    chain.prepare (kSr, kBlock);
}

std::vector<float> impulseResponse (duskstudio::MasteringChain& chain,
                                    duskstudio::MasteringParams& params, bool compOn)
{
    params.compEnabled.store (compOn, std::memory_order_relaxed);
    std::vector<float> L (kBlock), R (kBlock), out;
    // Settle the switch's crossfade before the impulse.
    for (int b = 0; b < 8; ++b)
    {
        std::fill (L.begin(), L.end(), 0.0f);
        std::fill (R.begin(), R.end(), 0.0f);
        chain.processInPlace (L.data(), R.data(), kBlock);
    }
    for (int b = 0; b < 4; ++b)
    {
        std::fill (L.begin(), L.end(), 0.0f);
        std::fill (R.begin(), R.end(), 0.0f);
        if (b == 0) { L[(size_t) kImpulseAt] = 0.5f; R[(size_t) kImpulseAt] = 0.5f; }
        chain.processInPlace (L.data(), R.data(), kBlock);
        out.insert (out.end(), L.begin(), L.end());
    }
    return out;
}

int landedAt (const std::vector<float>& response)
{
    std::size_t at = 0;
    for (std::size_t i = 1; i < response.size(); ++i)
        if (std::abs (response[i]) > std::abs (response[at])) at = i;
    REQUIRE (std::abs (response[at]) > 0.1f);
    return (int) at - kImpulseAt;
}

float maxStep (const std::vector<float>& v)
{
    float worst = 0.0f;
    for (std::size_t i = 1; i < v.size(); ++i)
        worst = std::max (worst, std::abs (v[i] - v[i - 1]));
    return worst;
}
} // namespace
#endif

TEST_CASE ("MasteringChain: the output lands at the reported latency with the comp in or out",
           "[MasteringChain][latency]")
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    // The EQ's and the limiter's 4x oversamplers each have a fractional latency the
    // integer report rounds, so an impulse's peak can land a sample either side per stage.
    constexpr int kSlack = 2;

    duskstudio::MasteringParams params;
    duskstudio::MasteringChain chain;
    prepareTransparent (chain, params);
    const int reported = chain.getLatencySamples();

    int landedOut = 0;
    for (const bool compOn : kCompStates)
    {
        CAPTURE (compOn);
        const int landed = landedAt (impulseResponse (chain, params, compOn));
        CAPTURE (reported, landed);
        CHECK (chain.getLatencySamples() == reported);
        CHECK (std::abs (landed - reported) <= kSlack);
        // In, the band crossovers sum to an allpass whose phase can move the
        // peak a sample or two off the plain delay's.
        if (! compOn) landedOut = landed;
        else          CHECK (std::abs (landed - landedOut) <= kSlack);
    }
#else
    SKIP ("requires the mastering compressor donor");
#endif
}

TEST_CASE ("MasteringChain: switching the compressor while a tone plays crossfades without a click",
           "[MasteringChain][latency]")
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    duskstudio::MasteringParams params;
    params.limiterEnabled.store (false, std::memory_order_relaxed);
    duskstudio::MasteringChain chain;
    prepareTransparent (chain, params);

    static constexpr double kHz = 440.0;
    static constexpr float kAmp = 0.25f;
    std::vector<float> L (kBlock), R (kBlock), out;
    double phase = 0.0;
    for (int b = 0; b < 72; ++b)
    {
        // In at block 12, out at block 40: each switch while the tone plays.
        params.compEnabled.store (b >= 12 && b < 40, std::memory_order_relaxed);
        for (int i = 0; i < kBlock; ++i)
        {
            L[(size_t) i] = R[(size_t) i] = kAmp * (float) std::sin (phase);
            phase += 2.0 * 3.14159265358979323846 * kHz / kSr;
        }
        chain.processInPlace (L.data(), R.data(), kBlock);
        out.insert (out.end(), L.begin(), L.end());
    }
    // Every sample-to-sample move stays within the tone's own steepest one,
    // with room for the crossover's phase and the fade's slope.
    const float toneStep = kAmp * (float) (2.0 * 3.14159265358979323846 * kHz / kSr);
    CHECK (maxStep (out) < 1.25f * toneStep);
    CHECK_THAT (params.meterCompGrDb.load(), WithinAbs (0.0f, 0.0f));
#else
    SKIP ("requires the mastering compressor donor");
#endif
}

TEST_CASE ("MasteringChain: with the compressor out the plug-in does not run", "[MasteringChain]")
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    // A hot signal over the default thresholds: any block the plug-in runs
    // moves its gain-reduction outputs.
    duskstudio::MasteringParams params;
    params.limiterEnabled.store (false, std::memory_order_relaxed);
    duskstudio::MasteringChain chain;
    chain.bind (params);
    chain.prepare (kSr, kBlock);
    auto& stage = chain.getCompressor();

    std::vector<int> meters;
    for (const auto* symbol : { "gr_meter", "gr_low", "gr_lowmid", "gr_highmid", "gr_high" })
    {
        meters.push_back (paramIndex (stage, symbol));
        REQUIRE (meters.back() >= 0);
    }
    const auto readings = [&]
    {
        std::vector<float> v;
        for (const int index : meters)
            v.push_back (stage.plugin().getParameterValue ((std::uint32_t) index));
        return v;
    };
    double phase = 0.0;
    const auto drive = [&] (float amp, int blocks)
    {
        std::vector<float> L (kBlock), R (kBlock);
        for (int b = 0; b < blocks; ++b)
        {
            for (int i = 0; i < kBlock; ++i)
            {
                const float s = amp * (0.25f * (float) std::sin (phase * 0.01) + 0.25f * (float) std::sin (phase * 0.13)
                                       + 0.25f * (float) std::sin (phase * 0.6) + 0.25f * (float) std::sin (phase * 1.6));
                phase += 1.0;
                L[(size_t) i] = R[(size_t) i] = s;
            }
            chain.processInPlace (L.data(), R.data(), kBlock);
        }
    };

    params.compEnabled.store (false, std::memory_order_relaxed);
    drive (1.5f, 40);
    for (const float reading : readings())
        CHECK_THAT (reading, WithinAbs (0.0f, 0.0f));
    CHECK_THAT (params.meterCompGrDb.load(), WithinAbs (0.0f, 0.0f));

    params.compEnabled.store (true, std::memory_order_relaxed);
    drive (1.5f, 40);
    CHECK (stage.gainReductionDb() < -1.0f);
    CHECK (params.meterCompGrDb.load() < -1.0f);

    // Out again: once the fade is over the readings hold, whatever plays.
    params.compEnabled.store (false, std::memory_order_relaxed);
    drive (1.5f, 40);
    const auto held = readings();
    drive (0.3f, 40);
    const auto later = readings();
    for (std::size_t i = 0; i < held.size(); ++i)
        CHECK_THAT (later[i], WithinAbs (held[i], 0.0f));
    CHECK_THAT (params.meterCompGrDb.load(), WithinAbs (0.0f, 0.0f));
#else
    SKIP ("requires the mastering compressor donor");
#endif
}
