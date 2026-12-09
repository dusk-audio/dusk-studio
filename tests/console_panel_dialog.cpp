#include <catch2/catch_test_macros.hpp>

#include "ui/console/PanelDialog.h"

#include <chrono>
#include <optional>

using namespace duskstudio::console;

namespace
{
enum class Box { mode, input, channel };
using Latch = DropListLatch<Box>;
using Clock = Latch::Clock;
} // namespace

TEST_CASE ("Panel dialog: a plate point lands where the shell drew the plate", "[console][dialog]")
{
    SECTION ("at unit scale the plate's pixels are the shell's, from the area's corner")
    {
        const ChildGeometry plate { 300, 200, 400, 240, 1.0 };
        const ChildGeometry console { 0, 60, 1280, 700, 1.0 };
        CHECK (plateToArea (plate, console, 10, 20) == std::array<int, 2> { 310, 160 });
        CHECK (plateToArea (plate, { 0, 0, 0, 0, 1.0 }, 10, 20) == std::array<int, 2> { 310, 220 });
    }
    SECTION ("at 2x the window's physical pixels halve into the shell's")
    {
        const ChildGeometry plate { 600, 400, 800, 480, 2.0 };
        const ChildGeometry console { 0, 120, 2560, 1400, 2.0 };
        CHECK (plateToArea (plate, console, 10, 20) == std::array<int, 2> { 310, 160 });
    }
    SECTION ("a plate drawn at a zoom of its own keeps its design pixels")
    {
        // A pinned plate at half the shell's zoom: its pixels are worth 1.5 physical ones.
        const ChildGeometry plate { 300, 300, 600, 360, 1.5 };
        const ChildGeometry window { 0, 0, 0, 0, 3.0 };
        CHECK (plateToArea (plate, window, 20, 40) == std::array<int, 2> { 110, 120 });
    }
}

TEST_CASE ("Panel dialog: a box's list toggles, and a press X11 delivers late does not reopen it",
           "[console][dialog]")
{
    Latch latch;
    int closes = 0;
    const auto closeList = [&closes, &latch]
    {
        ++closes;
        latch.closed (Box::mode, false);
    };
    const auto now = Clock::now();

    SECTION ("a press on a box opens its list, and one on the open box closes it")
    {
        CHECK (latch.press (Box::mode, now, closeList) == Box::mode);
        latch.opened (Box::mode);
        CHECK (latch.open() == Box::mode);
        CHECK_FALSE (latch.press (Box::mode, now, closeList).has_value());
        CHECK (closes == 1);
        CHECK_FALSE (latch.open().has_value());
    }
    SECTION ("a press on another box closes the open list and opens its own")
    {
        latch.opened (Box::mode);
        CHECK (latch.press (Box::input, now, closeList) == Box::input);
        CHECK (closes == 1);
    }
    SECTION ("a press elsewhere in the dialog only closes the list")
    {
        latch.opened (Box::mode);
        CHECK_FALSE (latch.press (std::nullopt, now, closeList).has_value());
        CHECK (closes == 1);
    }
    SECTION ("the list closed by the window's own watch just before the press on its box stays closed")
    {
        latch.opened (Box::channel);
        latch.closed (Box::channel, false, now);
        CHECK_FALSE (latch.press (Box::channel, now - std::chrono::milliseconds (10), closeList).has_value());
        CHECK (closes == 0);
        // The latch holds for one press only.
        CHECK (latch.press (Box::channel, now, closeList) == Box::channel);
    }
    SECTION ("a press long after the list closed, a key, or one after a pick opens it again")
    {
        latch.opened (Box::channel);
        latch.closed (Box::channel, false, now);
        CHECK (latch.press (Box::channel, now + std::chrono::milliseconds (400), closeList) == Box::channel);

        latch.opened (Box::channel);
        latch.closed (Box::channel, false, now);
        CHECK (latch.press (Box::channel, std::nullopt, closeList) == Box::channel);

        latch.opened (Box::channel);
        latch.closed (Box::channel, true, now);
        CHECK (latch.press (Box::channel, now, closeList) == Box::channel);
        CHECK (closes == 0);
    }
    SECTION ("a list taken down without saying so costs its box one press, not every one")
    {
        latch.opened (Box::mode);
        const auto unreported = [&closes] { ++closes; };
        CHECK_FALSE (latch.press (Box::mode, now, unreported).has_value());
        CHECK_FALSE (latch.open().has_value());
        CHECK (latch.press (Box::mode, now, unreported) == Box::mode);
        CHECK (closes == 1);
    }
    SECTION ("a list that closes late does not take down the one opened since")
    {
        latch.opened (Box::input);
        latch.closed (Box::mode, false, now);
        CHECK (latch.open() == Box::input);
    }
}
