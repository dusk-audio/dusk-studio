#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "dsp/StripGate.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

using Catch::Matchers::WithinAbs;
using duskstudio::StripGate;

namespace
{
constexpr double kSr = 48000.0;
constexpr double kPi = 3.14159265358979323846;
constexpr int kBlock = 256;

int samplesFor (double ms) { return static_cast<int> (std::lround (ms * 0.001 * kSr)); }

// Bit for bit: the gate's unity and silence are exact, not close.
Catch::Matchers::WithinAbsMatcher exactly (float value) { return WithinAbs (static_cast<double> (value), 0.0); }

float levelOf (float db) { return std::pow (10.0f, db / 20.0f); }

std::vector<float> sine (double hz, float peak, int numSamples)
{
    std::vector<float> out (static_cast<size_t> (numSamples));
    for (int i = 0; i < numSamples; ++i)
        out[static_cast<size_t> (i)] = peak * static_cast<float> (std::sin (2.0 * kPi * hz * i / kSr));
    return out;
}

// The largest difference between two runs of one length. A NaN on either side
// comes back as the result, so it fails an exact match too.
double worstGap (const std::vector<float>& a, const std::vector<float>& b)
{
    REQUIRE (a.size() == b.size());
    double worst = 0.0;
    for (size_t i = 0; i < a.size(); ++i)
    {
        const double gap = std::abs (static_cast<double> (a[i]) - static_cast<double> (b[i]));
        if (std::isnan (gap)) return gap;
        worst = std::max (worst, gap);
    }
    return worst;
}

float peakOf (const std::vector<float>& v, int from, int to)
{
    float p = 0.0f;
    for (int i = from; i < to; ++i) p = std::max (p, std::abs (v[static_cast<size_t> (i)]));
    return p;
}

// Runs `left` (and `right`, when given) through the gate in blocks of `block`.
void run (StripGate& gate, std::vector<float>& left, std::vector<float>* right = nullptr, int block = kBlock)
{
    const int total = static_cast<int> (left.size());
    for (int at = 0; at < total; at += block)
        gate.process (left.data() + at, right != nullptr ? right->data() + at : nullptr, std::min (block, total - at));
}

// A steady level for `numSamples`, which reads the gate's gain straight off the output.
std::vector<float> steady (float level, int numSamples)
{
    return std::vector<float> (static_cast<size_t> (numSamples), level);
}

StripGate engagedGate (float thresholdDb = -40.0f, float attackMs = 1.0f, float releaseMs = 100.0f)
{
    StripGate gate;
    gate.prepare (kSr);
    gate.setParameters (thresholdDb, attackMs, releaseMs);
    gate.setEngaged (true);
    return gate;
}

// Shuts an engaged gate with a level well under its threshold.
void shut (StripGate& gate)
{
    auto quiet = steady (1.0e-6f, samplesFor (StripGate::kHoldMs + 2000.0));
    run (gate, quiet);
    REQUIRE_THAT (gate.gain(), exactly (0.0f));
}
} // namespace

TEST_CASE ("StripGate: a disengaged gate leaves the audio bit-exact", "[dsp][gate]")
{
    StripGate gate;
    gate.prepare (kSr);
    gate.setParameters (0.0f, 1.0f, 10.0f);
    CHECK (gate.idle());

    const auto dry = sine (220.0, 0.001f, 4 * kBlock);
    auto left = dry, right = dry;
    run (gate, left, &right);
    CHECK_THAT (worstGap (left, dry), WithinAbs (0.0, 0.0));
    CHECK_THAT (worstGap (right, dry), WithinAbs (0.0, 0.0));
    CHECK_THAT (gate.gain(), exactly (1.0f));
}

TEST_CASE ("StripGate: a signal above the threshold passes at unity", "[dsp][gate]")
{
    auto gate = engagedGate();
    const auto dry = sine (1000.0, levelOf (-20.0f), samplesFor (500.0));

    SECTION ("stereo")
    {
        auto left = dry, right = dry;
        run (gate, left, &right);
        CHECK_THAT (worstGap (left, dry), WithinAbs (0.0, 0.0));
        CHECK_THAT (worstGap (right, dry), WithinAbs (0.0, 0.0));
    }
    SECTION ("mono")
    {
        auto left = dry;
        run (gate, left);
        CHECK_THAT (worstGap (left, dry), WithinAbs (0.0, 0.0));
    }
    CHECK_THAT (gate.gain(), exactly (1.0f));
    CHECK_FALSE (gate.idle());
}

