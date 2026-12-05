#pragma once

#include <algorithm>

// An integer rectangle in design pixels. Each operation reproduces JUCE's
// Rectangle<int> exactly, clamping and rounding included, so a layout ported
// from a JUCE component lands on the same pixels.
namespace duskstudio::console
{
struct Rect
{
    int x = 0, y = 0, w = 0, h = 0;

    constexpr int right() const noexcept { return x + w; }
    constexpr int bottom() const noexcept { return y + h; }
    constexpr int centreX() const noexcept { return x + w / 2; }
    constexpr int centreY() const noexcept { return y + h / 2; }
    constexpr bool isEmpty() const noexcept { return w <= 0 || h <= 0; }
    bool operator== (const Rect& o) const noexcept { return x == o.x && y == o.y && w == o.w && h == o.h; }
    bool operator!= (const Rect& o) const noexcept { return ! (*this == o); }

    constexpr Rect expanded (int dx, int dy) const noexcept
    {
        return { x - dx, y - dy, std::max (0, w + dx * 2), std::max (0, h + dy * 2) };
    }
    constexpr Rect reduced (int dx, int dy) const noexcept { return expanded (-dx, -dy); }
    constexpr Rect reduced (int d) const noexcept { return reduced (d, d); }
    void reduce (int dx, int dy) noexcept { *this = reduced (dx, dy); }

    Rect removeFromTop (int amount) noexcept
    {
        const Rect r { x, y, w, std::min (amount, h) };
        y += r.h;
        h -= r.h;
        return r;
    }
    Rect removeFromLeft (int amount) noexcept
    {
        const Rect r { x, y, std::min (amount, w), h };
        x += r.w;
        w -= r.w;
        return r;
    }
    Rect removeFromRight (int amount) noexcept
    {
        amount = std::min (amount, w);
        const Rect r { x + w - amount, y, amount, h };
        w -= amount;
        return r;
    }
    Rect removeFromBottom (int amount) noexcept
    {
        amount = std::min (amount, h);
        const Rect r { x, y + h - amount, w, amount };
        h -= amount;
        return r;
    }

    constexpr Rect withX (int nx) const noexcept { return { nx, y, w, h }; }
    constexpr Rect withY (int ny) const noexcept { return { x, ny, w, h }; }
    constexpr Rect withWidth (int nw) const noexcept { return { x, y, std::max (0, nw), h }; }
    constexpr Rect withHeight (int nh) const noexcept { return { x, y, w, std::max (0, nh) }; }
    constexpr Rect withLeft (int left) const noexcept { return { left, y, std::max (0, x + w - left), h }; }
    constexpr Rect withRight (int r) const noexcept { return { std::min (x, r), y, std::max (0, r - x), h }; }
    constexpr Rect withTop (int top) const noexcept { return { x, top, w, std::max (0, y + h - top) }; }
    constexpr Rect withBottom (int b) const noexcept { return { x, std::min (y, b), w, std::max (0, b - y) }; }
    constexpr Rect withTrimmedTop (int amount) const noexcept { return withTop (y + amount); }
    constexpr Rect withTrimmedBottom (int amount) const noexcept { return withHeight (h - amount); }
    constexpr Rect withTrimmedLeft (int amount) const noexcept { return withLeft (x + amount); }
    constexpr Rect withSizeKeepingCentre (int nw, int nh) const noexcept
    {
        return { x + (w - nw) / 2, y + (h - nh) / 2, nw, nh };
    }

    constexpr Rect getUnion (const Rect& o) const noexcept
    {
        if (o.isEmpty()) return *this;
        if (isEmpty()) return o;
        const int nx = std::min (x, o.x);
        const int ny = std::min (y, o.y);
        return { nx, ny, std::max (right(), o.right()) - nx, std::max (bottom(), o.bottom()) - ny };
    }
};
} // namespace duskstudio::console
