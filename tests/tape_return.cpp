#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "dsp/TapeReturn.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>

using Catch::Matchers::WithinAbs;
using duskstudio::TapeReturn;

namespace
{
using Signal = std::vector<float>;

constexpr double kRate = 48000.0;
constexpr int kFade = 960; // 20 ms at kRate
constexpr int kBlock = 64;
constexpr int kMaxDelay = 500;

// No sample is zero, and no two stretches are alike.
Signal noise (int length, unsigned seed)
{
    std::mt19937 random (seed);
    Signal signal ((std::size_t) length);
    for (auto& sample : signal)
    {
        const float size = 0.1f + 0.8f * (float) (random() % 10000u) / 10000.0f;
        sample = (random() & 1u) != 0 ? size : -size;
    }
    return signal;
}

Signal sine (int length, double frequency, float level)
{
    Signal signal ((std::size_t) length);
    for (int i = 0; i < length; ++i)
        signal[(std::size_t) i] = level * (float) std::sin (2.0 * 3.14159265358979 * frequency * i / kRate);
    return signal;
}

float at (const Signal& signal, std::int64_t index)
{
    return index >= 0 && index < (std::int64_t) signal.size() ? signal[(std::size_t) index] : 0.0f;
}

double largestStep (const Signal& signal, std::size_t begin, std::size_t end)
{
    double step = 0.0;
    for (std::size_t i = begin + 1; i < end; ++i)
        step = std::max (step, std::abs ((double) signal[i] - signal[i - 1]));
    return step;
}

double loudest (const Signal& signal, std::size_t begin, std::size_t end)
{
    double peak = 0.0;
    for (std::size_t i = begin; i < end; ++i)
        peak = std::max (peak, std::abs ((double) signal[i]));
    return peak;
}

// How far `out` is over [begin, end) from `in` that many samples late.
double worstDelayError (const Signal& out, const Signal& in, int delay, std::size_t begin, std::size_t end)
{
    double worst = 0.0;
    for (std::size_t i = begin; i < end; ++i)
        worst = std::max (worst, std::abs ((double) out[i] - at (in, (std::int64_t) i - delay)));
    return worst;
}

struct Settings
{
    float level = 1.0f;
    int chainDelay = 0;
    int returnDelay = 0;
    bool gated = false;
};

// Runs a TapeReturn the way a strip does. An input that was left empty is a
// null pointer to the unit, and silence where the unit needs a buffer.
struct Player
{
    explicit Player (int maxDelay = kMaxDelay, int maxBlock = kBlock, double rate = kRate)
    {
        unit.prepare (rate, maxBlock, maxDelay);
    }

    static const float* cut (const Signal& signal, int from)
    {
        return signal.empty() ? nullptr : signal.data() + from;
    }

    TapeReturn::Block block (const Settings& settings) const
    {
        return { cut (left, position), cut (right, position),
                 settings.gated ? cut (gate, position) : nullptr, settings.level };
    }

    void step (int count, const Settings& settings)
    {
        const Signal silence ((std::size_t) count, 0.0f);
        const float* inL = chainL.empty() ? silence.data() : cut (chainL, position);
        const float* inR = chainR.empty() ? silence.data() : cut (chainR, position);
        TapeReturn::Output out { inL, inR };
        pushed = unit.push (block (settings), count);
        if (pushed)
            out = unit.mix (inL, inR, settings.chainDelay, settings.returnDelay);
        outL.insert (outL.end(), out.left, out.left + count);
        outR.insert (outR.end(), out.right, out.right + count);
        // std::max passes over a NaN, so the measures above would not see one.
        const auto finite = [] (float sample) { return std::isfinite (sample); };
        if (! std::all_of (out.left, out.left + count, finite) || ! std::all_of (out.right, out.right + count, finite))
            FAIL ("not a number in the block at " << position);
        position += count;
    }

    void run (int count, const Settings& settings, int blockSize = kBlock)
    {
        for (int done = 0; done < count;)
        {
            const int length = std::min (blockSize, count - done);
            step (length, settings);
            done += length;
        }
    }

    TapeReturn unit;
    Signal left, right, chainL, chainR, gate;
    Signal outL, outR;
    int position = 0;
    bool pushed = false;
};

// `length` samples of silence with `sound` laid in at `start`.
Signal placed (int length, const Signal& sound, int start)
{
    Signal signal ((std::size_t) length, 0.0f);
    std::copy (sound.begin(), sound.end(), signal.begin() + start);
    return signal;
}
} // namespace

TEST_CASE ("TapeReturn plays the return exactly its delay late", "[dsp][tape-return]")
{
    static constexpr int kLength = 12000;
    const std::vector<std::vector<int>> patterns { { 64 }, { 1 }, { 37 }, { 1, 64, 7, 33, 2, 63, 19 } };

    for (const int delay : { 0, 1, 37, 63, 64, 65, 333, kMaxDelay })
        for (const auto& pattern : patterns)
        {
            CAPTURE (delay, pattern.size(), pattern.front());
            Player player;
            player.left = noise (kLength, 1);
            player.right = noise (kLength, 2);
            Settings settings;
            settings.returnDelay = delay;
            for (std::size_t i = 0; player.position < kLength; ++i)
                player.step (std::min (pattern[i % pattern.size()], kLength - player.position), settings);

            REQUIRE_THAT (worstDelayError (player.outL, player.left, delay, 0, kLength), WithinAbs (0.0, 1.0e-7));
            REQUIRE_THAT (worstDelayError (player.outR, player.right, delay, 0, kLength), WithinAbs (0.0, 1.0e-7));
        }
}

TEST_CASE ("TapeReturn adds the return to what the chain puts out", "[dsp][tape-return]")
{
    Player player;
    player.left = noise (2048, 1);
    player.right = noise (2048, 2);
    player.chainL = noise (2048, 3);
    player.chainR = noise (2048, 4);
    Settings settings;
    settings.chainDelay = 20;
    settings.returnDelay = 100;
    player.run (2048, settings);

    double worst = 0.0;
    for (int i = 0; i < 2048; ++i)
    {
        worst = std::max (worst, std::abs ((double) at (player.outL, i) - at (player.chainL, i) - at (player.left, i - 100)));
        worst = std::max (worst, std::abs ((double) at (player.outR, i) - at (player.chainR, i) - at (player.right, i - 100)));
    }
    REQUIRE_THAT (worst, WithinAbs (0.0, 1.0e-6));
}

