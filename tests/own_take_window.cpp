#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/OwnTakeWindow.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>

using Catch::Matchers::WithinAbs;
using duskstudio::LoopTimelineSpan;
using duskstudio::OwnTakeWindow;

namespace
{
constexpr int kFade = OwnTakeWindow::kFadeSamples;
constexpr int kBlock = 256;
constexpr std::int64_t kForever = std::numeric_limits<std::int64_t>::max();
constexpr double kTolerance = 1.0e-6;

struct Range { std::int64_t start, end; };
struct Loop { std::int64_t start, end; };

// Rolls a recording and keeps the gain of every sample it played.
struct Recording
{
    explicit Recording (Range captured, int maxBlock = kBlock) : range (captured)
    {
        window.prepare (maxBlock);
    }

    void block (int count, const Loop* loop = nullptr)
    {
        window.beginBlock();
        duskstudio::forEachLoopTimelineSpan (playhead, count, loop != nullptr,
                                             loop != nullptr ? loop->start : 0, loop != nullptr ? loop->end : 0,
                                             [&] (const LoopTimelineSpan& span)
        {
            window.cover (span, range.start, range.end);
            for (int i = 0; i < span.length; ++i)
                timeline.push_back (span.timelineStart + i);
        });
        gains.insert (gains.end(), window.gain(), window.gain() + count);
        playhead += count;
        if (loop != nullptr)
            while (playhead >= loop->end)
                playhead -= loop->end - loop->start;
    }

    void run (int count, int blockSize = kBlock, const Loop* loop = nullptr)
    {
        for (int done = 0; done < count; done += blockSize)
            block (std::min (blockSize, count - done), loop);
    }

    double at (std::int64_t sample) const { return gains[(std::size_t) sample]; }

    OwnTakeWindow window;
    Range range;
    std::int64_t playhead = 0;
    std::vector<float> gains;
    std::vector<std::int64_t> timeline;
};

double fadeGain (int position)
{
    return 0.5 - 0.5 * std::cos (3.14159265358979 * position / kFade);
}

double largestStep (const std::vector<float>& gains)
{
    double step = 0.0;
    for (std::size_t i = 1; i < gains.size(); ++i)
        step = std::max (step, std::abs ((double) gains[i] - gains[i - 1]));
    return step;
}

// The steepest the fade itself gets from one sample to the next.
const double kSteepest = fadeGain (kFade / 2 + 1) - fadeGain (kFade / 2) + 1.0e-6;
} // namespace

TEST_CASE ("OwnTakeWindow fades the take out from the punch-in sample and back in from the punch-out sample",
           "[engine][own-take-window]")
{
    for (const int blockSize : { kBlock, 100, 64, 7, 1 })
    {
        CAPTURE (blockSize);
        Recording recording ({ 1000, 2000 });
        recording.run (3000, blockSize);

        for (std::int64_t i = 0; i < 1000; ++i)
            REQUIRE_THAT (recording.at (i), WithinAbs (1.0, kTolerance));
        REQUIRE (recording.at (1000) < 1.0);
        for (int i = 0; i < kFade; ++i)
            REQUIRE_THAT (recording.at (1000 + i), WithinAbs (fadeGain (kFade - 1 - i), kTolerance));
        for (std::int64_t i = 1000 + kFade; i < 2000; ++i)
            REQUIRE_THAT (recording.at (i), WithinAbs (0.0, kTolerance));
        REQUIRE (recording.at (2000) > 0.0);
        for (int i = 0; i < kFade; ++i)
            REQUIRE_THAT (recording.at (2000 + i), WithinAbs (fadeGain (i + 1), kTolerance));
        for (std::int64_t i = 2000 + kFade; i < 3000; ++i)
            REQUIRE_THAT (recording.at (i), WithinAbs (1.0, kTolerance));
    }
}

