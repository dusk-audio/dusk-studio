#pragma once

#include "Session.h"
#include <daf-plugin/MultiQParams.hpp>

#include <algorithm>

namespace duskstudio::channelDigitalControls
{
inline constexpr std::array<int, 6> kBands { 0, 1, 2, 4, 6, 7 };
static_assert (kParamAutoGainEnabled + 1 == ChannelDigitalEqState::kSlotCount);

inline constexpr auto kAdditional = []
{
    std::array<bool, ChannelDigitalEqState::kSlotCount> result {};
    for (int band : kBands)
    {
        const bool edge = mqidx::isEdge (band);
        for (int i = mqidx::base (band); i < mqidx::base (band) + (edge ? 8 : 11); ++i)
            result[static_cast<std::size_t> (i)] = true;
        result[static_cast<std::size_t> (mqidx::freq (band))] = false;
        if (edge)
            result[static_cast<std::size_t> (mqidx::enabled (band))] = false;
        else
            result[static_cast<std::size_t> (mqidx::gain (band))] = false;
        for (int i = mqidx::dynBase (band); i <= mqidx::dynRatio (band); ++i)
            result[static_cast<std::size_t> (i)] = true;
    }
    result[mqidx::q (2)] = false;
    result[mqidx::q (4)] = false;
    result[kParamMasterGain] = true;
    result[kParamProcessingMode] = true;
    result[kParamQCoupleMode] = true;
    for (int i = kParamAnalyzerEnabled; i <= kParamVisualizeMasterGain; ++i)
        result[static_cast<std::size_t> (i)] = true;
    result[kParamDynDetectionMode] = true;
    result[kParamAutoGainEnabled] = true;
    return result;
}();

inline bool hasParameter (int index) noexcept
{
    return index >= 0 && index < ChannelDigitalEqState::kSlotCount
        && kAdditional[static_cast<std::size_t> (index)];
}

inline float value (const ChannelStripParams& params, int index) noexcept
{
    const auto slot = static_cast<std::size_t> (index);
    const auto& desc = kMqParams[slot];
    const float stored = params.digitalEq.values[slot].load (std::memory_order_relaxed);
    return std::isfinite (stored) ? std::clamp (stored, desc.min, desc.max) : desc.def;
}

inline int shape (const ChannelStripParams& params, int band) noexcept
{
    const int choice = static_cast<int> (std::lround (value (params, mqidx::shape (band))));
    if (band == 1 && choice != 2)
        return params.eqLfBell.load (std::memory_order_relaxed) ? 1 : 0;
    if (band == 6 && choice != 2)
        return params.eqHfBell.load (std::memory_order_relaxed) ? 1 : 0;
    return choice;
}

inline bool edit (ChannelStripParams& params, int index, float requested) noexcept
{
    if (! hasParameter (index) || ! std::isfinite (requested)) return false;
    const auto slot = static_cast<std::size_t> (index);
    const auto& desc = kMqParams[slot];
    const float clamped = std::clamp (requested, desc.min, desc.max);
    const float setting = (desc.kind == 'b' || desc.kind == 'c') ? std::round (clamped) : clamped;
    params.digitalEq.values[slot].store (setting, std::memory_order_relaxed);
    if ((desc.kind != 'b' || setting > 0.5f)
        && (index < kParamAnalyzerEnabled || index > kParamVisualizeMasterGain))
        params.eqEnabled.store (true, std::memory_order_release);
    return true;
}
} // namespace duskstudio::channelDigitalControls
