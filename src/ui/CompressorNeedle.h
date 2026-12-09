#pragma once

#if DUSKSTUDIO_HAS_DUSK_DSP
 #include <DuskAccessBridge.hpp>

DUSK_ACCESS_DECL (float, multiCompGetGainReductionNeedle);
DUSK_ACCESS_DECL (float, multiCompGetVcaGainReductionNeedle);
DUSK_ACCESS_DECL (float, multiCompGetBusMeterReading);
#endif

#include <algorithm>
#include <cmath>
#include <optional>

namespace duskstudio
{
enum class CompressorFace { opto, fet, vca, bus };

inline std::optional<float> readCompressorNeedle (CompressorFace face, void* instance) noexcept
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    if (instance != nullptr)
    {
        const auto read = face == CompressorFace::bus ? multiCompGetBusMeterReading
                        : face == CompressorFace::vca ? multiCompGetVcaGainReductionNeedle
                                                      : multiCompGetGainReductionNeedle;
        if (read != nullptr)
            if (const auto reading = read (instance); std::isfinite (reading))
                return reading;
    }
   #else
    (void) face;
    (void) instance;
   #endif
    return std::nullopt;
}

inline float compressorNeedlePosition (CompressorFace face, float db) noexcept
{
    if (! std::isfinite (db)) db = 0.0f;
    switch (face)
    {
        case CompressorFace::bus: return std::clamp (db / 20.0f, 0.0f, 1.1f);
        case CompressorFace::vca: return std::clamp ((db + 40.0f) / 60.0f, 0.0f, 1.0f);
        case CompressorFace::opto:
        case CompressorFace::fet:
        default: return std::clamp (std::pow (10.0f, (db - 3.0f) / 20.0f), 0.0f, 1.0f);
    }
}

inline constexpr float compressorNeedleHalfSweep (CompressorFace face) noexcept
{
    return face == CompressorFace::bus ? 45.0f : face == CompressorFace::vca ? 32.0f : 55.0f;
}
}