TEST_CASE ("OwnTakeWindow fades on the punch samples when they start or end a block",
           "[engine][own-take-window]")
{
    for (const std::int64_t punchIn : { 256, 257, 511, 512 })
    {
        CAPTURE (punchIn);
        Recording recording ({ punchIn, punchIn + 256 });
        recording.run (1280);
        REQUIRE_THAT (recording.at (punchIn - 1), WithinAbs (1.0, kTolerance));
        REQUIRE_THAT (recording.at (punchIn), WithinAbs (fadeGain (kFade - 1), kTolerance));
        REQUIRE_THAT (recording.at (punchIn + kFade), WithinAbs (0.0, kTolerance));
        REQUIRE_THAT (recording.at (punchIn + 255), WithinAbs (0.0, kTolerance));
        REQUIRE_THAT (recording.at (punchIn + 256), WithinAbs (fadeGain (1), kTolerance));
        REQUIRE_THAT (recording.at (punchIn + 256 + kFade), WithinAbs (1.0, kTolerance));
    }
}

TEST_CASE ("OwnTakeWindow plays a whole short range inside one block", "[engine][own-take-window]")
{
    Recording recording ({ 50, 150 }, 512);
    recording.block (512);
    REQUIRE_THAT (recording.at (49), WithinAbs (1.0, kTolerance));
    REQUIRE_THAT (recording.at (50 + kFade), WithinAbs (0.0, kTolerance));
    REQUIRE_THAT (recording.at (149), WithinAbs (0.0, kTolerance));
    REQUIRE_THAT (recording.at (150 + kFade), WithinAbs (1.0, kTolerance));
    REQUIRE_THAT (recording.at (511), WithinAbs (1.0, kTolerance));
    REQUIRE (recording.window.heard());
    REQUIRE_FALSE (recording.window.whole());
}

TEST_CASE ("OwnTakeWindow turns back without a step in a range shorter than its fade",
           "[engine][own-take-window]")
{
    for (const int length : { 1, 10, kFade - 1 })
        for (const int blockSize : { kBlock, 5 })
        {
            CAPTURE (length, blockSize);
            Recording recording ({ 300, 300 + length });
            recording.run (800, blockSize);
            REQUIRE_THAT (recording.at (299), WithinAbs (1.0, kTolerance));
            REQUIRE_THAT (recording.at (300 + length - 1), WithinAbs (fadeGain (kFade - length), kTolerance));
            REQUIRE_THAT (recording.at (300 + length), WithinAbs (fadeGain (kFade - length + 1), kTolerance));
            REQUIRE_THAT (recording.at (300 + 2 * length - 1), WithinAbs (1.0, kTolerance));
            REQUIRE_THAT (recording.at (300 + 2 * length), WithinAbs (1.0, kTolerance));
            REQUIRE (largestStep (recording.gains) <= kSteepest);
        }
}

