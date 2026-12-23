#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "dsp/ChannelStrip.h"
#include "session/Session.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

using Catch::Matchers::WithinAbs;
using duskstudio::ChannelStrip;

namespace
{
constexpr double kRate = 48000.0;
constexpr int kBlock = 64;
constexpr float kCentrePan = 0.70710678f;
// 400 ms: the EQ core stands aside and comes back on a 30 ms time constant.
constexpr int kSettleBlocks = 300;
constexpr int kBlocks = 40;

// The EQ core colours what goes through it with the EQ out too, and a take
// recorded with PRINT has that colour in its audio. A strip that plays such
// takes only leaves them alone until its EQ is switched in.
struct Strip
{
    duskstudio::ChannelStripParams params;
    ChannelStrip strip;
    int position = 0;

    Strip()
    {
        strip.bind (params);
        strip.insertMode.store (ChannelStrip::kInsertEmpty, std::memory_order_release);
        strip.prepare (kRate, kBlock, 1);
    }

    static float input (int n) { return 0.9f * (float) std::sin (6.283185307179586 * 1000.0 * n / kRate); }

    // The left output, over the input times the pan law.
    std::vector<float> difference (int blocks)
    {
        std::vector<float> out;
        for (int b = 0; b < blocks; ++b, position += kBlock)
        {
            std::array<float, kBlock> in {}, left {}, right {};
            for (int i = 0; i < kBlock; ++i) in[(std::size_t) i] = input (position + i);
            juce::MidiBuffer none;
            strip.processAndAccumulate (in.data(), nullptr, none, false, left.data(), right.data(),
                                        {}, {}, {}, {}, kBlock, true);
            for (int i = 0; i < kBlock; ++i)
                out.push_back (left[(std::size_t) i] - kCentrePan * in[(std::size_t) i]);
        }
        return out;
    }
};

float peak (const std::vector<float>& x)
{
    float largest = 0.0f;
    for (const float v : x) largest = std::max (largest, std::abs (v));
    return largest;
}

#if DUSKSTUDIO_HAS_DUSK_DSP
// A strip as a take with PRINT reads it: what its compressor puts out.
struct Recorded
{
    duskstudio::ChannelStripParams params;
    ChannelStrip strip;
    duskstudio::CompStageClock clock;
    int position = 0;

    void prepare()
    {
        strip.bind (params);
        strip.insertMode.store (ChannelStrip::kInsertEmpty, std::memory_order_release);
        strip.prepare (kRate, kBlock, 1);
        clock.prepare (kRate, strip.getCompressor (false).latencySamples());
        clock.snap (params.compEnabled.load());
        strip.setCompStage (&clock.block());
        strip.setNeedsProcessedMono (true);
    }

    std::vector<float> run (float amplitude, double seconds)
    {
        std::vector<float> out;
        for (int end = position + (int) (seconds * kRate); position < end; position += kBlock)
        {
            std::array<float, kBlock> in {}, left {}, right {};
            for (int i = 0; i < kBlock; ++i)
                in[(std::size_t) i] = amplitude * (float) std::sin (6.283185307179586 * 1000.0 * (position + i) / kRate);
            juce::MidiBuffer none;
            clock.advance (params.compEnabled.load(), false, kBlock);
            strip.processAndAccumulate (in.data(), nullptr, none, false, left.data(), right.data(),
                                        {}, {}, {}, {}, kBlock, true);
            const float* tap = strip.getLastProcessedMono();
            for (int i = 0; i < kBlock; ++i) out.push_back (tap != nullptr ? tap[i] : 0.0f);
        }
        return out;
    }

    void recordingSettings()
    {
        params.phaseInvert = true;
        params.gateEnabled = true;
        params.lmGainDb = 0.0f;
        params.hpfFreq = 200.0f;
        params.hpfEnabled = true;
        params.eqEnabled = true;
        params.compMode = 1;
        params.comp.set (duskstudio::CompParamId::FetInput, 20.0f);
        params.compEnabled = true;
    }
};
#endif
} // namespace

TEST_CASE ("A strip that plays printed takes only passes them on untouched while its EQ is out",
           "[dsp][channel-strip][strip-settings]")
{
    Strip dry, printed;
    printed.params.printedTakesOnly = true;
    (void) dry.difference (kSettleBlocks);
    (void) printed.difference (kSettleBlocks);

    CHECK (peak (dry.difference (kBlocks)) > 1.0e-4f);
    CHECK_THAT (peak (printed.difference (kBlocks)), WithinAbs (0.0f, 1.0e-6f));

    SECTION ("until the EQ is switched in")
    {
        dry.params.eqEnabled = true;
        printed.params.eqEnabled = true;
        (void) dry.difference (kSettleBlocks);
        (void) printed.difference (kSettleBlocks);
        const auto dryColour = dry.difference (kBlocks);
        const auto printedColour = printed.difference (kBlocks);
        CHECK (peak (printedColour) > 1.0e-4f);
        for (std::size_t i = 0; i < dryColour.size(); ++i)
        {
            INFO ("sample " << i);
            REQUIRE_THAT (printedColour[i], WithinAbs (dryColour[i], 1.0e-4f));
        }
    }
    SECTION ("until something dry plays beside them")
    {
        printed.params.printedTakesOnly = false;
        (void) printed.difference (kSettleBlocks);
        CHECK (peak (printed.difference (kBlocks)) > 1.0e-4f);
    }
}

#if DUSKSTUDIO_HAS_DUSK_DSP
TEST_CASE ("A strip restarted on other settings has them from its first sample",
           "[dsp][channel-strip][strip-settings]")
{
    Recorded steady;
    steady.recordingSettings();
    steady.prepare();
    (void) steady.run (0.0f, 1.0);
    const auto expected = steady.run (0.25f, 0.5);
    REQUIRE (peak (expected) > 0.05f);

    Recorded changed;
    changed.params.lmGainDb = 9.0f;
    changed.params.eqEnabled = true;
    changed.prepare();
    (void) changed.run (0.0f, 1.0);
    changed.recordingSettings();

    const auto furthest = [&expected] (const std::vector<float>& got)
    {
        float worst = got.size() == expected.size() ? 0.0f : 1.0f;
        for (std::size_t i = 0; i < std::min (got.size(), expected.size()); ++i)
            worst = std::max (worst, std::abs (got[i] - expected[i]));
        return worst;
    };
    SECTION ("where it would fade them in")
    {
        CHECK (furthest (changed.run (0.25f, 0.5)) > 0.01f);
    }
    SECTION ("the gate, the EQ and the compressor alike")
    {
        changed.strip.restartChain();
        changed.clock.snap (true);
        CHECK_THAT (furthest (changed.run (0.25f, 0.5)), WithinAbs (0.0f, 1.0e-5f));
    }
}
#endif

TEST_CASE ("A strip prepared for printed takes only starts without the EQ's colour",
           "[dsp][channel-strip][strip-settings]")
{
    Strip s;
    s.params.printedTakesOnly = true;
    s.strip.prepare (kRate, kBlock, 1);
    s.strip.skipFadeIn();
    CHECK_THAT (peak (s.difference (4)), WithinAbs (0.0f, 1.0e-6f));
}