TEST_CASE ("TapeReturn takes a missing side for what it stands for", "[dsp][tape-return]")
{
    Player player;
    Settings settings;
    settings.returnDelay = 90;

    SECTION ("without a right the left plays on both sides")
    {
        player.left = noise (1024, 1);
        player.run (1024, settings);
        REQUIRE_THAT (worstDelayError (player.outL, player.left, 90, 0, 1024), WithinAbs (0.0, 1.0e-7));
        REQUIRE_THAT (worstDelayError (player.outR, player.left, 90, 0, 1024), WithinAbs (0.0, 1.0e-7));
    }
    SECTION ("without a left the return is silent, whatever the right holds")
    {
        player.right = noise (1024, 2);
        player.run (1024, settings);
        REQUIRE_FALSE (player.pushed);
        REQUIRE_THAT (loudest (player.outL, 0, 1024), WithinAbs (0.0, 1.0e-9));
        REQUIRE_THAT (loudest (player.outR, 0, 1024), WithinAbs (0.0, 1.0e-9));
    }
    SECTION ("a take that ends in a missing left still plays to its end")
    {
        const auto take = noise (kBlock * 4, 1);
        player.left = take;
        player.run (kBlock * 4, settings);
        player.left.clear();
        player.run (kBlock * 4, settings);
        REQUIRE_THAT (worstDelayError (player.outL, take, 90, 0, kBlock * 8), WithinAbs (0.0, 1.0e-7));
        REQUIRE_THAT (worstDelayError (player.outR, take, 90, 0, kBlock * 8), WithinAbs (0.0, 1.0e-7));
    }
    SECTION ("sound on the right alone is heard")
    {
        player.left = Signal (1024, 0.0f);
        player.right = noise (1024, 2);
        player.run (1024, settings);
        REQUIRE_THAT (loudest (player.outL, 0, 1024), WithinAbs (0.0, 1.0e-9));
        REQUIRE_THAT (worstDelayError (player.outR, player.right, 90, 0, 1024), WithinAbs (0.0, 1.0e-7));
    }
}

TEST_CASE ("TapeReturn stands aside while the strip plays its chain as it is", "[dsp][tape-return]")
{
    const auto chain = noise (kBlock, 3);
    const TapeReturn::Block idle;

    SECTION ("from the first block on")
    {
        Player player;
        for (int i = 0; i < 10; ++i)
            REQUIRE_FALSE (player.unit.push (idle, kBlock));
        const auto out = player.unit.mix (chain.data(), chain.data() + 1, 0, 100);
        REQUIRE (out.left == chain.data());
        REQUIRE (out.right == chain.data() + 1);
    }
    SECTION ("once the last of the return has come out")
    {
        static constexpr int kDelay = 200;
        Player player;
        const auto take = noise (kBlock, 1);
        player.left = placed (kBlock * 16, take, 0);
        Settings settings;
        settings.returnDelay = kDelay;
        int busy = 0;
        for (int i = 0; i < 16; ++i)
        {
            player.step (kBlock, settings);
            busy += player.pushed ? 1 : 0;
        }
        REQUIRE_FALSE (player.pushed);
        REQUIRE (busy >= (kBlock + kDelay + kBlock - 1) / kBlock);
        REQUIRE_THAT (worstDelayError (player.outL, take, kDelay, 0, kBlock * 16), WithinAbs (0.0, 1.0e-7));
    }
    SECTION ("but not before the chain has put out all it was turned down for")
    {
        Player player;
        player.chainL = player.chainR = Signal (kBlock * 60, 1.0f);
        Settings settings;
        settings.chainDelay = kMaxDelay;
        settings.level = 0.0f;
        player.run (kBlock * 20, settings);
        settings.level = 1.0f;
        int blocks = 0;
        do
        {
            player.step (kBlock, settings);
        } while (player.pushed && ++blocks < 40);
        REQUIRE_FALSE (player.pushed);
        REQUIRE (blocks * kBlock >= kFade - 1 + kMaxDelay);
        REQUIRE_THAT (largestStep (player.outL, 0, player.outL.size()), WithinAbs (0.0, 1.0 / kFade + 1.0e-4));
    }
}

TEST_CASE ("TapeReturn has nothing to do in a block it stood aside for", "[dsp][tape-return]")
{
    // The return has just run out, or the chain has just come back up: the
    // position the last working block ended at is still close behind.
    Player player;
    player.chainL = player.chainR = noise (kBlock * 80, 3);
    Settings settings;
    settings.chainDelay = kMaxDelay;
    settings.returnDelay = 100;

    SECTION ("after a return")
    {
        player.left = placed (kBlock * 80, noise (kBlock, 1), 0);
        player.step (kBlock, settings);
    }
    SECTION ("after a chain that was shut")
    {
        settings.level = 0.0f;
        player.run (kBlock * 20, settings);
        settings.level = 1.0f;
    }

    int blocks = 0;
    do
    {
        player.step (kBlock, settings);
    } while (player.pushed && ++blocks < 40);
    REQUIRE_FALSE (player.pushed);

    CHECK_FALSE (player.unit.sounding());
    CHECK_FALSE (player.unit.chainShut (settings.chainDelay));
    const float* chain = player.chainL.data() + player.position - kBlock;
    const auto out = player.unit.mix (chain, chain, settings.chainDelay, settings.returnDelay);
    CHECK (out.left == chain);
    CHECK (out.right == chain);
}

TEST_CASE ("TapeReturn moves the chain's level over 20 ms where the chain's output is", "[dsp][tape-return]")
{
    for (const int chainDelay : { 0, 1, 100, kMaxDelay })
        for (const int blockSize : { kBlock, 37 })
        {
            CAPTURE (chainDelay, blockSize);
            static constexpr int kDrop = 1000;
            static constexpr int kRise = 4000;
            static constexpr int kEnd = 7000;
            Player player;
            player.chainL = Signal (kEnd, 1.0f);
            player.chainR = Signal (kEnd, -0.5f);
            Settings settings;
            settings.chainDelay = chainDelay;
            player.run (kDrop, settings, blockSize);
            settings.level = 0.25f;
            player.run (kRise - kDrop, settings, blockSize);
            settings.level = 1.0f;
            player.run (kEnd - kRise, settings, blockSize);

            const auto ramp = [] (int samplesIn) { return std::clamp ((double) samplesIn / kFade, 0.0, 1.0); };
            double worst = 0.0;
            for (int i = 0; i < kEnd; ++i)
            {
                const int input = i - chainDelay;
                const double level = 1.0 - 0.75 * ramp (input - kDrop + 1) + 0.75 * ramp (input - kRise + 1);
                worst = std::max (worst, std::abs (at (player.outL, i) - level));
                worst = std::max (worst, std::abs (at (player.outR, i) + 0.5 * level));
            }
            REQUIRE_THAT (worst, WithinAbs (0.0, 1.0e-4));
        }
}

