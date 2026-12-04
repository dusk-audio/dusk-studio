#pragma once

#include "../CompressorNeedle.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

// The compressor faces' colours and geometry, shared by the JUCE strips and the
// native console so the two draw the same face while both exist.
namespace duskstudio::console
{
struct CompFaceColours
{
    const char* title;
    std::uint32_t top, bottom, rim, ink, knob;
    std::uint32_t glassTop, glassBottom, scale, needle;
};

constexpr CompFaceColours compFaceColours (CompressorFace face) noexcept
{
    switch (face)
    {
        case CompressorFace::opto:
            return { "OPTO", 0xffc1c3bc, 0xff969991, 0xffe4e4dc, 0xff20231e, 0xff3b3e36,
                     0xfff6ddaa, 0xffd4ad66, 0xff392e23, 0xff302219 };
        case CompressorFace::fet:
            return { "FET", 0xff30312c, 0xff1a1b17, 0xff57584d, 0xfff3ead7, 0xff4b4e44,
                     0xfff6dba3, 0xffbc8a4d, 0xff3b2c1d, 0xff35261a };
        case CompressorFace::vca:
            return { "VCA", 0xff363735, 0xff222422, 0xffaeb1a6, 0xfff0eee5, 0xffb8bcb6,
                     0xfff5db9e, 0xffcc9b53, 0xff125780, 0xff342b23 };
        case CompressorFace::bus:
        default:
            return { "COMP", 0xff646b61, 0xff42493f, 0xff949d8e, 0xfff0f1e9, 0xffb1baaa,
                     0xff282d26, 0xff111610, 0xffe2e9d9, 0xfff9f7dd };
    }
}

// Design pixels; every y is measured from the top of the face's plate.
inline constexpr int kCompFaceHeight = 140;

inline constexpr int kCompHeaderInsetX = 3;
inline constexpr int kCompHeaderInsetY = 2;
inline constexpr int kCompHeaderHeight = 16;

// The meter keeps its aspect ratio inside the slot as a narrow strip shrinks it.
inline constexpr int kCompMeterInsetX = 6;
inline constexpr int kCompMeterSlotTop = 19;
inline constexpr int kCompMeterSlotHeight = 47;
inline constexpr int kCompMeterWidth = 96;
inline constexpr int kCompMeterHeight = 44;

inline constexpr int kCompControlInsetX = 3;
inline constexpr int kCompControlRowTop = 70;
inline constexpr int kCompControlRowHeight = 44;
inline constexpr int kCompCaptionHeight = 10;
inline constexpr int kCompDialHeight = 24;

inline constexpr int kCompFooterInsetX = 6;
inline constexpr int kCompFooterTop = 116;
inline constexpr int kCompFooterHeight = 20;
inline constexpr int kCompRatioLabelWidth = 26;

constexpr int compMeterHeightForWidth (int width) noexcept
{
    return (width * kCompMeterHeight + kCompMeterWidth / 2) / kCompMeterWidth;
}

// A compact strip too narrow for the pill's label and meter side by side
// stacks them.
constexpr int compactCompFaceHeight (int width) noexcept
{
    return width < 100 ? 32 : 20;
}

inline constexpr int kCompNeedleSteps = 1024;
// kSubPixelRepaint (RepaintGate.h) of needle tip travel on the widest meter.
inline constexpr int kCompNeedleRepaintSteps = 4;

// The full face's needle, in kCompNeedleSteps steps, from the session's signed
// gain reduction or, when the plug-in reports one, its own needle reading. A
// bypassed FET rests its needle hard left, as the hardware does.
inline int compNeedleStep (CompressorFace face, bool bypassed, float signedDb,
                           std::optional<float> needleDb = std::nullopt) noexcept
{
    const bool vintage = face == CompressorFace::opto || face == CompressorFace::fet;
    const float fallback = bypassed ? 0.0f : face == CompressorFace::bus ? -signedDb : signedDb;
    const float db = needleDb.value_or (fallback);
    const float reading = bypassed && face == CompressorFace::fet ? -120.0f
                        : vintage ? std::min (db, 0.0f) : db;
    return static_cast<int> (std::lround (kCompNeedleSteps * compressorNeedlePosition (face, reading)));
}

// The compact pill's digital readout, in tenths of a dB of reduction.
inline int compReductionTenths (bool bypassed, float signedDb) noexcept
{
    if (bypassed || ! std::isfinite (signedDb)) return 0;
    return static_cast<int> (std::lround (10.0f * std::clamp (-signedDb, 0.0f, 60.0f)));
}
} // namespace duskstudio::console