TEST_CASE ("StripGate: a signal under the threshold fades to silence", "[dsp][gate]")
{
    auto gate = engagedGate (-40.0f, 1.0f, 50.0f);
    const int total = samplesFor (1000.0);
    auto left = sine (1000.0, levelOf (-60.0f), total);
    auto right = left;
    run (gate, left, &right);

    // Open through the hold, then down 20 dB every 50 ms.
    const int hold = samplesFor (StripGate::kHoldMs);
    CHECK_THAT (peakOf (left, 0, hold), WithinAbs (levelOf (-60.0f), 1.0e-6));
    CHECK_THAT (peakOf (left, samplesFor (600.0), total), exactly (0.0f));
    CHECK_THAT (peakOf (right, samplesFor (600.0), total), exactly (0.0f));
    CHECK_THAT (gate.gain(), exactly (0.0f));
}

TEST_CASE ("StripGate: the attack time covers 90% of the opening", "[dsp][gate]")
{
    for (const float attackMs : { 1.0f, 10.0f, 100.0f })
    {
        INFO ("attack " << attackMs << " ms");
        auto gate = engagedGate (-40.0f, attackMs, 100.0f);
        shut (gate);

        const int attack = samplesFor (attackMs);
        auto loud = steady (0.5f, attack * 4);
        run (gate, loud);
        CHECK (loud[0] < 0.5f * 0.1f);
        CHECK_THAT (loud[static_cast<size_t> (attack - 1)] / 0.5f, WithinAbs (0.9, 0.01));
        CHECK_THAT (loud[static_cast<size_t> (2 * attack - 1)] / 0.5f, WithinAbs (0.99, 0.005));
        for (size_t i = 1; i < loud.size(); ++i) REQUIRE (loud[i] >= loud[i - 1]);
    }
}

TEST_CASE ("StripGate: the gate holds, then falls 20 dB per release time", "[dsp][gate]")
{
    for (const float releaseMs : { 10.0f, 100.0f, 1000.0f })
    {
        INFO ("release " << releaseMs << " ms");
        auto gate = engagedGate (-40.0f, 1.0f, releaseMs);
        auto loud = steady (0.5f, samplesFor (50.0));
        run (gate, loud);
        REQUIRE_THAT (gate.gain(), exactly (1.0f));

        // Well under the threshold, and still enough signal to read the gain from.
        static constexpr float kQuiet = 1.0e-4f;
        const int hold = samplesFor (StripGate::kHoldMs);
        const int release = samplesFor (releaseMs);
        auto tail = steady (kQuiet, hold + 3 * release);
        run (gate, tail);
        const auto gainAt = [&tail] (int sample) { return tail[static_cast<size_t> (sample)] / kQuiet; };
        CHECK_THAT (gainAt (hold - 1), exactly (1.0f));
        CHECK (gainAt (hold) < 1.0f);
        CHECK_THAT (gainAt (hold + release), WithinAbs (0.1, 0.005));
        CHECK_THAT (gainAt (hold + 2 * release), WithinAbs (0.01, 0.001));
    }
}

TEST_CASE ("StripGate: hysteresis and hold keep a low note open through its zero crossings", "[dsp][gate]")
{
    // 30 Hz, 1 dB over the threshold: under it for most of every half cycle.
    auto gate = engagedGate (-40.0f, 1.0f, 10.0f);
    const auto dry = sine (30.0, levelOf (-39.0f), samplesFor (1000.0));
    auto left = dry;
    run (gate, left);
    CHECK_THAT (worstGap (left, dry), WithinAbs (0.0, 0.0));

    SECTION ("a level inside the hysteresis band keeps an open gate open and a shut one shut")
    {
        const float between = levelOf (-41.5f);
        auto held = steady (between, samplesFor (500.0));
        run (gate, held);
        CHECK_THAT (gate.gain(), exactly (1.0f));

        shut (gate);
        auto stillShut = steady (between, samplesFor (500.0));
        run (gate, stillShut);
        CHECK_THAT (gate.gain(), exactly (0.0f));
    }
}

