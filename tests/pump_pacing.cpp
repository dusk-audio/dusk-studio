#include <catch2/catch_test_macros.hpp>

#include "ui/imgui/PumpPacing.h"

#include <chrono>

using duskstudio::imgui::nextPumpAfter;
using duskstudio::imgui::pumpDue;
using std::chrono::milliseconds;

TEST_CASE ("an embedded view shares the message thread with the shell", "[ui][pacing]")
{
    const auto started = std::chrono::steady_clock::time_point {} + milliseconds (1000);
    const auto pumpAfter = [started] (int frameMs, int intervalMs)
    {
        const auto finished = started + milliseconds (frameMs);
        return nextPumpAfter (started, finished, intervalMs) - finished;
    };

    SECTION ("a frame within the interval waits for nothing")
    {
        CHECK (pumpAfter (0, 16) == milliseconds (0));
        CHECK (pumpAfter (16, 16) == milliseconds (0));
    }

    SECTION ("a slower frame leaves the thread its overrun")
    {
        CHECK (pumpAfter (17, 16) == milliseconds (1));
        CHECK (pumpAfter (40, 16) == milliseconds (24));
    }

    SECTION ("a stalled frame counts for no more than 100 ms")
    {
        CHECK (pumpAfter (100, 16) == milliseconds (84));
        CHECK (pumpAfter (5000, 16) == milliseconds (84));
    }

    SECTION ("the shell dispatches a queued modifier and click before a due child pump")
    {
        const auto due = started + pumpAfter (40, 16);
        CHECK_FALSE (pumpDue (started, due, false, false));
        CHECK_FALSE (pumpDue (due, due, false, true));
        CHECK (pumpDue (due, due, false, false));
        CHECK (pumpDue (started, due, true, true));
    }
}
