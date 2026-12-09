#pragma once

#include <core/MultiQFilters.hpp>
#include <algorithm>
#include <cmath>
#include <iterator>

namespace duskstudio
{
inline void stabilizeDigitalEqFilter (duskaudio::MqBiquadCoeffs& band) noexcept
{
    auto& c = band.coeffs;
    if (! std::all_of (std::begin (c), std::end (c), duskaudio::safeIsFinite))
    {
        band.setIdentity();
        return;
    }

    // Float coefficient rounding can move a low-frequency pole outside the unit circle.
    if (std::abs (static_cast<double> (c[4])) < 1.0 + c[5] && std::abs (c[5]) < 1.0f)
        return;

    c[5] = std::clamp (c[5], -0.99999f, 0.99999f);
    const double limit = 1.0 + c[5] - 1.0e-6;
    c[4] = static_cast<float> (std::copysign (std::min (std::abs (static_cast<double> (c[4])), limit), c[4]));
    if (std::abs (static_cast<double> (c[4])) > limit)
        c[4] = std::nextafter (c[4], 0.0f);
}
}