TEST_CASE ("OwnTakeWindow follows a loop that wraps inside a block", "[engine][own-take-window]")
{
    static constexpr Loop kLoop { 1000, 2000 };
    const auto roll = [] (Range range)
    {
        Recording recording (range);
        recording.playhead = kLoop.start;
        recording.run (4000, 230, &kLoop);
        return recording;
    };

    SECTION ("range at the loop's start")
    {
        const auto recording = roll ({ 1000, 1300 });
        // Nothing was played before the first pass, so it starts silent.
        REQUIRE_THAT (recording.at (0), WithinAbs (0.0, kTolerance));
        REQUIRE_THAT (recording.at (300), WithinAbs (fadeGain (1), kTolerance));
        for (const int pass : { 1, 2, 3 })
        {
            CAPTURE (pass);
            const auto start = (std::int64_t) pass * 1000;
            REQUIRE (recording.timeline[(std::size_t) start] == kLoop.start);
            REQUIRE_THAT (recording.at (start - 1), WithinAbs (1.0, kTolerance));
            REQUIRE_THAT (recording.at (start), WithinAbs (fadeGain (kFade - 1), kTolerance));
            REQUIRE_THAT (recording.at (start + kFade), WithinAbs (0.0, kTolerance));
            REQUIRE_THAT (recording.at (start + 299), WithinAbs (0.0, kTolerance));
            REQUIRE_THAT (recording.at (start + 300), WithinAbs (fadeGain (1), kTolerance));
            REQUIRE_THAT (recording.at (start + 300 + kFade), WithinAbs (1.0, kTolerance));
        }
    }
    SECTION ("range at the loop's end")
    {
        const auto recording = roll ({ 1700, 2000 });
        for (const int pass : { 1, 2, 3 })
        {
            CAPTURE (pass);
            const auto start = (std::int64_t) pass * 1000;
            REQUIRE_THAT (recording.at (start - 301), WithinAbs (1.0, kTolerance));
            REQUIRE_THAT (recording.at (start - 300), WithinAbs (fadeGain (kFade - 1), kTolerance));
            REQUIRE_THAT (recording.at (start - 1), WithinAbs (0.0, kTolerance));
            REQUIRE_THAT (recording.at (start), WithinAbs (fadeGain (1), kTolerance));
            REQUIRE_THAT (recording.at (start + kFade), WithinAbs (1.0, kTolerance));
        }
    }
    SECTION ("range in the loop's middle")
    {
        const auto recording = roll ({ 1400, 1600 });
        for (const int pass : { 0, 1, 2, 3 })
        {
            CAPTURE (pass);
            const auto start = (std::int64_t) pass * 1000;
            REQUIRE_THAT (recording.at (start), WithinAbs (1.0, kTolerance));
            REQUIRE_THAT (recording.at (start + 399), WithinAbs (1.0, kTolerance));
            REQUIRE_THAT (recording.at (start + 400), WithinAbs (fadeGain (kFade - 1), kTolerance));
            REQUIRE_THAT (recording.at (start + 599), WithinAbs (0.0, kTolerance));
            REQUIRE_THAT (recording.at (start + 600), WithinAbs (fadeGain (1), kTolerance));
            REQUIRE_THAT (recording.at (start + 999), WithinAbs (1.0, kTolerance));
        }
    }
    SECTION ("range of the whole loop")
    {
        const auto recording = roll ({ 1000, 2000 });
        for (std::int64_t i = 0; i < 4000; ++i)
            REQUIRE_THAT (recording.at (i), WithinAbs (0.0, kTolerance));
    }
}

TEST_CASE ("OwnTakeWindow keeps its fade going over a loop shorter than a block", "[engine][own-take-window]")
{
    static constexpr Loop kLoop { 0, 30 };
    Recording recording ({ 0, 20 });
    recording.window.play();
    recording.run (2000, kBlock, &kLoop);
    REQUIRE (largestStep (recording.gains) <= kSteepest);
    // Twenty samples down for every ten up.
    REQUIRE (recording.timeline[1969] == 19);
    REQUIRE_THAT (recording.at (1969), WithinAbs (0.0, kTolerance));
    REQUIRE_THAT (recording.at (1979), WithinAbs (fadeGain (10), kTolerance));
}

TEST_CASE ("OwnTakeWindow starts a recording from what the transport did before it", "[engine][own-take-window]")
{
    SECTION ("from a stop inside the range the take is silent at once")
    {
        Recording recording ({ 0, kForever });
        recording.window.play();
        recording.window.stop();
        recording.block (kBlock);
        for (int i = 0; i < kBlock; ++i)
            REQUIRE_THAT (recording.at (i), WithinAbs (0.0, kTolerance));
        REQUIRE_FALSE (recording.window.heard());
        REQUIRE_FALSE (recording.window.whole());
    }
    SECTION ("from a stop before the range the take is at full level at once")
    {
        Recording recording ({ 1000, 2000 });
        recording.window.stop();
        recording.block (kBlock);
        REQUIRE_THAT (recording.at (0), WithinAbs (1.0, kTolerance));
        REQUIRE (recording.window.whole());
    }
    SECTION ("from playback the take fades out")
    {
        Recording recording ({ 0, kForever });
        recording.window.stop();
        recording.window.play();
        recording.block (kBlock);
        for (int i = 0; i < kFade; ++i)
            REQUIRE_THAT (recording.at (i), WithinAbs (fadeGain (kFade - 1 - i), kTolerance));
        REQUIRE_THAT (recording.at (kFade), WithinAbs (0.0, kTolerance));
        REQUIRE (recording.window.heard());
    }
    SECTION ("a stop inside the range is forgotten by the next recording")
    {
        Recording recording ({ 0, 1000 });
        recording.block (kBlock);
        recording.window.stop();
        recording.playhead = 1000;
        recording.block (kBlock);
        REQUIRE_THAT (recording.at (kBlock), WithinAbs (1.0, kTolerance));
        REQUIRE (recording.window.whole());
    }
}

