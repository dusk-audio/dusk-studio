#pragma once

#include "../foundation/MenuModel.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

// Where each row of an open context menu sits, in design pixels. The native view
// draws and hit-tests from these numbers, and so does the panel that stands in for
// it when a window cannot carry a native child.
namespace duskstudio::contextmenu
{
using Items = std::vector<dusk::MenuItem>;

inline constexpr int kRowHeight = 32;
inline constexpr int kSeparatorHeight = 10;
inline constexpr int kHeaderHeight = 26;
inline constexpr int kPad = 6;
inline constexpr int kTextX = 28;
inline constexpr int kSwatchSize = 14;
inline constexpr int kSwatchColumn = 22;
inline constexpr int kTrailing = 36;
inline constexpr int kMinWidth = 160;
inline constexpr int kMaxWidth = 480;
inline constexpr int kMinHeight = 40;
inline constexpr float kTextSize = 16.0f;
inline constexpr float kHeaderTextSize = 14.0f;

inline int rowHeight (const dusk::MenuItem& item) noexcept
{
    switch (item.kind)
    {
        case dusk::MenuItem::Kind::separator: return kSeparatorHeight;
        case dusk::MenuItem::Kind::header:    return kHeaderHeight;
        case dusk::MenuItem::Kind::item:
        case dusk::MenuItem::Kind::submenu:   break;
    }
    return kRowHeight;
}

inline int height (const Items& items) noexcept
{
    int total = kPad * 2;
    for (const auto& item : items)
        total += rowHeight (item);
    return std::max (kMinHeight, total);
}

inline int rowTop (const Items& items, int index) noexcept
{
    int y = kPad;
    for (int i = 0; i < index && i < static_cast<int> (items.size()); ++i)
        y += rowHeight (items[static_cast<std::size_t> (i)]);
    return y;
}

struct Placement
{
    int y = 0;
    int height = 0;
};

// Where a menu `height` tall goes, top to bottom, in a window `windowHeight` tall: below
// `top` where it fits, otherwise above. A menu opened at a point goes above the point,
// sliding down to the window's top edge where it must. A list dropped from a box
// (`bottomAbove` given, the box's top) goes above the box, and where it fits neither
// way it takes the roomier side, shortened to it, and scrolls, so it never covers the
// box it came from.
inline Placement place (int top, std::optional<int> bottomAbove, int height, int windowHeight) noexcept
{
    static constexpr int margin = 8;
    const int roomBelow = windowHeight - margin - top;
    if (height <= roomBelow)
        return { std::max (margin, top), height };
    if (! bottomAbove.has_value())
        return { std::max (margin, top - height), height };
    const int roomAbove = *bottomAbove - margin;
    if (height <= roomAbove)
        return { *bottomAbove - height, height };
    if (roomBelow >= roomAbove)
        return { top, std::max (kMinHeight, roomBelow) };
    const int shortened = std::max (kMinHeight, roomAbove);
    return { std::max (margin, *bottomAbove - shortened), shortened };
}

// Where a row's top is drawn in a level scrolled by `scrolled` design pixels.
inline int shownRowTop (const Items& items, int index, float scrolled) noexcept
{
    return rowTop (items, index) - static_cast<int> (std::lround (scrolled));
}

// -1 above the first row, below the last and in the padding.
inline int rowAt (const Items& items, int y) noexcept
{
    int top = kPad;
    for (int i = 0; i < static_cast<int> (items.size()); ++i)
    {
        const int bottom = top + rowHeight (items[static_cast<std::size_t> (i)]);
        if (y >= top && y < bottom)
            return i;
        top = bottom;
    }
    return -1;
}

inline int shownRowAt (const Items& items, int y, float scrolled) noexcept
{
    return rowAt (items, y + static_cast<int> (std::lround (scrolled)));
}

// Without a child window there is no wheel handler. Moving along either
// padded edge scrolls an item at a time, leaving the row centres stable.
inline bool scrollAtEdge (const Items& items, int visibleHeight, int y, float& scrolled) noexcept
{
    if (y >= kPad && y < visibleHeight - kPad) return false;
    const int limit = std::max (0, height (items) - visibleHeight);
    const int current = static_cast<int> (std::lround (scrolled));
    const int target = std::clamp (current + (y < kPad ? -kRowHeight : kRowHeight), 0, limit);
    scrolled = static_cast<float> (target);
    return current != target;
}

// An item or a submenu the user can pick; headers and separators never are.
inline bool choosable (const dusk::MenuItem& item) noexcept
{
    return item.enabled && (item.kind == dusk::MenuItem::Kind::item
                            || item.kind == dusk::MenuItem::Kind::submenu);
}

inline bool hasSwatch (const Items& items) noexcept
{
    return std::any_of (items.begin(), items.end(), [] (const dusk::MenuItem& item)
                        { return item.kind == dusk::MenuItem::Kind::item && item.colour != 0; });
}

inline int textX (const Items& items) noexcept
{
    return hasSwatch (items) ? kTextX + kSwatchColumn : kTextX;
}

inline int width (const Items& items, int widestText) noexcept
{
    return std::clamp (widestText + textX (items) + kTrailing, kMinWidth, kMaxWidth);
}

// The next choosable row from `from` in `direction` (+1 down, -1 up), wrapping round.
// From -1, down starts at the first row and up at the last. -1 when nothing is.
inline int step (const Items& items, int from, int direction) noexcept
{
    const int count = static_cast<int> (items.size());
    if (count == 0 || direction == 0)
        return -1;
    int at = from < 0 || from >= count ? (direction > 0 ? -1 : count) : from;
    for (int tried = 0; tried < count; ++tried)
    {
        at = ((at + direction) % count + count) % count;
        if (choosable (items[static_cast<std::size_t> (at)]))
            return at;
    }
    return -1;
}

// The first choosable row reading `text`, or -1.
inline int find (const Items& items, const std::string& text) noexcept
{
    for (int i = 0; i < static_cast<int> (items.size()); ++i)
        if (choosable (items[static_cast<std::size_t> (i)]) && items[static_cast<std::size_t> (i)].text == text)
            return i;
    return -1;
}
} // namespace duskstudio::contextmenu
