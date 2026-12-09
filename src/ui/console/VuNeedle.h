#pragma once

#include <algorithm>
#include <cmath>

// The analog VU needle's law, shared by the JUCE meter and the native console:
// where a level lands on the face, and how the needle travels there.
namespace duskstudio::console
{
inline constexpr float kVuMinDb = -20.0f;
inline constexpr float kVuMaxDb = 3.0f;

// IEC 60268-17 ballistics (300 ms rise to 99 % via 65 ms RC) and mechanical
// spring overshoot.
inline constexpr float kVuTimeConstantMs = 65.0f;
inline constexpr float kVuOvershootDamping = 0.78f;
inline constexpr float kVuOvershootStiffness = 180.0f;

// Where on the swept arc a VU dB lands, as a fraction from -1 (leftmost) to +1
// (rightmost). The spacing follows a real face: -20..-10 covers a lot of arc,
// -3..0 much less, and the red 0..+3 zone takes the right third.
inline float vuDbToAngleFrac (float vuDb) noexcept
{
    struct Anchor { float vuDb, angleFrac; };
    static constexpr Anchor kAnchors[] {
        { -20.0f, -1.000f }, { -10.0f, -0.560f }, { -7.0f, -0.380f }, { -5.0f, -0.230f },
        {  -3.0f, -0.080f }, {   0.0f,  0.210f }, {  3.0f,  1.000f },
    };
    static constexpr int kCount = static_cast<int> (sizeof (kAnchors) / sizeof (kAnchors[0]));
    if (vuDb <= kAnchors[0].vuDb) return kAnchors[0].angleFrac;
    if (vuDb >= kAnchors[kCount - 1].vuDb) return kAnchors[kCount - 1].angleFrac;
    for (int i = 1; i < kCount; ++i)
    {
        if (vuDb <= kAnchors[i].vuDb)
        {
            const auto& a = kAnchors[i - 1];
            const auto& b = kAnchors[i];
            const float t = (vuDb - a.vuDb) / (b.vuDb - a.vuDb);
            return a.angleFrac + t * (b.angleFrac - a.angleFrac);
        }
    }
    return kAnchors[kCount - 1].angleFrac;
}

// Tape Machine 2's broadcast scale is linear in signal level with +3 at full sweep.
inline float tapeVuDbToAngleFrac (float db) noexcept
{
    return 2.0f * std::clamp (std::pow (10.0f, (db - kVuMaxDb) / 20.0f), 0.0f, 1.0f) - 1.0f;
}

struct VuNeedle
{
    float position = -1.0f;
    float velocity = 0.0f;

    // One step of a console VU toward `target` over `dt` seconds. True once the
    // needle has settled there.
    bool step (float target, float dt) noexcept
    {
        const float vuCoeff = 1.0f - std::exp (-1000.0f * dt / kVuTimeConstantMs);
        const float critDamp = kVuOvershootDamping * 2.0f * std::sqrt (kVuOvershootStiffness);
        const float springForce = (target - position) * kVuOvershootStiffness;
        const float dampingForce = -velocity * critDamp;
        velocity += (springForce + dampingForce) * dt;
        position += velocity * dt;
        position += vuCoeff * (target - position) * 0.3f;
        position = std::clamp (position, -1.0f, 1.0f);

        const bool settled = std::abs (velocity) < 0.001f && std::abs (target - position) < 0.001f;
        if (settled) velocity = 0.0f;
        return settled;
    }

    // The tape face: the donor already applies the meter envelope, so the needle
    // only matches the display's 25 ms smoothing at `stepHz` steps a second.
    bool stepTape (float target, int stepHz) noexcept
    {
        position += (target - position) * (1.0f - std::exp (-40.0f / static_cast<float> (stepHz)));
        return std::abs (target - position) < 0.001f;
    }

    void snapTo (float target) noexcept
    {
        position = target;
        velocity = 0.0f;
    }
};
} // namespace duskstudio::console
