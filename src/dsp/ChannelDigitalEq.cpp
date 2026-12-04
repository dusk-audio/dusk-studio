#include "ChannelDigitalEq.h"
#include "../foundation/Decibels.h"
#include "../session/ChannelDigitalControls.h"
#include <core/MultiQDSP.hpp>
#include <utility>

namespace duskstudio
{
namespace
{
using DonorParams = duskaudio::MultiQDSP::Params;

DonorParams sharedParameters (const ChannelDigitalEq::Settings& settings) noexcept
{
    DonorParams p;
    p.bandEnabled.fill (false);
    for (const auto band : channelDigitalControls::kBands)
    {
        const auto i = static_cast<std::size_t> (band);
        if (settings.freq[i] <= 0.0f)
            continue;

        p.bandEnabled[i] = settings.enabled[i];
        p.bandFreq[i] = settings.freq[i];
        if (! mqidx::isEdge (band))
            p.bandGain[i] = settings.gain[i - 1];
    }
    p.bandQ = settings.q;
    p.bandShape = settings.shape;
    p.bandInvert = settings.inverted;
    p.bandSlope[0] = settings.slope[0];
    p.bandSlope[7] = settings.slope[1];
    p.qCoupleMode = settings.qCouple;
    p.masterGain = settings.masterGain;
    return p;
}

void designCut (ChannelDigitalEq::Curve::Band& output, bool highPass,
                int slope, float freq, float q, double rate) noexcept
{
    static constexpr std::array<int, 8> sections { 1, 1, 2, 2, 3, 4, 6, 8 };
    const int count = sections[static_cast<std::size_t> (slope)];
    const int first = slope == 0 || slope == 2 ? 1 : 0;
    const double hz = std::clamp (static_cast<double> (freq), 20.0, rate * 0.45);
    if (first != 0)
    {
        if (highPass) duskaudio::amb::computeFirstOrderHighPass (output.stages[0], hz, rate);
        else          duskaudio::amb::computeFirstOrderLowPass  (output.stages[0], hz, rate);
    }
    for (int stage = first; stage < count; ++stage)
    {
        const float stageQ = duskaudio::ButterworthQ::getStageQ (count - first, stage - first, q);
        auto& filter = output.stages[static_cast<std::size_t> (stage)];
        if (highPass) duskaudio::amb::computeHighPass (filter, hz, rate, stageQ);
        else          duskaudio::amb::computeLowPass  (filter, hz, rate, stageQ);
    }
    output.count = static_cast<std::size_t> (count);
}

void designTilt (duskaudio::MqBiquadCoeffs& output, float frequency, float gain, double rate) noexcept
{
    const double a = std::pow (10.0, static_cast<double> (gain) / 80.0);
    const double w = std::tan (duskaudio::kMultiQPi * duskaudio::amb::clampFreq (frequency, rate) / rate);
    const double divisor = 1.0 + w / a;
    output.coeffs[0] = static_cast<float> ((1.0 + w * a) / divisor);
    output.coeffs[1] = static_cast<float> ((w * a - 1.0) / divisor);
    output.coeffs[4] = static_cast<float> ((w / a - 1.0) / divisor);
}

double bandMagnitude (const ChannelDigitalEq::Curve::Band& band, float hz, double rate) noexcept
{
    double gain = 1.0;
    for (std::size_t i = 0; i < band.count; ++i)
        gain *= band.stages[i].getMagnitudeForFrequency (hz, rate);
    return gain;
}
}

struct ChannelDigitalEq::Impl
{
    duskaudio::MultiQDSP dsp;
    DonorParams params = sharedParameters ({});
    std::array<std::atomic<float>, duskaudio::MultiQDSP::NUM_BANDS> dynamicGain {};
    std::atomic<int> solo { 0 };
    bool stereo = false;
};

ChannelDigitalEq::ChannelDigitalEq() : impl (std::make_unique<Impl>()) {}
ChannelDigitalEq::~ChannelDigitalEq() = default;

ChannelDigitalEq::Settings ChannelDigitalEq::settingsFor (const ChannelStripParams& p) noexcept
{
    const auto read = [] (const auto& field) { return field.load (std::memory_order_relaxed); };
    const auto value = [&p] (int id) { return channelDigitalControls::value (p, id); };
    const auto choice = [&value] (int id) { return static_cast<int> (std::lround (value (id))); };
    Settings s;
    s.freq = { read (p.hpfFreq), read (p.lfFreq), read (p.lmFreq), 0.0f,
               read (p.hmFreq), 0.0f, read (p.hfFreq), read (p.lpfFreq) };
    s.gain = { read (p.lfGainDb), read (p.lmGainDb), 0.0f, read (p.hmGainDb), 0.0f, read (p.hfGainDb) };
    s.enabled[0] = read (p.hpfEnabled);
    s.enabled[7] = read (p.lpfEnabled);
    s.q[2] = read (p.lmQ);
    s.q[4] = read (p.hmQ);
    for (const auto band : channelDigitalControls::kBands)
    {
        const auto i = static_cast<std::size_t> (band);
        if (band != 2 && band != 4)
            s.q[i] = value (mqidx::q (band));
        if (! mqidx::isEdge (band))
        {
            s.enabled[i] = bandIsEnabled (p, band);
            s.shape[i] = channelDigitalControls::shape (p, band);
            s.inverted[i] = value (mqidx::invert (band)) > 0.5f;
        }
    }
    s.slope = { choice (mqidx::slope (0)), choice (mqidx::slope (7)) };
    s.qCouple = choice (kParamQCoupleMode);
    s.masterGain = value (kParamMasterGain);
    return s;
}

bool ChannelDigitalEq::bandIsEnabled (const ChannelStripParams& p, int band) noexcept
{
    return channelDigitalControls::value (p, mqidx::enabled (band)) > 0.5f;
}

ChannelDigitalEq::Curve ChannelDigitalEq::design (const Settings& s, double rate) noexcept
{
    using namespace duskaudio;
    Curve result { {}, rate, s.masterGain };
    for (const auto band : channelDigitalControls::kBands)
    {
        const auto i = static_cast<std::size_t> (band);
        if (! s.enabled[i] || s.freq[i] <= 0.0f)
            continue;

        auto& curve = result.bands[i];
        const float frequency = s.freq[i];
        if (mqidx::isEdge (band))
        {
            const bool highPass = band == 0;
            designCut (curve, highPass, s.slope[highPass ? 0 : 1], frequency, s.q[i], rate);
        }
        else
        {
            auto& filter = curve.stages[0];
            const float gain = s.inverted[i] ? -s.gain[i - 1] : s.gain[i - 1];
            const float q = getQCoupledValue (s.q[i], gain, static_cast<QCoupleMode> (s.qCouple));
            const int shape = s.shape[i];
            if (band == 1 || band == 6)
            {
                if (shape != 2 && std::abs (gain) <= 1.0e-6f)
                    continue;
                if (shape == 1)      amb::computePeaking   (filter, frequency, rate, gain, q);
                else if (shape == 2 && band == 1) amb::computeHighPass (filter, frequency, rate, q);
                else if (shape == 2) amb::computeLowPass   (filter, frequency, rate, q);
                else if (band == 1)  amb::computeLowShelf  (filter, frequency, rate, gain, q);
                else                 amb::computeHighShelf (filter, frequency, rate, gain, q);
            }
            else
            {
                if ((shape == 0 || shape == 3) && std::abs (gain) <= 1.0e-6f)
                    continue;
                if (shape == 1)      amb::computeNotch    (filter, frequency, rate, q);
                else if (shape == 2) amb::computeBandPass (filter, frequency, rate, q);
                else if (shape == 3) designTilt (filter, frequency, gain, rate);
                else                 amb::computePeaking  (filter, frequency, rate, gain, q);
            }
            curve.count = 1;
        }
        for (std::size_t stage = 0; stage < curve.count; ++stage)
            stabilizeDigitalEqFilter (curve.stages[stage]);
    }
    return result;
}

float ChannelDigitalEq::Curve::dbAt (float hz) const noexcept
{
    double gain = 1.0;
    for (const auto& band : bands)
        gain *= bandMagnitude (band, hz, rate);
    return static_cast<float> (dusk::audio::gainToDecibels (gain)) + masterGain;
}

float ChannelDigitalEq::Curve::bandDbAt (std::size_t index, float hz) const noexcept
{
    return static_cast<float> (dusk::audio::gainToDecibels (bandMagnitude (bands[index], hz, rate)));
}

void ChannelDigitalEq::prepare (double sampleRate, int maxBlockSize)
{
    // The donor reaches this lazy table even with saturation off.
    (void) AnalogEmulation::getWaveshaperCurves();
    impl->dsp.prepare (sampleRate, maxBlockSize);
    setSettings ({});
    reset();
}

void ChannelDigitalEq::setSettings (const Settings& settings) noexcept
{
    impl->params = sharedParameters (settings);
}

void ChannelDigitalEq::apply (const ChannelStripParams& params, bool enabled) noexcept
{
    setSettings (enabled ? settingsFor (params) : Settings {});
    if (! enabled)
        return;

    const auto control = [&] (int id) { return channelDigitalControls::value (params, id); };
    const auto toggle = [&] (int id) { return control (id) > 0.5f; };
    const auto choice = [&] (int id) { return static_cast<int> (std::lround (control (id))); };
    auto& p = impl->params;
    for (const auto band : channelDigitalControls::kBands)
    {
        const auto i = static_cast<std::size_t> (band);
        const bool edge = mqidx::isEdge (band);
        p.bandRouting[i] = choice (mqidx::routing (band));
        p.bandPhaseInvert[i] = toggle (mqidx::phaseInvert (band));
        p.bandPan[i] = control (mqidx::pan (band));
        if (! edge)
        {
            p.bandSatType[i] = choice (mqidx::satType (band));
            p.bandSatDrive[i] = control (mqidx::satDrive (band));
        }

        p.bandDynEnabled[i] = toggle (mqidx::dynEnabled (band));
        p.bandDynThreshold[i] = control (mqidx::dynThreshold (band));
        p.bandDynAttack[i] = control (mqidx::dynAttack (band));
        p.bandDynRelease[i] = control (mqidx::dynRelease (band));
        p.bandDynRange[i] = control (mqidx::dynRange (band));
        p.bandDynRatio[i] = control (mqidx::dynRatio (band));
    }
    p.dynDetectionRms = toggle (kParamDynDetectionMode);
    p.autoGainEnabled = toggle (kParamAutoGainEnabled);
    p.processingMode = choice (kParamProcessingMode);
}

void ChannelDigitalEq::reset() noexcept
{
    impl->dsp.reset();
    for (auto& meter : impl->dynamicGain)
        meter.store (0.0f, std::memory_order_relaxed);
}

void ChannelDigitalEq::process (float* left, float* right, int numSamples) noexcept
{
    const bool stereo = right != nullptr;
    if (std::exchange (impl->stereo, stereo) != stereo)
        reset();

    const int solo = impl->solo.load (std::memory_order_relaxed);
    impl->params.soloBand = solo / 2 - 1;
    impl->params.deltaSolo = (solo & 1) != 0;
    const float* in[] { left, right };
    float* out[] { left, right };
    impl->dsp.process (in, out, stereo ? 2 : 1, numSamples, impl->params);
    for (const auto band : channelDigitalControls::kBands)
        impl->dynamicGain[static_cast<std::size_t> (band)].store (
            impl->dsp.getBandDynamicGain (band), std::memory_order_relaxed);
}

float ChannelDigitalEq::getInputPeakL() const noexcept { return impl->dsp.getInputPeakL(); }
float ChannelDigitalEq::getInputPeakR() const noexcept { return impl->dsp.getInputPeakR(); }
float ChannelDigitalEq::getOutputPeakL() const noexcept { return impl->dsp.getOutputPeakL(); }
float ChannelDigitalEq::getOutputPeakR() const noexcept { return impl->dsp.getOutputPeakR(); }
const duskaudio::SpectrumRing& ChannelDigitalEq::inputSpectrum() const noexcept { return impl->dsp.inputSpectrum(); }
const duskaudio::SpectrumRing& ChannelDigitalEq::outputSpectrum() const noexcept { return impl->dsp.outputSpectrum(); }
float ChannelDigitalEq::getBandDynamicGain (int band) const noexcept
{
    if (band < 0 || band >= duskaudio::MultiQDSP::NUM_BANDS)
        return 0.0f;
    return impl->dynamicGain[static_cast<std::size_t> (band)].load (std::memory_order_relaxed);
}

void ChannelDigitalEq::setSolo (int band, bool delta) noexcept
{
    const auto& bands = channelDigitalControls::kBands;
    const int value = std::find (bands.begin(), bands.end(), band) != bands.end() ? 2 * (band + 1) + (delta ? 1 : 0) : 0;
    impl->solo.store (value, std::memory_order_relaxed);
}

int ChannelDigitalEq::getSoloBand() const noexcept { return impl->solo.load (std::memory_order_relaxed) / 2 - 1; }
bool ChannelDigitalEq::getSoloDelta() const noexcept { return (impl->solo.load (std::memory_order_relaxed) & 1) != 0; }
}
