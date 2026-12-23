#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// Colours as plain 0xAARRGGBB words. fromHsv, scaleHsv and brighter reproduce
// JUCE's Colour maths bit for bit, rounding included, so a colour computed here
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

inline constexpr int channel (std::uint32_t argb, int shift) noexcept
{
    return static_cast<int> ((argb >> shift) & 0xffu);
}

inline std::uint32_t withAlpha (std::uint32_t argb, float alpha) noexcept
{
    return (argb & 0x00ffffffu)
         | (static_cast<std::uint32_t> (roundToByte (std::clamp (alpha, 0.0f, 1.0f) * 255.0f)) << 24);
}

// The same hue and alpha, with saturation and brightness multiplied.
inline std::uint32_t scaleHsv (std::uint32_t argb, float saturation, float brightness) noexcept
{
    const int r = channel (argb, 16), g = channel (argb, 8), b = channel (argb, 0);
    const int high = std::max ({ r, g, b }), low = std::min ({ r, g, b });
    float hue = 0.0f, s = 0.0f;
    if (high > low)
    {
        const float unit = 1.0f / static_cast<float> (high - low);
        const float red   = static_cast<float> (high - r) * unit;
        const float green = static_cast<float> (high - g) * unit;
        const float blue  = static_cast<float> (high - b) * unit;
        hue = (r == high ? blue - green : g == high ? 2.0f + red - blue : 4.0f + green - red) * (1.0f / 6.0f);
        s = static_cast<float> (high - low) / static_cast<float> (high);
    }
    const auto scaled = fromHsv (hue, s * saturation,
                                 std::min (1.0f, static_cast<float> (high) / 255.0f * brightness), 1.0f);
    return (argb & 0xff000000u) | (scaled & 0x00ffffffu);
}

// Each channel moved towards white.
inline std::uint32_t brighter (std::uint32_t argb, float amount) noexcept
{
    const float kept = 1.0f / (1.0f + amount);
    auto result = argb & 0xff000000u;
    for (const int shift : { 0, 8, 16 })
        result |= static_cast<std::uint32_t> (255.0f - kept * static_cast<float> (255 - channel (argb, shift))) << shift;
    return result;
}

inline std::uint32_t mix (std::uint32_t from, std::uint32_t to, float amount) noexcept
{
    std::uint32_t result = 0;
    for (const int shift : { 0, 8, 16, 24 })
    {
        const auto start = static_cast<float> (channel (from, shift));
        result |= static_cast<std::uint32_t> (roundToByte (start + (static_cast<float> (channel (to, shift)) - start) * amount)) << shift;
    }
    return result;
}
} // namespace dusk::argb
