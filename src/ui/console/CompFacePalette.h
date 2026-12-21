#pragma once

#include "../../session/CompParams.h"
#include <algorithm>
#include <cmath>

namespace duskstudio
{
enum class CompressorFace
{
    opto = comp::kOptoMode, fet = comp::kFetMode, vca = comp::kVcaMode,
    bus = comp::kBusMode, digital = comp::kDigitalMode
};
}

// The compressor faces' titles and geometry.
namespace duskstudio::console
{
constexpr const char* compFaceTitle (CompressorFace face) noexcept
{
    switch (face)
    {
        case CompressorFace::opto: return "OPTO";
        case CompressorFace::fet:  return "FET";
        case CompressorFace::vca:  return "VCA";
        case CompressorFace::digital: return "DIGITAL";
        case CompressorFace::bus:
        default:                   return "COMP";
    }
}

// Design pixels; every y is measured from the top of the face's plate. Under the
// header every face stacks its knobs, the row its mode adds (the ratio keys, the
// Opto switch or the VCA lamps) and the gain reduction ladder.
inline constexpr int kCompFaceHeight = 114;

inline constexpr int kCompHeaderInsetX = 3;
inline constexpr int kCompHeaderInsetY = 2;
inline constexpr int kCompHeaderHeight = 16;

inline constexpr int kCompControlInsetX = 3;
inline constexpr int kCompControlRowTop = 22;
inline constexpr int kCompControlRowHeight = 44;
inline constexpr int kCompCaptionHeight = 10;
inline constexpr int kCompDialHeight = 24;

inline constexpr int kCompFooterInsetX = 6;
inline constexpr int kCompFooterTop = 68;
inline constexpr int kCompFooterHeight = 20;
inline constexpr int kCompRatioLabelWidth = 26;

inline constexpr int kCompBarInsetX = 6;
inline constexpr int kCompBarTop = 92;
inline constexpr int kCompBarHeight = 18;
inline constexpr int kCompactCompHeaderHeight = 20;
inline constexpr int kCompactCompFaceHeight = kCompactCompHeaderHeight + kCompBarHeight + 2;

// The lamp ladder's reading, in tenths of a dB of reduction.
inline int compReductionTenths (bool bypassed, float signedDb) noexcept
{
    if (bypassed || ! std::isfinite (signedDb)) return 0;
    return static_cast<int> (std::lround (10.0f * std::clamp (-signedDb, 0.0f, 60.0f)));
}
} // namespace duskstudio::console
