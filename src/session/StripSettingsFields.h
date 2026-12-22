#pragma once

#include "Session.h"

#include <atomic>
#include <cstddef>

namespace duskstudio
{
namespace stripsettings
{
inline std::atomic<float>& compValue (ChannelStripParams& p, std::size_t i) noexcept { return p.comp.atom ((CompParamId) i); }
inline const std::atomic<float>& compValue (const ChannelStripParams& p, std::size_t i) noexcept { return p.comp.atom ((CompParamId) i); }
inline float& compValue (StripSettings& p, std::size_t i) noexcept { return p.comp[i]; }
inline const float& compValue (const StripSettings& p, std::size_t i) noexcept { return p.comp[i]; }
}

// Every setting in a set of channel settings, in the order a strip has to be
// given them in: the frequencies and voicing before the dial words that pair
// with them, and a section's values before the switch that engages it. Each
// side is a ChannelStripParams or a StripSettings.
template <typename Dst, typename Src, typename Fields>
void eachStripSetting (Dst& d, Src& s, Fields& f)
{
    f.atomic (d.phaseInvert, s.phaseInvert);
    f.atomic (d.insertBypassed, s.insertBypassed);

    f.atomic (d.gateThresholdDb, s.gateThresholdDb);
    f.atomic (d.gateAttackMs, s.gateAttackMs);
    f.atomic (d.gateReleaseMs, s.gateReleaseMs);
    f.atomic (d.gateEnabled, s.gateEnabled, std::memory_order_release);

    f.atomic (d.hpfEnabled, s.hpfEnabled);
    f.atomic (d.hpfFreq, s.hpfFreq);
    f.atomic (d.lpfEnabled, s.lpfEnabled);
    f.atomic (d.lpfFreq, s.lpfFreq);
    f.atomic (d.lfGainDb, s.lfGainDb);
    f.atomic (d.lfFreq, s.lfFreq);
    f.atomic (d.eqLfBell, s.eqLfBell);
    f.atomic (d.lmGainDb, s.lmGainDb);
    f.atomic (d.lmFreq, s.lmFreq);
    f.atomic (d.lmQ, s.lmQ);
    f.atomic (d.hmGainDb, s.hmGainDb);
    f.atomic (d.hmFreq, s.hmFreq);
    f.atomic (d.hmQ, s.hmQ);
    f.atomic (d.hfGainDb, s.hfGainDb);
    f.atomic (d.hfFreq, s.hfFreq);
    f.atomic (d.eqHfBell, s.eqHfBell);
    for (std::size_t i = 0; i < d.digitalEq.values.size(); ++i)
        f.atomic (d.digitalEq.values[i], s.digitalEq.values[i]);
    f.value (d.digitalEq.presets, s.digitalEq.presets);
    f.atomic (d.eqBlackMode, s.eqBlackMode);
    f.dial (d.hpfDial, s.hpfDial);
    f.dial (d.lpfDial, s.lpfDial);
    f.atomic (d.eqDigitalMode, s.eqDigitalMode, std::memory_order_release);
    f.atomic (d.eqEnabled, s.eqEnabled, std::memory_order_release);

    f.atomic (d.compMode, s.compMode);
    f.atomic (d.compModePicked, s.compModePicked);
    for (std::size_t i = 0; i < kCompParamCount; ++i)
        f.atomic (stripsettings::compValue (d, i), stripsettings::compValue (s, i));
    f.atomic (d.compKeySource, s.compKeySource);
    f.atomic (d.compKeyListen, s.compKeyListen);
    f.atomic (d.compEnabled, s.compEnabled);
}
} // namespace duskstudio
