#pragma once

#include "../session/Session.h"

#if DUSKSTUDIO_HAS_DUSK_DSP
 #include <dsp/FourKEQDSP.hpp>
 #include "../dsp/ChannelDigitalEq.h"
 #include "../foundation/Decibels.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <tuple>
#include <utility>

namespace duskstudio
{
class ChannelEqResponse
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    using Eq = duskaudio::FourKEQDSP;

    static auto curveKey (const Eq::CurveControls& c) noexcept
    {
        return std::tie (c.baseSampleRate, c.black, c.hpfEnabled, c.lpfEnabled,
                         c.hpfFreq, c.lpfFreq, c.hpfFreqInHz, c.lpfFreqInHz,
                         c.lfGain, c.lfFreq, c.lfBell, c.lmGain, c.lmFreq, c.lmQ,
                         c.hmGain, c.hmFreq, c.hmQ, c.hfGain, c.hfFreq, c.hfBell);
    }
#endif

public:
    static constexpr std::size_t kPointCount = 96;
    static constexpr std::size_t kBandCount = 4;
    static constexpr float kMinFrequency = 20.0f;
    static constexpr float kMaxFrequency = 20000.0f;
    using Curve = std::array<float, kPointCount>;

    static float frequencyAt (std::size_t point) noexcept
    {
        static const Curve frequencies = []
        {
            Curve result {};
            for (std::size_t i = 0; i < result.size(); ++i)
            {
                const float position = static_cast<float> (i) / static_cast<float> (kPointCount - 1);
                result[i] = kMinFrequency * std::pow (kMaxFrequency / kMinFrequency, position);
            }
            return result;
        }();
        return frequencies[point];
    }

    bool update (const ChannelStripParams& params, double effectiveSampleRate) noexcept
    {
        const bool isOff = ! params.eqEnabled.load (std::memory_order_acquire);
        const bool bypassChanged = std::exchange (bypassed, isOff) != isOff;
       #if DUSKSTUDIO_HAS_DUSK_DSP
        const auto mode = params.eqMode();
        const bool digital = mode == ChannelStripParams::EqMode::Digital;
        const bool modeChanged = std::exchange (lastDigital, digital) != digital;
        const double rate = std::isfinite (effectiveSampleRate) && effectiveSampleRate > 0.0
                          ? effectiveSampleRate : 48000.0;
        if (digital)
        {
            const auto settings = ChannelDigitalEq::settingsFor (params);
            if (! modeChanged && std::tie (settings, rate) == std::tie (previousDigital, previousDigitalRate))
                return bypassChanged;

            previousDigital = settings;
            previousDigitalRate = rate;
            const auto digitalDesign = ChannelDigitalEq::design (settings, rate);
            for (std::size_t band = 0; band < kBandCount; ++band)
            {
                const auto digitalBand = ChannelDigitalEq::kConsoleBands[band];
                auto& curve = bandCurves[band];
                activeBands[band] = digitalDesign.bandActive (digitalBand);
                if (! activeBands[band])
                {
                    curve.fill (0.0f);
                    continue;
                }
                for (std::size_t point = 0; point < curve.size(); ++point)
                    curve[point] = digitalDesign.bandDbAt (digitalBand, frequencyAt (point));
            }
            for (std::size_t point = 0; point < kPointCount; ++point)
                combinedCurve[point] = digitalDesign.dbAt (frequencyAt (point));
            return true;
        }

        const auto read = [] (const auto& param) { return param.load (std::memory_order_relaxed); };
        const auto gain = [&] (int band, const auto& value)
        {
            return ChannelDigitalEq::bandIsEnabled (params, band) ? read (value) : 0.0f;
        };
        Eq::CurveControls c;
        // The strip prepares FourKEQDSP at the rate of its external oversampler.
        c.baseSampleRate = rate;
        c.black = mode == ChannelStripParams::EqMode::GType;
        c.hpfEnabled = read (params.hpfEnabled);
        c.lpfEnabled = read (params.lpfEnabled);
        const float hpfDial = params.hpfDial.dialFor (params.hpfFreq, c.black, c.hpfFreq);
        const float lpfDial = params.lpfDial.dialFor (params.lpfFreq, c.black, c.lpfFreq);
        c.hpfFreqInHz = hpfDial <= 0.0f;
        c.lpfFreqInHz = lpfDial <= 0.0f;
        if (! c.hpfFreqInHz) c.hpfFreq = hpfDial;
        if (! c.lpfFreqInHz) c.lpfFreq = lpfDial;
        c.lfGain = gain (1, params.lfGainDb);
        c.lfFreq = read (params.lfFreq);
        c.lfBell = read (params.eqLfBell) ? 1.0f : 0.0f;
        c.lmGain = gain (2, params.lmGainDb);
        c.lmFreq = read (params.lmFreq);
        c.lmQ = read (params.lmQ);
        c.hmGain = gain (4, params.hmGainDb);
        c.hmFreq = read (params.hmFreq);
        c.hmQ = read (params.hmQ);
        c.hfGain = gain (6, params.hfGainDb);
        c.hfFreq = read (params.hfFreq);
        c.hfBell = read (params.eqHfBell) ? 1.0f : 0.0f;
        c.saturation = 22.0f; // Fixed console drive in ChannelStrip.

        if (! modeChanged && curveKey (c) == curveKey (previousControls))
            return bypassChanged;

        previousControls = c;
        const auto designed = Eq::designCurve (c);
        std::array<duskaudio::Biquad, kBandCount> filters {};
        for (std::size_t i = 0; i < filters.size(); ++i)
        {
            activeBands[i] = designed.hasBand[i];
            filters[i].setCoeffs (designed.bands[i]);
            if (! activeBands[i])
                bandCurves[i].fill (0.0f);
        }

        static constexpr double twoPi = 6.28318530717958647692;
        for (std::size_t point = 0; point < kPointCount; ++point)
        {
            const float hz = frequencyAt (point);
            combinedCurve[point] = Eq::curveDbAt (designed, hz);
            const double omega = twoPi * static_cast<double> (hz) / designed.sampleRate;
            for (std::size_t i = 0; i < filters.size(); ++i)
                if (activeBands[i])
                    bandCurves[i][point] = static_cast<float> (dusk::audio::gainToDecibels (
                        filters[i].magnitude (omega)));
        }
        return true;
       #else
        (void) effectiveSampleRate;
        return bypassChanged;
       #endif
    }

    const Curve& total() const noexcept { return combinedCurve; }
    const Curve& band (std::size_t index) const noexcept { return bandCurves[index]; }
    bool bandActive (std::size_t index) const noexcept { return activeBands[index]; }
    bool isBypassed() const noexcept { return bypassed; }

private:
   #if DUSKSTUDIO_HAS_DUSK_DSP
    Eq::CurveControls previousControls;
    ChannelDigitalEq::Settings previousDigital;
    double previousDigitalRate = 0.0;
    bool lastDigital = false;
   #endif
    Curve combinedCurve {};
    std::array<Curve, kBandCount> bandCurves {};
    std::array<bool, kBandCount> activeBands {};
    bool bypassed = true;
};
} // namespace duskstudio
