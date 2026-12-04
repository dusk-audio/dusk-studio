#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// Colours as plain 0xAARRGGBB words. argbFromHsv reproduces JUCE's
// Colour::fromHSV bit for bit, rounding included, so a colour computed here
// matches one a session or a figure recorded before the switch.
namespace dusk::argb
{
inline std::uint8_t roundToByte (float value) noexcept
{
    // JUCE's roundToInt rounds halves to even, as lrint does in the default
    // rounding mode.
    return static_cast<std::uint8_t> (std::lrint (static_cast<double> (value)));
}

inline constexpr std::uint32_t pack (std::uint8_t a, std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept
{
    return (static_cast<std::uint32_t> (a) << 24) | (static_cast<std::uint32_t> (r) << 16)
         | (static_cast<std::uint32_t> (g) << 8) | static_cast<std::uint32_t> (b);
}

inline std::uint32_t fromHsv (float hue, float saturation, float brightness, float alpha) noexcept
{
    const std::uint8_t a = alpha <= 0.0f ? 0 : (alpha >= 1.0f ? 255 : roundToByte (alpha * 255.0f));
    const float v = std::clamp (brightness * 255.0f, 0.0f, 255.0f);
    const auto intV = roundToByte (v);
    if (saturation <= 0.0f)
        return pack (a, intV, intV, intV);

    const float s = std::min (1.0f, saturation);
    const float h = ((hue - std::floor (hue)) * 360.0f) / 60.0f;
    const float f = h - std::floor (h);
    const auto x = roundToByte (v * (1.0f - s));
    const auto rising = roundToByte (v * (1.0f - (s * (1.0f - f))));
    const auto falling = roundToByte (v * (1.0f - s * f));

    if (h < 1.0f) return pack (a, intV, rising, x);
    if (h < 2.0f) return pack (a, falling, intV, x);
    if (h < 3.0f) return pack (a, x, intV, rising);
    if (h < 4.0f) return pack (a, x, falling, intV);
    if (h < 5.0f) return pack (a, rising, x, intV);
    return pack (a, intV, x, falling);
}
} // namespace dusk::argb
