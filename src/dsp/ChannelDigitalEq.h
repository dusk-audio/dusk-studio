#pragma once

#include "ChannelDigitalEqStability.h"
#include <array>
#include <memory>
#include <tuple>

namespace duskaudio { class SpectrumRing; }

namespace duskstudio
{
struct ChannelStripParams;

// Multi-Q 2 Digital processing with the six shared strip filters.
class ChannelDigitalEq
{
public:
    ChannelDigitalEq();
    ~ChannelDigitalEq();

    static constexpr std::array<std::size_t, 4> kConsoleBands { 1, 2, 4, 6 };

    struct Settings
    {
        std::array<float, 8> freq {};
        std::array<float, 6> gain {};
        std::array<float, 8> q { 0.71f, 0.71f, 0.71f, 0.71f, 0.71f, 0.71f, 0.71f, 0.71f };
        std::array<int, 8> shape {};
        std::array<bool, 8> enabled { true, true, true, false, true, false, true, true };
        std::array<bool, 8> inverted {};
        std::array<int, 2> slope { 1, 1 };
        int qCouple = 0;
        float masterGain = 0.0f;

        bool operator== (const Settings& other) const noexcept
        {
            return std::tie (freq, gain, q, shape, enabled, inverted, slope, qCouple, masterGain)
                == std::tie (other.freq, other.gain, other.q, other.shape, other.enabled, other.inverted,
                             other.slope, other.qCouple, other.masterGain);
        }
    };

    struct Curve
    {
        struct Band
        {
            std::array<duskaudio::MqBiquadCoeffs, 8> stages {};
            std::size_t count = 0;
        };

        std::array<Band, 8> bands {};
        double rate;
        float masterGain;

        bool bandActive (std::size_t index) const noexcept { return bands[index].count != 0; }
        float dbAt (float hz) const noexcept;
        float bandDbAt (std::size_t index, float hz) const noexcept;
    };

    static Settings settingsFor (const ChannelStripParams& p) noexcept;
    static bool bandIsEnabled (const ChannelStripParams& p, int band) noexcept;
    static Curve design (const Settings& settings, double rate) noexcept;

    void prepare (double sampleRate, int maxBlockSize = 512);
    void setSettings (const Settings& settings) noexcept;
    void apply (const ChannelStripParams& params, bool enabled) noexcept;
    void reset() noexcept;
    void process (float* left, float* right, int numSamples) noexcept;

    float getInputPeakL() const noexcept;
    float getInputPeakR() const noexcept;
    float getOutputPeakL() const noexcept;
    float getOutputPeakR() const noexcept;
    const duskaudio::SpectrumRing& inputSpectrum() const noexcept;
    const duskaudio::SpectrumRing& outputSpectrum() const noexcept;
    float getBandDynamicGain (int band) const noexcept;
    void setSolo (int band, bool delta) noexcept;
    int getSoloBand() const noexcept;
    bool getSoloDelta() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace duskstudio
