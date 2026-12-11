#pragma once

namespace duskstudio
{
// A channel strip's noise gate: threshold, attack and release.
//
// The louder channel's instantaneous level drives both channels. At or above the
// threshold the gate opens and its gain rises to unity, covering 90% of the way in
// the attack time. It stays open while the level is within kHysteresisDb under the
// threshold, and for kHoldMs after the level last was, so a low note's zero
// crossings do not close it. Then the gain falls 20 dB per release time, down to
// silence.
//
// No lookahead, so no latency. A disengaged gate glides back to unity, 90% of the
// way in kBypassMs, and from there leaves the audio untouched, bit for bit.
class StripGate
{
public:
    static constexpr float kMinThresholdDb = -80.0f;
    static constexpr float kMaxThresholdDb = 0.0f;
    static constexpr float kDefaultThresholdDb = -40.0f;
    static constexpr float kMinAttackMs = 0.1f;
    static constexpr float kMaxAttackMs = 100.0f;
    static constexpr float kDefaultAttackMs = 1.0f;
    static constexpr float kMinReleaseMs = 10.0f;
    static constexpr float kMaxReleaseMs = 2000.0f;
    static constexpr float kDefaultReleaseMs = 150.0f;
    static constexpr float kHysteresisDb = 3.0f;
    static constexpr float kHoldMs = 20.0f;
    static constexpr float kBypassMs = 20.0f;

    StripGate() noexcept;

    // Opens the gate and takes the rate. Safe to call again.
    void prepare (double sampleRateToUse) noexcept;
    // Back to open at unity, as after prepare.
    void reset() noexcept;

    // Each value is clamped to its range above; one that is not finite leaves the
    // setting as it was.
    void setParameters (float thresholdDb, float attackMs, float releaseMs) noexcept;
    void setEngaged (bool shouldBeEngaged) noexcept { engaged = shouldBeEngaged; }

    // In place. `right` is null on a mono strip.
    void process (float* left, float* right, int numSamples) noexcept;
    // What process does to its state on `numSamples` of silence, for a strip
    // that rests its chain and hands over no buffer: an engaged gate shuts on
    // its hold and release, a disengaged one glides back to unity.
    void processSilence (int numSamples) noexcept;

    // The gain of the last sample processed: 1 open, 0 shut.
    float gain() const noexcept { return static_cast<float> (gainNow); }
    // Disengaged and back at unity: process changes nothing.
    bool idle() const noexcept { return ! engaged && gainNow >= 1.0; }

private:
    void updateCoefficients() noexcept;
    void rest() noexcept;
    // One sample of the disengaged glide back to unity.
    void glide() noexcept;
    // One sample of the engaged gate, at the louder channel's `level`.
    void follow (float level) noexcept;

    double sampleRate = 48000.0;
    float thresholdDb = kDefaultThresholdDb;
    float attackMs = kDefaultAttackMs;
    float releaseMs = kDefaultReleaseMs;
    bool engaged = false;

    float openLevel = 0.0f;
    float closeLevel = 0.0f;
    double attackStep = 1.0;
    double releaseStep = 1.0;
    double bypassStep = 1.0;
    int holdSamples = 0;

    double gainNow = 1.0;
    bool open = true;
    int holdLeft = 0;
};
} // namespace duskstudio