TEST_CASE ("StripGate: the louder channel opens both", "[dsp][gate]")
{
    auto gate = engagedGate();
    shut (gate);

    const int total = samplesFor (200.0);
    auto left = steady (0.5f, total);
    auto right = steady (1.0e-4f, total);
    run (gate, left, &right);
    CHECK_THAT (left.back(), exactly (0.5f));
    CHECK_THAT (right.back(), exactly (1.0e-4f));

    shut (gate);
    auto quietLeft = steady (1.0e-4f, total);
    auto loudRight = steady (0.5f, total);
    run (gate, quietLeft, &loudRight);
    CHECK_THAT (quietLeft.back(), exactly (1.0e-4f));
    CHECK_THAT (loudRight.back(), exactly (0.5f));
}

TEST_CASE ("StripGate: disengaging glides back to unity without a step", "[dsp][gate]")
{
    auto gate = engagedGate();
    shut (gate);
    gate.setEngaged (false);
    CHECK_FALSE (gate.idle());

    static constexpr float kLevel = 0.25f;
    const int bypass = samplesFor (StripGate::kBypassMs);
    auto out = steady (kLevel, bypass * 8);
    run (gate, out);
    CHECK_THAT (out[static_cast<size_t> (bypass - 1)] / kLevel, WithinAbs (0.9, 0.01));
    float biggestStep = out[0];
    for (size_t i = 1; i < out.size(); ++i)
    {
        REQUIRE (out[i] >= out[i - 1]);
        biggestStep = std::max (biggestStep, out[i] - out[i - 1]);
    }
    CHECK (biggestStep < kLevel * 0.01f);
    CHECK_THAT (out.back(), exactly (kLevel));
    CHECK (gate.idle());

    SECTION ("engaged again it starts open and closes on a quiet signal only after the hold")
    {
        gate.setEngaged (true);
        auto quiet = steady (1.0e-4f, samplesFor (StripGate::kHoldMs));
        run (gate, quiet);
        CHECK_THAT (quiet.back(), exactly (1.0e-4f));
        shut (gate);
    }
}

TEST_CASE ("StripGate: the block size does not change the output", "[dsp][gate]")
{
    // Bursts over and under the threshold, so the gate opens and shuts.
    const int total = samplesFor (1200.0);
    auto dry = sine (180.0, 1.0f, total);
    for (int i = 0; i < total; ++i)
        dry[static_cast<size_t> (i)] *= (i / samplesFor (150.0)) % 2 == 0 ? levelOf (-12.0f) : levelOf (-70.0f);

    std::vector<std::vector<float>> runs;
    for (const int block : { 1, 64, 480, total })
    {
        auto gate = engagedGate (-40.0f, 2.0f, 40.0f);
        auto left = dry;
        run (gate, left, nullptr, block);
        runs.push_back (std::move (left));
    }
    for (size_t i = 1; i < runs.size(); ++i) CHECK_THAT (worstGap (runs[i], runs[0]), WithinAbs (0.0, 0.0));
    CHECK (worstGap (runs[0], dry) > 0.0);

    auto gate = engagedGate();
    shut (gate);
    float sample = 0.5f;
    gate.process (&sample, nullptr, 0);
    gate.process (nullptr, nullptr, 16);
    CHECK_THAT (sample, exactly (0.5f));
    CHECK_THAT (gate.gain(), exactly (0.0f));
}

