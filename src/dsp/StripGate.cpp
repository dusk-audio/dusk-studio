#include "StripGate.h"

#include <algorithm>
#include <cmath>

namespace duskstudio
{
namespace
{
// Under this the gain is taken as having arrived: -100 dB.
constexpr double kArrived = 1.0e-5;

// The share of the remaining distance one sample covers, so 90% is covered in `ms`.
double stepFor (double ms, double sampleRate) noexcept
{
    static constexpr double kLn10 = 2.30258509299404568402;
    const double samples = std::max (1.0e-9, ms * 0.001 * sampleRate);
    return 1.0 - std::exp (-kLn10 / samples);
}

float levelFor (float db) noexcept { return std::pow (10.0f, db * 0.05f); }

bool changed (float& held, float value, float low, float high) noexcept
{
    if (! std::isfinite (value)) return false;
    const float clamped = std::clamp (value, low, high);
    if (! (clamped < held || clamped > held)) return false;
    held = clamped;
    return true;
}
} // namespace

StripGate::StripGate() noexcept
{
    updateCoefficients();
    rest();
}

void StripGate::prepare (double sampleRateToUse) noexcept
{
    if (std::isfinite (sampleRateToUse) && sampleRateToUse > 0.0) sampleRate = sampleRateToUse;
    updateCoefficients();
    reset();
}

void StripGate::reset() noexcept
{
    gainNow = 1.0;
    rest();
}

void StripGate::rest() noexcept
{
    open = true;
    holdLeft = holdSamples;
}

void StripGate::setParameters (float newThresholdDb, float newAttackMs, float newReleaseMs) noexcept
{
    bool any = changed (thresholdDb, newThresholdDb, kMinThresholdDb, kMaxThresholdDb);
    any = changed (attackMs, newAttackMs, kMinAttackMs, kMaxAttackMs) || any;
    any = changed (releaseMs, newReleaseMs, kMinReleaseMs, kMaxReleaseMs) || any;
    if (any) updateCoefficients();
}

void StripGate::updateCoefficients() noexcept
{
    openLevel = levelFor (thresholdDb);
    closeLevel = levelFor (thresholdDb - kHysteresisDb);
    attackStep = stepFor (attackMs, sampleRate);
    releaseStep = stepFor (releaseMs, sampleRate);
    bypassStep = stepFor (kBypassMs, sampleRate);
    holdSamples = static_cast<int> (std::lround (kHoldMs * 0.001 * sampleRate));
    holdLeft = std::min (holdLeft, holdSamples);
}

void StripGate::glide() noexcept
{
    gainNow += bypassStep * (1.0 - gainNow);
    if (gainNow > 1.0 - kArrived) gainNow = 1.0;
}

void StripGate::follow (float level) noexcept
{
    if (level >= openLevel)
    {
        open = true;
        holdLeft = holdSamples;
    }
    else if (open)
    {
        if (level >= closeLevel) holdLeft = holdSamples;
        else if (holdLeft > 0) --holdLeft;
        else open = false;
    }

    if (open)
    {
        gainNow += attackStep * (1.0 - gainNow);
        if (gainNow > 1.0 - kArrived) gainNow = 1.0;
    }
    else
    {
        gainNow -= releaseStep * gainNow;
        if (gainNow < kArrived) gainNow = 0.0;
    }
}

void StripGate::process (float* left, float* right, int numSamples) noexcept
{
    if (left == nullptr || numSamples <= 0) return;

    if (! engaged)
    {
        // An engaged gate starts from open, whatever it was doing when it was taken out.
        rest();
        for (int i = 0; i < numSamples && gainNow < 1.0; ++i)
        {
            glide();
            const auto g = static_cast<float> (gainNow);
            left[i] *= g;
            if (right != nullptr) right[i] *= g;
        }
        return;
    }

    for (int i = 0; i < numSamples; ++i)
    {
        const float l = left[i];
        const float r = right != nullptr ? right[i] : 0.0f;
        follow (std::max (std::abs (l), std::abs (r)));
        const auto g = static_cast<float> (gainNow);
        left[i] = l * g;
        if (right != nullptr) right[i] = r * g;
    }
}

void StripGate::processSilence (int numSamples) noexcept
{
    if (numSamples <= 0) return;

    if (! engaged)
    {
        rest();
        for (int i = 0; i < numSamples && gainNow < 1.0; ++i)
            glide();
        return;
    }

    // Once the gate is shut, a silent sample changes nothing.
    for (int i = 0; i < numSamples && (open || gainNow > 0.0); ++i)
        follow (0.0f);
}
} // namespace duskstudio
