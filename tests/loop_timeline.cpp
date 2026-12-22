#include <catch2/catch_test_macros.hpp>

#include "engine/LoopTimeline.h"

#include <cstdint>
#include <limits>
#include <vector>

namespace
{
using duskstudio::LoopTimelineSpan;

std::vector<LoopTimelineSpan> collectSpans (std::int64_t blockStart,
                                            int numSamples,
                                            bool loopEnabled,
                                            std::int64_t loopStart,
                                            std::int64_t loopEnd)
{
    std::vector<LoopTimelineSpan> spans;
    duskstudio::forEachLoopTimelineSpan (
        blockStart, numSamples, loopEnabled, loopStart, loopEnd,
        [&spans] (const LoopTimelineSpan& span) { spans.push_back (span); });
    return spans;
}

void requireSpan (const LoopTimelineSpan& span,
                  std::int64_t timelineStart,
                  int bufferOffset,
                  int length,
                  bool wrappedBefore)
{
    REQUIRE (span.timelineStart == timelineStart);
    REQUIRE (span.bufferOffset == bufferOffset);
    REQUIRE (span.length == length);
    REQUIRE (span.wrappedBefore == wrappedBefore);
}
} // namespace

TEST_CASE ("LoopTimeline emits one linear span when looping is disabled or invalid",
           "[loop][timeline]")
{
    const auto disabled = collectSpans (75, 32, false, 100, 200);
    REQUIRE (disabled.size() == 1);
    requireSpan (disabled[0], 75, 0, 32, false);

    const auto empty = collectSpans (75, 32, true, 100, 100);
    REQUIRE (empty.size() == 1);
    requireSpan (empty[0], 75, 0, 32, false);

    const auto inverted = collectSpans (75, 32, true, 200, 100);
    REQUIRE (inverted.size() == 1);
    requireSpan (inverted[0], 75, 0, 32, false);
}

TEST_CASE ("LoopTimeline splits a block exactly at an in-block seam",
           "[loop][timeline]")
{
    const auto endingAtSeam = collectSpans (180, 20, true, 100, 200);
    REQUIRE (endingAtSeam.size() == 1);
    requireSpan (endingAtSeam[0], 180, 0, 20, false);

    const auto spans = collectSpans (180, 40, true, 100, 200);

    REQUIRE (spans.size() == 2);
    requireSpan (spans[0], 180, 0, 20, false);
    requireSpan (spans[1], 100, 20, 20, true);
}

TEST_CASE ("LoopTimeline keeps count-in before loop start linear until loop end",
           "[loop][timeline]")
{
    const auto spans = collectSpans (50, 180, true, 100, 200);

    REQUIRE (spans.size() == 2);
    requireSpan (spans[0], 50, 0, 150, false);
    requireSpan (spans[1], 100, 150, 30, true);
}

TEST_CASE ("LoopTimeline normalizes starts at and beyond loop end",
           "[loop][timeline]")
{
    const auto atEnd = collectSpans (200, 10, true, 100, 200);
    REQUIRE (atEnd.size() == 1);
    requireSpan (atEnd[0], 100, 0, 10, true);

    const auto beyond = collectSpans (455, 10, true, 100, 200);
    REQUIRE (beyond.size() == 1);
    requireSpan (beyond[0], 155, 0, 10, true);

    const auto exactCycles = collectSpans (500, 10, true, 100, 200);
    REQUIRE (exactCycles.size() == 1);
    requireSpan (exactCycles[0], 100, 0, 10, true);

    const auto farBeyond = collectSpans (
        std::numeric_limits<std::int64_t>::max(), 10, true, 100, 200);
    REQUIRE (farBeyond.size() == 1);
    requireSpan (farBeyond[0], 107, 0, 10, true);
}

TEST_CASE ("LoopTimeline emits every wrap when one host block spans many loops",
           "[loop][timeline]")
{
    const auto spans = collectSpans (12, 10, true, 10, 13);

    REQUIRE (spans.size() == 4);
    requireSpan (spans[0], 12, 0, 1, false);
    requireSpan (spans[1], 10, 1, 3, true);
    requireSpan (spans[2], 10, 4, 3, true);
    requireSpan (spans[3], 10, 7, 3, true);
}

TEST_CASE ("LoopTimeline exposes every reset reservation at the supported block limit",
           "[loop][timeline][midi-reset]")
{
    constexpr int blockSize = 8192;
    constexpr int loopLength = 128;
    const auto spans = collectSpans (loopLength, blockSize,
                                     true, 0, loopLength);

    REQUIRE (spans.size() == blockSize / loopLength);
    for (const auto& span : spans)
        REQUIRE (span.wrappedBefore);
}

TEST_CASE ("LoopTimeline handles negative timeline positions without signed overflow",
           "[loop][timeline]")
{
    const auto crossing = collectSpans (-120, 40, true, -200, -100);
    REQUIRE (crossing.size() == 2);
    requireSpan (crossing[0], -120, 0, 20, false);
    requireSpan (crossing[1], -200, 20, 20, true);

    const auto nearMinimum = collectSpans (
        std::numeric_limits<std::int64_t>::min(), 10, true, -200, -100);
    REQUIRE (nearMinimum.size() == 1);
    requireSpan (nearMinimum[0], std::numeric_limits<std::int64_t>::min(),
                 0, 10, false);
}

TEST_CASE ("LoopTimeline does not call back for an empty block",
           "[loop][timeline]")
{
    int callbacks = 0;
    duskstudio::forEachLoopTimelineSpan (
        180, 0, true, 100, 200,
        [&callbacks] (const LoopTimelineSpan&) { ++callbacks; });

    REQUIRE (callbacks == 0);
}