TEST_CASE ("TapeReturn leaves the return alone when the chain is turned down", "[dsp][tape-return]")
{
    Player player;
    player.left = noise (4096, 1);
    player.chainL = player.chainR = noise (4096, 3);
    Settings settings;
    settings.level = 0.0f;
    settings.chainDelay = 30;
    settings.returnDelay = 70;
    player.run (4096, settings);
    REQUIRE_THAT (worstDelayError (player.outL, player.left, 70, 0, 4096), WithinAbs (0.0, 1.0e-7));
}

TEST_CASE ("TapeReturn's gate opens the chain sample by sample", "[dsp][tape-return]")
{
    static constexpr int kLength = 3000;
    static constexpr int kChainDelay = 90;
    for (const float level : { 0.0f, 0.4f, 1.0f })
    {
        CAPTURE (level);
        Player player;
        player.chainL = Signal (kLength, 1.0f);
        player.chainR = Signal (kLength, 0.5f);
        player.gate.resize (kLength);
        for (int i = 0; i < kLength; ++i)
            player.gate[(std::size_t) i] = 0.5f - 0.5f * (float) std::cos (0.013 * i);
        Settings settings;
        settings.level = level;
        settings.gated = true;
        settings.chainDelay = kChainDelay;
        player.run (kLength, settings, 53);

        double worst = 0.0;
        for (int i = kChainDelay; i < kLength; ++i)
        {
            const double gate = player.gate[(std::size_t) (i - kChainDelay)];
            const double expected = gate + (1.0 - gate) * level;
            worst = std::max (worst, std::abs (at (player.outL, i) - expected));
            worst = std::max (worst, std::abs (at (player.outR, i) - 0.5 * expected));
        }
        REQUIRE_THAT (worst, WithinAbs (0.0, 1.0e-6));
    }
}

TEST_CASE ("TapeReturn lets out all the chain was opened for after the gate has gone", "[dsp][tape-return]")
{
    static constexpr int kGated = kBlock * 20;
    static constexpr int kEnd = kBlock * 60;
    static constexpr int kChainDelay = 200;
    Player player;
    player.gate = Signal (kGated, 1.0f);
    player.chainL = player.chainR = Signal (kEnd, 1.0f);
    Settings settings;
    settings.level = 0.0f;
    settings.gated = true;
    settings.chainDelay = kChainDelay;
    player.run (kGated, settings);
    settings.gated = false;
    player.run (kEnd - kGated, settings);
    for (int i = 0; i < kGated + kChainDelay; ++i)
        REQUIRE_THAT (at (player.outL, i), WithinAbs (1.0, 1.0e-6));
    REQUIRE_THAT (player.outL.back(), WithinAbs (0.0, 1.0e-6));
}

