#pragma once

#include "ModalColours.h"

#include <cstdint>

namespace duskstudio
{
struct DspReadings
{
    double cpuUsage          = 0.0;
    int    engineOverruns    = 0;
    int    backendXruns      = 0;
    int    realtimeDemotions = 0;
    int    stalls            = 0;
};

enum class DspSeverity { normal, risk, disruption };

// Only the backend reports a stream disruption. An engine overrun is a block
// that finished late, which device buffering can absorb, so it ranks with high
// load as a risk, and so do the two warnings that a plug-in stalled: a
// realtime demotion and a block held up for seconds.
constexpr DspSeverity dspSeverity (const DspReadings& r) noexcept
{
    if (r.backendXruns > 0)
        return DspSeverity::disruption;
    if (r.engineOverruns > 0 || r.cpuUsage > 0.85 || r.realtimeDemotions > 0 || r.stalls > 0)
        return DspSeverity::risk;
    return DspSeverity::normal;
}

inline std::uint32_t statusBarBackground() { return modalcolours::argb (modalcolours::field, 0xff141418); }

inline std::uint32_t dspSeverityColour (DspSeverity s)
{
    switch (s)
    {
        case DspSeverity::disruption: return modalcolours::argb (modalcolours::danger, 0xffe05050);
        case DspSeverity::risk:       return modalcolours::argb (modalcolours::caution, 0xffe0a050);
        case DspSeverity::normal:     break;
    }
    return modalcolours::argb (modalcolours::muted, 0xffb0b0b8);
}
} // namespace duskstudio