TEST_CASE ("OwnTakeWindow says whether a block is heard and whether it is whole", "[engine][own-take-window]")
{
    Recording recording ({ 512, 1024 });
    struct Expected { bool heard, whole; };
    const Expected blocks[] = { { true, true }, { true, true },    // before
                                { true, false }, { false, false }, // fading out, silent
                                { true, false }, { true, true } }; // fading in, after
    for (const auto& expected : blocks)
    {
        CAPTURE (recording.playhead);
        recording.block (kBlock);
        REQUIRE (recording.window.heard() == expected.heard);
        REQUIRE (recording.window.whole() == expected.whole);
    }
}

TEST_CASE ("OwnTakeWindow leaves the take alone when nothing is captured", "[engine][own-take-window]")
{
    for (const Range range : { Range { 100, 100 }, Range { 200, 100 }, Range { kForever, kForever } })
    {
        CAPTURE (range.start, range.end);
        Recording recording (range);
        for (int i = 0; i < 4; ++i)
        {
            recording.block (kBlock);
            REQUIRE (recording.window.heard());
            REQUIRE (recording.window.whole());
        }
        for (const float gain : recording.gains)
            REQUIRE_THAT (gain, WithinAbs (1.0, kTolerance));
    }
}

TEST_CASE ("OwnTakeWindow moves one step of its fade a sample whatever the blocks and loops are",
           "[engine][own-take-window]")
{
    for (const unsigned seed : { 1u, 2u, 3u, 4u })
    {
        CAPTURE (seed);
        std::mt19937 random (seed);
        const auto below = [&random] (int limit) { return (int) (random() % (unsigned) limit); };
        double worst = 0.0;
        int wrong = 0;
        for (int take = 0; take < 60; ++take)
        {
            const Loop loop { below (300), 300 + below (700) };
            const auto start = (std::int64_t) below (1000);
            Recording recording ({ start, start + below (400) - 20 });
            const bool looped = below (3) != 0;
            const bool played = below (2) == 0;
            if (played) recording.window.play();

            int position = kFade;
            for (int n = 0; n < 40; ++n)
            {
                const auto first = recording.gains.size();
                recording.block (1 + below (kBlock), looped ? &loop : nullptr);
                double lowest = 1.0, highest = 0.0;
                for (auto i = first; i < recording.gains.size(); ++i)
                {
                    const auto sample = recording.timeline[i];
                    const bool captured = sample >= recording.range.start && sample < recording.range.end;
                    if (i == 0 && ! played) position = captured ? 0 : kFade;
                    position = std::clamp (position + (captured ? -1 : 1), 0, kFade);
                    worst = std::max (worst, std::abs (recording.gains[i] - fadeGain (position)));
                    lowest = std::min (lowest, (double) recording.gains[i]);
                    highest = std::max (highest, (double) recording.gains[i]);
                }
                if (! recording.window.heard() && highest > 0.0) ++wrong;
                if (recording.window.whole() && lowest < 1.0) ++wrong;
            }
        }
        REQUIRE_THAT (worst, WithinAbs (0.0, kTolerance));
        REQUIRE (wrong == 0);
    }
}