namespace
{
struct Part
{
    LoopTimelineSpan span;
    bool inside = false;
};

std::vector<Part> collectParts (const LoopTimelineSpan& span, std::int64_t from, std::int64_t to)
{
    std::vector<Part> parts;
    duskstudio::forEachPartAround (span, from, to, [&parts] (const LoopTimelineSpan& part, bool inside)
    {
        parts.push_back ({ part, inside });
    });
    return parts;
}

void requirePart (const Part& part, bool inside, std::int64_t timelineStart, int bufferOffset, int length,
                  bool wrappedBefore)
{
    REQUIRE (part.inside == inside);
    requireSpan (part.span, timelineStart, bufferOffset, length, wrappedBefore);
}
} // namespace

TEST_CASE ("A span is cut into the parts before, inside and after a range", "[loop][timeline]")
{
    const LoopTimelineSpan span { 1000, 40, 100, false };

    SECTION ("the range lies within the span")
    {
        const auto parts = collectParts (span, 1010, 1070);
        REQUIRE (parts.size() == 3);
        requirePart (parts[0], false, 1000, 40, 10, false);
        requirePart (parts[1], true, 1010, 50, 60, false);
        requirePart (parts[2], false, 1070, 110, 30, false);
    }
    SECTION ("the range starts before the span or with it")
    {
        for (const std::int64_t from : { 500, 999, 1000 })
        {
            CAPTURE (from);
            const auto parts = collectParts (span, from, 1001);
            REQUIRE (parts.size() == 2);
            requirePart (parts[0], true, 1000, 40, 1, false);
            requirePart (parts[1], false, 1001, 41, 99, false);
        }
    }
    SECTION ("the range ends after the span or with it")
    {
        for (const std::int64_t to : { 1100, 1101, 5000 })
        {
            CAPTURE (to);
            const auto parts = collectParts (span, 1099, to);
            REQUIRE (parts.size() == 2);
            requirePart (parts[0], false, 1000, 40, 99, false);
            requirePart (parts[1], true, 1099, 139, 1, false);
        }
    }
    SECTION ("the range covers the span")
    {
        for (const std::int64_t margin : { 0, 1, 700 })
        {
            CAPTURE (margin);
            const auto parts = collectParts (span, 1000 - margin, 1100 + margin);
            REQUIRE (parts.size() == 1);
            requirePart (parts[0], true, 1000, 40, 100, false);
        }
    }
    SECTION ("the range misses the span")
    {
        for (const std::int64_t from : { 100, 950, 1100, 1101, 9000 })
        {
            CAPTURE (from);
            const auto parts = collectParts (span, from, from + 50);
            REQUIRE (parts.size() == 1);
            requirePart (parts[0], false, 1000, 40, 100, false);
        }
    }
}

TEST_CASE ("An empty or reversed range has nothing of a span inside it", "[loop][timeline]")
{
    const LoopTimelineSpan span { 1000, 40, 100, true };
    for (const std::int64_t from : { 900, 1000, 1050, 1100, 1200 })
        for (const std::int64_t to : { from, from - 1, from - 400 })
        {
            CAPTURE (from, to);
            const auto parts = collectParts (span, from, to);
            REQUIRE (parts.size() == 1);
            requirePart (parts[0], false, 1000, 40, 100, true);
        }
}

TEST_CASE ("A span is cut around a range that reaches the ends of the timeline", "[loop][timeline]")
{
    static constexpr auto kFirst = std::numeric_limits<std::int64_t>::min();
    static constexpr auto kLast = std::numeric_limits<std::int64_t>::max();
    const LoopTimelineSpan span { 1000, 0, 100, false };

    const auto open = collectParts (span, 1030, kLast);
    REQUIRE (open.size() == 2);
    requirePart (open[0], false, 1000, 0, 30, false);
    requirePart (open[1], true, 1030, 30, 70, false);

    const auto all = collectParts (span, kFirst, kLast);
    REQUIRE (all.size() == 1);
    requirePart (all[0], true, 1000, 0, 100, false);

    const auto none = collectParts (span, kLast, kLast);
    REQUIRE (none.size() == 1);
    requirePart (none[0], false, 1000, 0, 100, false);

    const auto lowest = collectParts ({ kFirst, 0, 100, false }, kFirst + 40, kLast);
    REQUIRE (lowest.size() == 2);
    requirePart (lowest[0], false, kFirst, 0, 40, false);
    requirePart (lowest[1], true, kFirst + 40, 40, 60, false);

    const auto highest = collectParts ({ kLast - 100, 0, 100, false }, kFirst, kLast - 60);
    REQUIRE (highest.size() == 2);
    requirePart (highest[0], true, kLast - 100, 0, 40, false);
    requirePart (highest[1], false, kLast - 60, 40, 60, false);
}

TEST_CASE ("Only the first part of a span that follows a wrap follows it too", "[loop][timeline]")
{
    const LoopTimelineSpan span { -50, 10, 100, true };

    const auto before = collectParts (span, -20, 20);
    REQUIRE (before.size() == 3);
    requirePart (before[0], false, -50, 10, 30, true);
    requirePart (before[1], true, -20, 40, 40, false);
    requirePart (before[2], false, 20, 80, 30, false);

    const auto inside = collectParts (span, -50, 0);
    REQUIRE (inside.size() == 2);
    requirePart (inside[0], true, -50, 10, 50, true);
    requirePart (inside[1], false, 0, 60, 50, false);
}

TEST_CASE ("An empty span has no parts", "[loop][timeline]")
{
    REQUIRE (collectParts ({ 1000, 40, 0, true }, 900, 1100).empty());
    REQUIRE (collectParts ({ 1000, 40, 0, true }, 1000, 1000).empty());
}