TEST_CASE ("TapeReturn hears the chain at its level again after an open gate has gone", "[dsp][tape-return]")
{
    static constexpr int kGated = kBlock * 20;
    static constexpr int kSettled = kGated + kBlock * 40;
    static constexpr int kEnd = kSettled + kBlock * 40;
    Player player;
    player.gate = Signal (kGated, 1.0f);
    player.chainL = player.chainR = Signal (kEnd, 1.0f);
    Settings settings;
    settings.level = 0.0f;
    settings.gated = true;
    player.run (kGated, settings);
    settings.level = 1.0f;
    settings.gated = false;
    player.run (kSettled - kGated, settings);
    REQUIRE_THAT (player.outL.back(), WithinAbs (1.0, 1.0e-6));

    SECTION ("and turns it down from there over 20 ms")
    {
        settings.level = 0.0f;
        player.run (kEnd - kSettled, settings);
        REQUIRE_THAT (player.outL.back(), WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (largestStep (player.outL, kSettled - 1, kEnd), WithinAbs (1.0 / kFade, 1.0e-4));
    }
    SECTION ("and holds it when the return begins to sound")
    {
        player.left = placed (kEnd, Signal (kEnd - kSettled, 0.25f), kSettled);
        player.run (kEnd - kSettled, settings);
        double worst = 0.0;
        for (int i = kSettled; i < kEnd; ++i)
            worst = std::max (worst, std::abs ((double) at (player.outL, i) - 1.25));
        REQUIRE_THAT (worst, WithinAbs (0.0, 1.0e-6));
    }
}

TEST_CASE ("TapeReturn crosses to another delay over 20 ms while it sounds", "[dsp][tape-return]")
{
    static constexpr int kMove = kBlock * 40;
    static constexpr int kEnd = kMove + kFade + kBlock * 20;
    struct Move { int from, to; };
    for (const auto move : { Move { 0, kMaxDelay }, Move { kMaxDelay, 0 }, Move { 100, 101 }, Move { 300, 120 } })
    {
        CAPTURE (move.from, move.to);
        Player player;
        player.left = sine (kEnd, 220.0, 0.8f);
        Settings settings;
        settings.returnDelay = move.from;
        player.run (kMove, settings);
        settings.returnDelay = move.to;
        player.run (kEnd - kMove, settings);

        REQUIRE_THAT (worstDelayError (player.outL, player.left, move.from, 0, kMove), WithinAbs (0.0, 1.0e-7));
        REQUIRE_THAT (worstDelayError (player.outL, player.left, move.to, kMove + kFade, kEnd), WithinAbs (0.0, 1.0e-7));

        double worst = 0.0;
        for (int i = 0; i < kFade; ++i)
        {
            const double in = (double) (i + 1) / kFade;
            const double expected = (1.0 - in) * at (player.left, kMove + i - move.from)
                                  + in * at (player.left, kMove + i - move.to);
            worst = std::max (worst, std::abs (at (player.outL, kMove + i) - expected));
        }
        REQUIRE_THAT (worst, WithinAbs (0.0, 1.0e-6));

        // The two readings are at most twice the peak apart, and the crossing
        // spreads that over the fade.
        const double own = largestStep (player.left, 0, kEnd);
        REQUIRE (largestStep (player.outL, kMove - 1, kEnd) <= own + 2.0 * 0.8 / kFade + 1.0e-6);
    }
}

TEST_CASE ("TapeReturn finishes one crossing before it starts the next", "[dsp][tape-return]")
{
    static constexpr int kMove = kBlock * 20;
    static constexpr int kEnd = kMove + kBlock * 60;
    Player player;
    player.left = sine (kEnd, 220.0, 0.8f);
    Settings settings;
    settings.returnDelay = 50;
    player.run (kMove, settings);
    settings.returnDelay = 400;
    player.run (kBlock * 3, settings);
    settings.returnDelay = 200;
    player.run (kEnd - kMove - kBlock * 3, settings);

    const double own = largestStep (player.left, 0, kEnd);
    REQUIRE (largestStep (player.outL, kMove - 1, kEnd) <= own + 2.0 * 0.8 / kFade + 1.0e-6);
    REQUIRE_THAT (worstDelayError (player.outL, player.left, 200, kMove + 2 * kFade + kBlock, kEnd),
                  WithinAbs (0.0, 1.0e-7));
}

TEST_CASE ("TapeReturn takes another delay at once while it is silent", "[dsp][tape-return]")
{
    static constexpr int kSecond = kBlock * 20;
    static constexpr int kEnd = kBlock * 40;
    struct Move { int from, to; };
    for (const auto move : { Move { 0, 400 }, Move { 400, 0 }, Move { 90, 130 } })
    {
        CAPTURE (move.from, move.to);
        Player player;
        const auto sound = noise (kBlock * 5, 1);
        player.left = placed (kEnd, sound, 0);
        const auto second = placed (kEnd, noise (kBlock * 5, 2), kSecond);
        for (std::size_t i = kSecond; i < kEnd; ++i)
            player.left[i] = second[i];
        Settings settings;
        settings.returnDelay = move.from;
        player.run (kSecond, settings);
        settings.returnDelay = move.to;
        player.run (kEnd - kSecond, settings);
        REQUIRE_THAT (worstDelayError (player.outL, second, move.to, kSecond, kEnd), WithinAbs (0.0, 1.0e-7));
    }
}

TEST_CASE ("TapeReturn never plays again what has come out when its delay grows", "[dsp][tape-return]")
{
    // The take is over within the first block, and still in the ring at the
    // longer delay when that one is asked for.
    static constexpr int kEnd = kBlock * 60;
    static constexpr int kFirst = 40;
    const auto sound = noise (kFirst, 1);

    SECTION ("in silence")
    {
        Player player;
        player.left = placed (kEnd, sound, 0);
        Settings settings;
        settings.returnDelay = 10;
        player.run (kBlock * 3, settings);
        settings.returnDelay = kMaxDelay;
        player.run (kEnd - kBlock * 3, settings);
        REQUIRE_THAT (loudest (player.outL, kBlock * 3, kEnd), WithinAbs (0.0, 1.0e-9));
    }
    SECTION ("in silence, with the chain turned down so that every block is taken in")
    {
        Player player;
        player.left = placed (kEnd, sound, 0);
        Settings settings;
        settings.level = 0.0f;
        settings.returnDelay = 10;
        player.run (kBlock * 3, settings);
        settings.returnDelay = kMaxDelay;
        player.run (kEnd - kBlock * 3, settings);
        REQUIRE_THAT (loudest (player.outL, kBlock * 3, kEnd), WithinAbs (0.0, 1.0e-9));
    }
    SECTION ("under a sound that begins with the longer delay")
    {
        Player player;
        const auto next = placed (kEnd, noise (kEnd - kBlock * 3, 2), kBlock * 3);
        player.left = next;
        std::copy (sound.begin(), sound.end(), player.left.begin());
        Settings settings;
        settings.returnDelay = 10;
        player.run (kBlock * 3, settings);
        settings.returnDelay = kMaxDelay;
        player.run (kEnd - kBlock * 3, settings);
        REQUIRE_THAT (worstDelayError (player.outL, next, kMaxDelay, kBlock * 3, kEnd), WithinAbs (0.0, 1.0e-7));
    }
    SECTION ("while the next sound crosses to the longer delay")
    {
        Player player;
        const auto next = placed (kEnd, noise (kEnd - kBlock * 3, 2), kBlock * 3);
        player.left = next;
        std::copy (sound.begin(), sound.end(), player.left.begin());
        Settings settings;
        settings.returnDelay = 10;
        player.run (kBlock * 4, settings);
        settings.returnDelay = kMaxDelay;
        player.run (kEnd - kBlock * 4, settings);
        double worst = 0.0;
        for (int i = 0; i < kFade; ++i)
        {
            const int t = kBlock * 4 + i;
            const double in = (double) (i + 1) / kFade;
            const double expected = (1.0 - in) * at (next, t - 10) + in * at (next, t - kMaxDelay);
            worst = std::max (worst, std::abs (at (player.outL, t) - expected));
        }
        REQUIRE_THAT (worst, WithinAbs (0.0, 1.0e-6));
        REQUIRE_THAT (worstDelayError (player.outL, next, kMaxDelay, kBlock * 4 + kFade, kEnd), WithinAbs (0.0, 1.0e-7));
    }
    SECTION ("after clear")
    {
        Player player;
        const auto next = placed (kEnd, noise (kEnd - kBlock * 3, 2), kBlock * 3);
        player.left = next;
        std::fill (player.left.begin(), player.left.begin() + kBlock * 3, 0.7f);
        Settings settings;
        settings.returnDelay = 10;
        player.run (kBlock * 3, settings);
        player.unit.clear();
        player.run (kBlock * 2, settings);
        settings.returnDelay = kMaxDelay;
        player.run (kEnd - kBlock * 5, settings);
        double worst = 0.0;
        for (int i = 0; i < kFade; ++i)
        {
            const int t = kBlock * 5 + i;
            const double in = (double) (i + 1) / kFade;
            const double expected = (1.0 - in) * at (next, t - 10) + in * at (next, t - kMaxDelay);
            worst = std::max (worst, std::abs (at (player.outL, t) - expected));
        }
        REQUIRE_THAT (worst, WithinAbs (0.0, 1.0e-6));
    }
}

TEST_CASE ("TapeReturn drops what it holds when it is cleared", "[dsp][tape-return]")
{
    static constexpr int kCut = kBlock * 10;
    static constexpr int kEnd = kBlock * 40;
    Player player;
    player.left = Signal (kEnd, 0.0f);
    std::fill (player.left.begin(), player.left.begin() + kCut, 0.5f);
    player.chainL = player.chainR = Signal (kEnd, 1.0f);
    Settings settings;
    settings.returnDelay = 300;
    settings.chainDelay = 200;

    SECTION ("the held return is not heard")
    {
        player.run (kCut, settings);
        REQUIRE (player.unit.sounding());
        player.unit.clear();
        player.run (kEnd - kCut, settings);
        REQUIRE_THAT (worstDelayError (player.outL, player.chainL, 0, kCut, kEnd), WithinAbs (0.0, 1.0e-7));
    }
    SECTION ("the next block's level stands at once, for the chain's output still on its way too")
    {
        player.run (kCut, settings);
        player.unit.clear();
        settings.level = 0.25f;
        player.run (kEnd - kCut, settings);
        double worst = 0.0;
        for (std::size_t i = kCut; i < kEnd; ++i)
            worst = std::max (worst, std::abs (player.outL[i] - 0.25));
        REQUIRE_THAT (worst, WithinAbs (0.0, 1.0e-6));
    }
    SECTION ("a level that was moving is dropped with it")
    {
        player.run (kCut - kBlock, settings);
        settings.level = 0.0f;
        player.run (kBlock, settings);
        player.unit.clear();
        settings.level = 1.0f;
        player.run (kEnd - kCut, settings);
        REQUIRE_THAT (worstDelayError (player.outL, player.chainL, 0, kCut, kEnd), WithinAbs (0.0, 1.0e-7));
        REQUIRE_FALSE (player.pushed);
    }
}

TEST_CASE ("TapeReturn starts empty each time it is prepared", "[dsp][tape-return]")
{
    Player player;
    player.left = Signal (kBlock * 40, 0.0f);
    std::fill (player.left.begin(), player.left.begin() + kBlock * 10, 0.5f);
    player.chainL = player.chainR = Signal (kBlock * 40, 1.0f);
    Settings settings;
    settings.returnDelay = kMaxDelay;
    settings.level = 0.0f;
    player.run (kBlock * 10, settings);
    player.unit.prepare (kRate, kBlock, kMaxDelay);
    settings.level = 1.0f;
    player.run (kBlock * 30, settings);
    REQUIRE_THAT (worstDelayError (player.outL, player.chainL, 0, kBlock * 10, kBlock * 40), WithinAbs (0.0, 1.0e-7));
}

TEST_CASE ("TapeReturn gives each reader its own delay", "[dsp][tape-return]")
{
    static constexpr int kMove = kBlock * 20;
    static constexpr int kEnd = kMove + kFade + kBlock * 20;
    Player player;
    player.left = noise (kEnd, 1);
    player.right = noise (kEnd, 2);
    player.chainL = player.chainR = Signal (kEnd, 0.0f);
    Signal stripL (kEnd, 0.0f), stripR (kEnd, 0.0f), busL (kEnd, 0.0f), busR (kEnd, 0.0f);
    Settings settings;
    settings.returnDelay = 400;
    // Only the strip's key moves.
    for (int from = 0; from < kEnd; from += kBlock)
    {
        player.step (kBlock, settings);
        REQUIRE (player.pushed);
        player.unit.addTo (TapeReturn::StripKey, stripL.data() + from, stripR.data() + from, from < kMove ? 40 : 90);
        player.unit.addTo (TapeReturn::BusKey, busL.data() + from, busR.data() + from, 250);
    }

    REQUIRE_THAT (worstDelayError (player.outL, player.left, 400, 0, kEnd), WithinAbs (0.0, 1.0e-7));
    REQUIRE_THAT (worstDelayError (player.outR, player.right, 400, 0, kEnd), WithinAbs (0.0, 1.0e-7));
    REQUIRE_THAT (worstDelayError (busL, player.left, 250, 0, kEnd), WithinAbs (0.0, 1.0e-7));
    REQUIRE_THAT (worstDelayError (busR, player.right, 250, 0, kEnd), WithinAbs (0.0, 1.0e-7));
    REQUIRE_THAT (worstDelayError (stripL, player.left, 40, 0, kMove), WithinAbs (0.0, 1.0e-7));
    REQUIRE_THAT (worstDelayError (stripR, player.right, 90, kMove + kFade, kEnd), WithinAbs (0.0, 1.0e-7));
}

TEST_CASE ("TapeReturn adds a key's return to what the key already holds", "[dsp][tape-return]")
{
    Player player;
    player.left = noise (kBlock, 1);
    Settings settings;
    player.step (kBlock, settings);
    Signal left (kBlock, 0.25f), right (kBlock, -0.25f);
    player.unit.addTo (TapeReturn::StripKey, left.data(), right.data(), 0);
    for (int i = 0; i < kBlock; ++i)
    {
        REQUIRE_THAT (at (left, i), WithinAbs (0.25 + at (player.left, i), 1.0e-6));
        REQUIRE_THAT (at (right, i), WithinAbs (-0.25 + at (player.left, i), 1.0e-6));
    }
}

TEST_CASE ("TapeReturn says a block sounds until the last of the return is out", "[dsp][tape-return]")
{
    static constexpr int kDelay = 200;
    static constexpr int kStart = kBlock * 4;
    static constexpr int kEnd = kBlock * 20;
    Player player;
    player.left = placed (kEnd, noise (kBlock * 2, 1), kStart);
    Settings settings;
    // Turned down, so that a block is taken in whether or not it sounds.
    settings.level = 0.0f;
    settings.returnDelay = kDelay;
    for (int from = 0; from < kEnd; from += kBlock)
    {
        CAPTURE (from);
        const bool would = player.unit.wouldSound (player.block (settings), kBlock);
        player.step (kBlock, settings);
        REQUIRE (player.pushed);
        REQUIRE (player.unit.sounding() == would);
        if (! would)
            REQUIRE_THAT (loudest (player.outL, (std::size_t) from, (std::size_t) (from + kBlock)), WithinAbs (0.0, 1.0e-9));
        // It reports from the block the take comes in with, before its delay
        // has brought any of it out.
        REQUIRE (would == (from >= kStart && from <= kStart + 2 * kBlock + kDelay));
    }
}

TEST_CASE ("TapeReturn says the chain is shut only once its output is", "[dsp][tape-return]")
{
    static constexpr int kChainDelay = 150;
    static constexpr int kDrop = kBlock * 4;
    static constexpr int kEnd = kBlock * 60;
    Player player;
    player.chainL = player.chainR = Signal (kEnd, 1.0f);
    Settings settings;
    settings.chainDelay = kChainDelay;
    int shutAt = -1, wouldAt = -1;
    for (int from = 0; from < kEnd; from += kBlock)
    {
        CAPTURE (from);
        settings.level = from < kDrop ? 1.0f : 0.0f;
        const bool would = player.unit.wouldShut (player.block (settings));
        player.step (kBlock, settings);
        const bool shut = player.pushed && player.unit.chainShut (kChainDelay);
        if (would) REQUIRE (shut);
        if (shut)
            REQUIRE_THAT (loudest (player.outL, (std::size_t) from, (std::size_t) (from + kBlock)), WithinAbs (0.0, 1.0e-9));
        if (shut && shutAt < 0) shutAt = from;
        if (would && wouldAt < 0) wouldAt = from;
    }
    // The first block that starts with the ramp's end behind the chain's delay,
    // and for the forecast behind the longest one.
    const auto blockFrom = [] (int sample) { return (sample + kBlock - 1) / kBlock * kBlock; };
    REQUIRE (shutAt == blockFrom (kDrop + kFade - 1 + kChainDelay));
    REQUIRE (wouldAt == blockFrom (kDrop + kFade - 1 + kMaxDelay));

    SECTION ("an open gate or a level to come is not shut")
    {
        const Signal open (kBlock, 1.0f);
        REQUIRE_FALSE (player.unit.wouldShut ({ nullptr, nullptr, open.data(), 0.0f }));
        REQUIRE_FALSE (player.unit.wouldShut ({ nullptr, nullptr, nullptr, 0.5f }));
        REQUIRE (player.unit.push ({ nullptr, nullptr, open.data(), 0.0f }, kBlock));
        REQUIRE_FALSE (player.unit.chainShut (0));
        REQUIRE_FALSE (player.unit.chainShut (kMaxDelay));
    }
    SECTION ("a cleared return is shut from the first block at no level")
    {
        settings.level = 1.0f;
        player.position = 0;
        player.step (kBlock, settings);
        player.unit.clear();
        const TapeReturn::Block shut { nullptr, nullptr, nullptr, 0.0f };
        REQUIRE (player.unit.wouldShut (shut));
        REQUIRE (player.unit.push (shut, kBlock));
        REQUIRE (player.unit.chainShut (kMaxDelay));
    }
}

TEST_CASE ("TapeReturn keeps a delay it cannot serve within its range", "[dsp][tape-return]")
{
    static constexpr int kLength = 4096;
    static constexpr int kDrop = 1024;
    struct Asked { int delay, served; };
    for (const auto asked : { Asked { kMaxDelay + 1, kMaxDelay }, Asked { std::numeric_limits<int>::max(), kMaxDelay },
                              Asked { -1, 0 }, Asked { std::numeric_limits<int>::min(), 0 } })
    {
        CAPTURE (asked.delay);
        Player player;
        player.left = noise (kLength, 1);
        Settings settings;
        settings.returnDelay = asked.delay;
        player.run (kLength, settings);
        REQUIRE_THAT (worstDelayError (player.outL, player.left, asked.served, 0, kLength), WithinAbs (0.0, 1.0e-7));

        Player chain;
        chain.chainL = chain.chainR = Signal (kLength, 1.0f);
        settings.chainDelay = asked.delay;
        chain.run (kDrop, settings);
        settings.level = 0.0f;
        chain.run (kLength - kDrop, settings);
        REQUIRE_THAT (at (chain.outL, kDrop + asked.served - 1), WithinAbs (1.0, 1.0e-6));
        REQUIRE (at (chain.outL, kDrop + asked.served) < 1.0f - 0.5f / kFade);
    }

    SECTION ("a unit prepared for none plays without one")
    {
        Player player (-5);
        player.left = noise (kLength, 1);
        Settings settings;
        settings.returnDelay = 20;
        player.run (kLength, settings);
        REQUIRE_THAT (worstDelayError (player.outL, player.left, 0, 0, kLength), WithinAbs (0.0, 1.0e-7));
    }
}

TEST_CASE ("TapeReturn steps the level where the chain gets another source", "[dsp][tape-return]")
{
    static constexpr int kChange = kBlock * 10;
    static constexpr int kEnd = kBlock * 40;
    static constexpr int kChainDelay = 150;
    for (const bool shuts : { true, false })
    {
        CAPTURE (shuts);
        Player player;
        player.chainL = player.chainR = Signal (kEnd, 1.0f);
        Settings settings;
        settings.chainDelay = kChainDelay;
        settings.level = shuts ? 1.0f : 0.0f;
        player.run (kChange, settings);
        settings.level = shuts ? 0.0f : 1.0f;
        auto block = player.block (settings);
        block.chainChanged = true;
        const float* chain = player.chainL.data();
        REQUIRE (player.unit.push (block, kBlock));
        const auto out = player.unit.mix (chain, chain, kChainDelay, 0);
        player.outL.insert (player.outL.end(), out.left, out.left + kBlock);
        player.position += kBlock;
        player.run (kEnd - kChange - kBlock, settings);

        double worst = 0.0;
        for (int i = 0; i < kEnd; ++i)
        {
            const bool before = i < kChange + kChainDelay;
            worst = std::max (worst, std::abs (at (player.outL, i) - (before == shuts ? 1.0 : 0.0)));
        }
        REQUIRE_THAT (worst, WithinAbs (0.0, 1.0e-6));
    }
}

TEST_CASE ("TapeReturn moves from no level after a block nobody heard", "[dsp][tape-return]")
{
    static constexpr int kUnheard = kBlock * 10;
    static constexpr int kEnd = kBlock * 30;
    Player player;
    player.left = placed (kEnd, noise (kBlock * 3, 1), kUnheard - kBlock);
    player.chainL = player.chainR = Signal (kEnd, 1.0f);
    Settings settings;
    settings.chainDelay = 200;
    settings.returnDelay = 300;
    player.run (kUnheard, settings);
    player.unit.restartLevel();
    settings.level = 0.0f;
    player.run (kEnd - kUnheard, settings);

    // The return it holds goes on, and what the chain still holds is shut out.
    REQUIRE_THAT (worstDelayError (player.outL, player.left, 300, kUnheard, kEnd), WithinAbs (0.0, 1.0e-7));
}

TEST_CASE ("TapeReturn plays alone beside a chain that puts nothing out", "[dsp][tape-return]")
{
    for (const float level : { 0.0f, 1.0f })
    {
        CAPTURE (level);
        TapeReturn unit;
        unit.prepare (kRate, kBlock, kMaxDelay);
        const auto take = noise (kBlock, 1);
        REQUIRE (unit.push ({ take.data(), nullptr, nullptr, level }, kBlock));
        const auto out = unit.mix (nullptr, nullptr, 0, 0);
        for (int i = 0; i < kBlock; ++i)
        {
            REQUIRE_THAT (out.left[i], WithinAbs (at (take, i), 1.0e-7));
            REQUIRE_THAT (out.right[i], WithinAbs (at (take, i), 1.0e-7));
        }
    }
}

TEST_CASE ("A key read again after blocks without it comes in at its delay, where the mix is",
           "[dsp][tape-return]")
{
    static constexpr int kStops = kBlock * 10;
    static constexpr int kResumes = kBlock * 20;
    static constexpr int kEnd = kBlock * 40;
    Player player;
    player.left = noise (kEnd, 1);
    Settings settings;
    settings.returnDelay = 400;
    Signal keyL (kEnd, 0.0f), keyR (kEnd, 0.0f);
    for (int from = 0; from < kEnd; from += kBlock)
    {
        player.step (kBlock, settings);
        if (from < kStops || from >= kResumes)
            player.unit.addTo (TapeReturn::StripKey, keyL.data() + from, keyR.data() + from, from < kStops ? 40 : 250);
    }
    REQUIRE_THAT (worstDelayError (keyL, player.left, 40, 0, kStops), WithinAbs (0.0, 1.0e-7));
    REQUIRE_THAT (worstDelayError (keyL, player.left, 250, kResumes, kEnd), WithinAbs (0.0, 1.0e-7));
}

namespace
{
// What a TapeReturn is to do, worked out one sample at a time from everything
// it was ever given.
struct Reference
{
    struct Tap { int delay = 0, next = 0, fadeLeft = 0; std::int64_t from = 0, readTo = 0; };

    Reference (int fadeLength, int longest) : fade (fadeLength), maxDelay (longest) {}

    void clear()
    {
        for (auto& tap : taps) { tap.fadeLeft = 0; tap.from = tap.readTo = now(); }
        soundEnd = soundBefore = kNever;
        fresh = true;
    }

    // The unit stood aside for the block just pushed, so no reader missed it.
    void standAside()
    {
        for (auto& tap : taps)
            if (tap.readTo == blockStart) tap.readTo = now();
    }

    static bool reaches (const Tap& tap, std::int64_t sound, std::int64_t at)
    {
        const int reach = tap.fadeLeft > 0 ? std::max (tap.delay, tap.next) : tap.delay;
        return sound > tap.from && sound >= at - reach;
    }

    void push (const TapeReturn::Block& block, int count)
    {
        blockStart = now();
        if (! fresh && ! block.chainChanged && block.chainGate == nullptr
            && std::abs (level - gate.back()) > 1.0e-7)
        {
            level = target = gate.back();
            rampLeft = 0;
        }
        if (fresh || block.chainChanged)
        {
            level = target = block.chainLevel;
            rampLeft = 0;
        }
        else if (std::abs (target - block.chainLevel) > 1.0e-9)
        {
            target = block.chainLevel;
            rampLeft = fade;
        }
        bool silent = true;
        for (int i = 0; i < count; ++i)
        {
            const float l = block.left != nullptr ? block.left[i] : 0.0f;
            const float r = block.left != nullptr && block.right != nullptr ? block.right[i] : l;
            left.push_back (l);
            right.push_back (r);
            silent = silent && std::abs (l) <= 0.0f && std::abs (r) <= 0.0f;
            if (rampLeft > 0) level += (target - level) / rampLeft--;
            const double open = block.chainGate != nullptr ? block.chainGate[i] : 0.0;
            gate.push_back (open + (1.0 - open) * level);
            if (fresh)
            {
                gateFrom = blockStart;
                gateBefore = open + (1.0 - open) * target;
                fresh = false;
            }
        }
        soundBefore = soundEnd;
        if (! silent) soundEnd = now();
    }

    double gateAt (std::int64_t t, int chainDelay) const
    {
        const auto position = t - std::clamp (chainDelay, 0, maxDelay);
        return position < gateFrom ? gateBefore : gate[(std::size_t) position];
    }

    // The return a reader hears over the block just pushed.
    void read (std::size_t reader, int wanted, std::vector<double>& outL, std::vector<double>& outR)
    {
        auto& tap = taps[reader];
        wanted = std::clamp (wanted, 0, maxDelay);
        const bool skipped = tap.readTo != blockStart;
        tap.readTo = now();
        if (skipped && reaches (taps[TapeReturn::Mix], soundBefore, blockStart))
            tap = { wanted, wanted, 0, taps[TapeReturn::Mix].from, now() };
        else if (skipped || ! reaches (tap, soundBefore, blockStart))
            tap = { wanted, wanted, 0, blockStart, now() };
        else if (tap.fadeLeft == 0 && wanted != tap.delay)
        {
            tap.next = wanted;
            tap.fadeLeft = fade;
        }
        outL.clear();
        outR.clear();
        for (auto t = blockStart; t < now(); ++t)
        {
            const auto held = [&] (const Signal& signal, int delay)
            {
                return t - delay < tap.from ? 0.0 : (double) signal[(std::size_t) (t - delay)];
            };
            double in = 0.0;
            if (tap.fadeLeft > 0) in = (double) (fade - tap.fadeLeft + 1) / fade;
            outL.push_back ((1.0 - in) * held (left, tap.delay) + in * held (left, tap.next));
            outR.push_back ((1.0 - in) * held (right, tap.delay) + in * held (right, tap.next));
            if (tap.fadeLeft > 0 && --tap.fadeLeft == 0) tap.delay = tap.next;
        }
    }

    std::int64_t now() const { return (std::int64_t) left.size(); }

    static constexpr std::int64_t kNever = -1000000000;
    int fade, maxDelay;
    Signal left, right;
    std::vector<double> gate;
    double level = 1.0, target = 1.0, gateBefore = 1.0;
    int rampLeft = 0;
    std::int64_t gateFrom = 0, blockStart = 0, soundEnd = kNever, soundBefore = kNever;
    Tap taps[TapeReturn::NumReaders];
    bool fresh = true;
};
} // namespace

TEST_CASE ("TapeReturn matches a sample by sample reference whatever it is given", "[dsp][tape-return]")
{
    static constexpr double kSlowRate = 2000.0;
    static constexpr int kSlowFade = 40;
    static constexpr int kLongest = 200;
    static constexpr int kBlocks = 2500;

    for (const unsigned seed : { 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u })
    {
        CAPTURE (seed);
        std::mt19937 random (seed);
        const auto below = [&random] (int limit) { return (int) (random() % (unsigned) limit); };
        const auto value = [&below] { return (float) (below (2001) - 1000) / 1000.0f; };

        TapeReturn unit;
        unit.prepare (kSlowRate, kBlock, kLongest);
        Reference reference (kSlowFade, kLongest);

        Signal left (kBlock), right (kBlock), chainL (kBlock), chainR (kBlock), gate (kBlock);
        Signal key[2][2];
        std::vector<double> wantL, wantR;
        bool sounds = false, gated = false;
        bool keyRead[2] = { true, true };
        float level = 1.0f, gateValue = 0.0f, gateTarget = 0.0f;
        int delays[TapeReturn::NumReaders] = { 60, 20, 40 };
        int chainDelay = 60;
        int aside = 0, taken = 0, clears = 0;
        double worst = 0.0;
        int disagreements = 0;

        for (int n = 0; n < kBlocks; ++n)
        {
            const int count = below (4) == 0 ? kBlock : 1 + below (kBlock);
            if (below (12) == 0) sounds = ! sounds;
            if (below (25) == 0) level = (float) below (3) * 0.5f;
            if (below (60) == 0) level = 1.0f;
            if (below (30) == 0)
            {
                delays[TapeReturn::Mix] = below (8) == 0 ? kLongest + below (100) : below (kLongest + 1);
                delays[TapeReturn::BusKey] = below (std::min (delays[TapeReturn::Mix], kLongest) + 1);
                delays[TapeReturn::StripKey] = below (delays[TapeReturn::BusKey] + 1) - (below (8) == 0 ? 1000 : 0);
            }
            if (below (40) == 0) chainDelay = below (kLongest + 20) - 10;
            if (below (80) == 0)
            {
                unit.clear();
                reference.clear();
                ++clears;
            }
            if (below (80) == 0)
            {
                unit.restartLevel();
                reference.fresh = true;
            }
            if (below (20) == 0) gated = ! gated;
            for (auto& read : keyRead)
                if (below (30) == 0) read = ! read;

            for (int i = 0; i < count; ++i)
            {
                const auto s = (std::size_t) i;
                const bool gap = ! sounds || (i > 40 && count % 3 == 0);
                left[s] = gap ? 0.0f : value();
                right[s] = gap ? 0.0f : value();
                chainL[s] = value();
                chainR[s] = value();
                if (below (60) == 0) gateTarget = (float) below (5) * 0.25f;
                gateValue += std::clamp (gateTarget - gateValue, -0.0625f, 0.0625f);
                gate[s] = gateValue;
            }
            const TapeReturn::Block block { sounds || below (2) == 0 ? left.data() : nullptr,
                                            below (3) == 0 ? nullptr : right.data(),
                                            gated ? gate.data() : nullptr, level, below (60) == 0 };

            const bool wouldSound = unit.wouldSound (block, count);
            const bool wouldShut = unit.wouldShut (block);
            const bool pushed = unit.push (block, count);
            reference.push (block, count);
            if (! pushed)
            {
                reference.standAside();
                ++aside;
                if (wouldSound || wouldShut) ++disagreements;
                for (auto t = reference.blockStart; t < reference.now(); ++t)
                {
                    worst = std::max (worst, std::abs (reference.gateAt (t, chainDelay) - 1.0));
                    worst = std::max (worst, std::abs ((double) reference.left[(std::size_t) t]));
                    worst = std::max (worst, std::abs ((double) reference.right[(std::size_t) t]));
                }
                continue;
            }
            ++taken;

            const bool sounding = unit.sounding();
            const bool shut = unit.chainShut (chainDelay);
            if (sounding != wouldSound || (wouldShut && ! shut)) ++disagreements;

            const std::size_t keys[2] = { TapeReturn::StripKey, TapeReturn::BusKey };
            for (std::size_t k = 0; k < 2; ++k)
            {
                if (! keyRead[k]) continue;
                for (auto& side : key[k]) side.assign ((std::size_t) count, 0.0f);
                unit.addTo ((TapeReturn::Reader) keys[k], key[k][0].data(), key[k][1].data(), delays[keys[k]]);
                reference.read (keys[k], delays[keys[k]], wantL, wantR);
                for (std::size_t i = 0; i < (std::size_t) count; ++i)
                {
                    worst = std::max (worst, std::abs (key[k][0][i] - wantL[i]));
                    worst = std::max (worst, std::abs (key[k][1][i] - wantR[i]));
                }
            }

            const auto out = unit.mix (chainL.data(), chainR.data(), chainDelay, delays[TapeReturn::Mix]);
            reference.read (TapeReturn::Mix, delays[TapeReturn::Mix], wantL, wantR);
            for (int i = 0; i < count; ++i)
            {
                const auto s = (std::size_t) i;
                const double open = reference.gateAt (reference.blockStart + i, chainDelay);
                if (shut && open > 1.0e-9) ++disagreements;
                if (! sounding && std::abs (wantL[s]) + std::abs (wantR[s]) > 1.0e-9) ++disagreements;
                worst = std::max (worst, std::abs (out.left[i] - (chainL[s] * open + wantL[s])));
                worst = std::max (worst, std::abs (out.right[i] - (chainR[s] * open + wantR[s])));
            }
        }

        REQUIRE (disagreements == 0);
        REQUIRE_THAT (worst, WithinAbs (0.0, 1.0e-4));
        // All of it was exercised.
        REQUIRE (aside > 100);
        REQUIRE (taken > 1000);
        REQUIRE (clears > 10);
    }
}