TEST_CASE ("StripGate: parameters clamp to their ranges and ignore values that are not finite", "[dsp][gate]")
{
    static constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
    static constexpr float kInf = std::numeric_limits<float>::infinity();

    SECTION ("a threshold over 0 dB is 0 dB")
    {
        auto gate = engagedGate (24.0f, 1.0f, 10.0f);
        auto full = steady (1.0f, samplesFor (300.0));
        run (gate, full);
        CHECK_THAT (gate.gain(), exactly (1.0f));
        auto under = steady (levelOf (-4.0f), samplesFor (300.0));
        run (gate, under);
        CHECK_THAT (gate.gain(), exactly (0.0f));
    }
    SECTION ("a threshold under the range is its lowest")
    {
        auto gate = engagedGate (-200.0f, 1.0f, 10.0f);
        shut (gate);
        auto over = steady (levelOf (StripGate::kMinThresholdDb + 1.0f), samplesFor (100.0));
        run (gate, over);
        CHECK_THAT (gate.gain(), exactly (1.0f));
    }
    SECTION ("times clamp to the shortest attack and the longest release")
    {
        auto gate = engagedGate (-40.0f, 0.0f, 10.0f);
        shut (gate);
        auto loud = steady (0.5f, samplesFor (10.0));
        run (gate, loud);
        CHECK_THAT (loud[static_cast<size_t> (samplesFor (StripGate::kMinAttackMs)) - 1] / 0.5f, WithinAbs (0.9, 0.02));

        gate.setParameters (-40.0f, 0.0f, 1.0e9f);

        static constexpr float kQuiet = 1.0e-4f;
        const int hold = samplesFor (StripGate::kHoldMs);
        const int release = samplesFor (StripGate::kMaxReleaseMs);
        auto tail = steady (kQuiet, hold + release + 1);
        run (gate, tail);
        CHECK_THAT (tail.back() / kQuiet, WithinAbs (0.1, 0.005));
    }
    SECTION ("values that are not finite leave the settings alone")
    {
        auto gate = engagedGate (-40.0f, 1.0f, 100.0f);
        gate.setParameters (kNan, kInf, -kInf);
        auto loud = steady (levelOf (-30.0f), samplesFor (100.0));
        run (gate, loud);
        CHECK_THAT (gate.gain(), exactly (1.0f));

        static constexpr float kQuiet = 1.0e-4f;
        const int hold = samplesFor (StripGate::kHoldMs);
        auto tail = steady (kQuiet, hold + samplesFor (100.0) + 1);
        run (gate, tail);
        CHECK_THAT (tail.back() / kQuiet, WithinAbs (0.1, 0.005));
    }
}

TEST_CASE ("StripGate: prepare takes a new sample rate and opens the gate", "[dsp][gate]")
{
    auto gate = engagedGate (-40.0f, 10.0f, 100.0f);
    shut (gate);

    gate.prepare (96000.0);
    CHECK_THAT (gate.gain(), exactly (1.0f));

    // The same times in milliseconds, twice the samples.
    auto quiet = steady (1.0e-6f, 2 * samplesFor (StripGate::kHoldMs + 2000.0));
    run (gate, quiet);
    REQUIRE_THAT (gate.gain(), exactly (0.0f));
    const int attack = 2 * samplesFor (10.0);
    auto loud = steady (0.5f, attack);
    run (gate, loud);
    CHECK_THAT (loud.back() / 0.5f, WithinAbs (0.9, 0.01));

    gate.prepare (0.0);
    auto again = steady (1.0e-6f, 2 * samplesFor (StripGate::kHoldMs + 2000.0));
    run (gate, again);
    auto second = steady (0.5f, attack);
    run (gate, second);
    CHECK_THAT (second.back() / 0.5f, WithinAbs (0.9, 0.01));
}

TEST_CASE ("StripGate: silence passed as a count moves the gate as a silent block does", "[dsp][gate]")
{
    // From open, the gap ends in the hold, part way down the release, or shut;
    // from shut and disengaged, part way back to unity or there.
    const bool engaged = GENERATE (true, false);
    const int silent = GENERATE (1, 100, samplesFor (StripGate::kHoldMs), samplesFor (StripGate::kHoldMs + 60.0),
                                 samplesFor (3000.0));
    CAPTURE (engaged, silent);

    const auto primed = [engaged]
    {
        auto gate = engagedGate (-40.0f, 1.0f, 50.0f);
        if (engaged)
        {
            auto loud = steady (0.5f, samplesFor (30.0));
            run (gate, loud);
        }
        else
        {
            shut (gate);
            gate.setEngaged (false);
        }
        return gate;
    };
    auto buffered = primed();
    auto counted = primed();

    auto zeros = steady (0.0f, silent);
    run (buffered, zeros);
    for (int at = 0; at < silent; at += kBlock)
        counted.processSilence (std::min (kBlock, silent - at));
    CHECK_THAT (counted.gain(), exactly (buffered.gain()));
    CHECK (counted.idle() == buffered.idle());

    // Under the threshold, then over it, engaged: what the two let through
    // also reads the hold and whether each was open.
    buffered.setEngaged (true);
    counted.setEngaged (true);
    auto next = sine (440.0, levelOf (-60.0f), samplesFor (400.0));
    const auto over = sine (440.0, levelOf (-20.0f), samplesFor (100.0));
    next.insert (next.end(), over.begin(), over.end());
    auto fromBuffered = next, fromCounted = next;
    run (buffered, fromBuffered);
    run (counted, fromCounted);
    CHECK_THAT (worstGap (fromCounted, fromBuffered), WithinAbs (0.0, 0.0));
}
