#pragma once

#include "../../session/ChannelDigitalControls.h"
#include <dsp/FourKEQDSP.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

namespace duskstudio::imgui::channelEqDaf
{
using Core = duskaudio::FourKEQDSP;
using Params = ChannelStripParams;
using EqFreq = Params::EqFreq;
using EqMode = Params::EqMode;

inline constexpr int kDigital = 0;
inline constexpr int kBrit = 2;

inline constexpr auto kDigitalToBrit = []
{
    std::array<int, kMqGlobalBase> indices {};
    for (auto& index : indices) index = -1;
    indices[mqidx::freq (0)] = kParamBritishHpfFreq;
    indices[mqidx::enabled (0)] = kParamBritishHpfEnabled;
    indices[mqidx::freq (7)] = kParamBritishLpfFreq;
    indices[mqidx::enabled (7)] = kParamBritishLpfEnabled;
    indices[mqidx::gain (1)] = kParamBritishLfGain;
    indices[mqidx::freq (1)] = kParamBritishLfFreq;
    indices[mqidx::shape (1)] = kParamBritishLfBell;
    indices[mqidx::gain (2)] = kParamBritishLmGain;
    indices[mqidx::freq (2)] = kParamBritishLmFreq;
    indices[mqidx::q (2)] = kParamBritishLmQ;
    indices[mqidx::gain (4)] = kParamBritishHmGain;
    indices[mqidx::freq (4)] = kParamBritishHmFreq;
    indices[mqidx::q (4)] = kParamBritishHmQ;
    indices[mqidx::gain (6)] = kParamBritishHfGain;
    indices[mqidx::freq (6)] = kParamBritishHfFreq;
    indices[mqidx::shape (6)] = kParamBritishHfBell;
    return indices;
}();

struct BandValue
{
    std::atomic<float> Params::* member = nullptr;
    float low = 0.0f;
    float high = 0.0f;
};

inline constexpr auto kBands = []
{
    std::array<BandValue, kParamBritishMode - kParamBritishHpfFreq> fields {};
    fields[kParamBritishLfGain - kParamBritishHpfFreq] = { &Params::lfGainDb, Params::kBandGainMin, Params::kBandGainMax };
    fields[kParamBritishLfFreq - kParamBritishHpfFreq] = { &Params::lfFreq, Params::kLfFreqMin, Params::kLfFreqMax };
    fields[kParamBritishLmGain - kParamBritishHpfFreq] = { &Params::lmGainDb, Params::kBandGainMin, Params::kBandGainMax };
    fields[kParamBritishLmFreq - kParamBritishHpfFreq] = { &Params::lmFreq, Params::kLmFreqMin, Params::kLmFreqMax };
    fields[kParamBritishLmQ - kParamBritishHpfFreq] = { &Params::lmQ, Params::kBandQMin, Params::kBandQMax };
    fields[kParamBritishHmGain - kParamBritishHpfFreq] = { &Params::hmGainDb, Params::kBandGainMin, Params::kBandGainMax };
    fields[kParamBritishHmFreq - kParamBritishHpfFreq] = { &Params::hmFreq, Params::kHmFreqMin, Params::kHmFreqMax };
    fields[kParamBritishHmQ - kParamBritishHpfFreq] = { &Params::hmQ, Params::kBandQMin, Params::kBandQMax };
    fields[kParamBritishHfGain - kParamBritishHpfFreq] = { &Params::hfGainDb, Params::kBandGainMin, Params::kBandGainMax };
    fields[kParamBritishHfFreq - kParamBritishHpfFreq] = { &Params::hfFreq, Params::kHfFreqMin, Params::kHfFreqMax };
    return fields;
}();

inline constexpr int parameterCount() noexcept { return ::kParamCount; }

inline int parameterIndex (std::string_view symbol) noexcept
{
    for (int i = 0; i < parameterCount(); ++i)
        if (symbol == kMqParams[i].id)
            return i;
    return -1;
}

inline BandValue bandValue (int index) noexcept
{
    const int band = index - kParamBritishHpfFreq;
    return band >= 0 && band < static_cast<int> (kBands.size())
         ? kBands[static_cast<std::size_t> (band)] : BandValue {};
}

inline float filterControl (const Params& params, bool highPass, bool digital) noexcept
{
    const auto& frequency = highPass ? params.hpfFreq : params.lpfFreq;
    if (digital)
        return frequency.load (std::memory_order_relaxed);

    float hz = 0.0f;
    const bool black = params.eqBlackMode.load (std::memory_order_relaxed);
    const auto& savedDial = highPass ? params.hpfDial : params.lpfDial;
    const float dial = savedDial.dialFor (frequency, black, hz);
    return dial > 0.0f ? dial : Core::controlForCalibratedFilterFrequency (
        hz / Core::filterCornerRatio (highPass, black), highPass, black);
}

inline float value (const Params& params, int index) noexcept
{
    if (index < 0 || index >= parameterCount()) return 0.0f;

    if (index == mqidx::enabled (3) || index == mqidx::enabled (5)) return 0.0f;
    if (index == mqidx::shape (1)) return static_cast<float> (channelDigitalControls::shape (params, 1));
    if (index == mqidx::shape (6)) return static_cast<float> (channelDigitalControls::shape (params, 6));

    const bool digital = index < kMqGlobalBase;
    const int control = digital ? kDigitalToBrit[static_cast<std::size_t> (index)] : index;
    if (const auto band = bandValue (control); band.member != nullptr)
        return (params.*band.member).load (std::memory_order_relaxed);

    const auto read = [] (const std::atomic<bool>& atom)
        { return atom.load (std::memory_order_relaxed) ? 1.0f : 0.0f; };
    switch (control)
    {
        case kParamBritishHpfFreq: return filterControl (params, true, digital);
        case kParamBritishLpfFreq: return filterControl (params, false, digital);
        case kParamBritishHpfEnabled: return read (params.hpfEnabled);
        case kParamBritishLpfEnabled: return read (params.lpfEnabled);
        case kParamBritishLfBell: return read (params.eqLfBell);
        case kParamBritishHfBell: return read (params.eqHfBell);
        case kParamBritishMode: return read (params.eqBlackMode);
        case kParamEqType: return static_cast<float> (params.eqMode() == EqMode::Digital ? kDigital : kBrit);
        case kParamBypass: return 1.0f - read (params.eqEnabled);
        default: break;
    }

    return channelDigitalControls::hasParameter (index)
        ? channelDigitalControls::value (params, index) : kMqParams[index].def;
}

inline void editFilterFrequency (Params& params, bool highPass, bool digital, float control) noexcept
{
    const bool black = params.eqBlackMode.load (std::memory_order_relaxed);
    const float hz = digital ? control : Core::hzForCalibratedFilterControl (
        std::clamp (control, highPass ? 16.0f : 3000.0f, highPass ? 350.0f : 15201.0f),
        highPass, black);
    const float low = highPass ? Params::kHpfMinHz : Params::kLpfMinHz;
    const float high = highPass ? Params::kHpfHeldMaxHz : Params::kLpfMaxHz;
    params.setEqFreq (highPass ? EqFreq::Hpf : EqFreq::Lpf, std::clamp (hz, low, high));
    if ((highPass ? params.hpfEnabled : params.lpfEnabled).load (std::memory_order_relaxed))
        params.eqEnabled.store (true, std::memory_order_release);
}

inline void edit (Params& params, int index, float requested) noexcept
{
    if (index < 0 || index >= parameterCount() || ! std::isfinite (requested)) return;

    const bool digital = index < kMqGlobalBase;
    const int control = digital ? kDigitalToBrit[static_cast<std::size_t> (index)] : index;
    const bool on = requested > 0.5f;
    const auto setSwitch = [&] (std::atomic<bool>& setting, bool engage)
    {
        setting.store (on, std::memory_order_relaxed);
        if (engage) params.eqEnabled.store (true, std::memory_order_release);
    };

    if (control == kParamBritishLfBell || control == kParamBritishHfBell)
    {
        const bool high = control == kParamBritishHfBell;
        const int shapeIndex = mqidx::shape (high ? 6 : 1);
        if (digital && requested >= 1.5f)
            channelDigitalControls::edit (params, shapeIndex, requested);
        else
        {
            params.digitalEq.values[static_cast<std::size_t> (shapeIndex)].store (ChannelDigitalEqState::kDefault,
                                                                                std::memory_order_relaxed);
            setSwitch (high ? params.eqHfBell : params.eqLfBell, true);
        }
        return;
    }

    if (channelDigitalControls::edit (params, index, requested)) return;

    switch (control)
    {
        case kParamBritishHpfFreq: editFilterFrequency (params, true, digital, requested); return;
        case kParamBritishLpfFreq: editFilterFrequency (params, false, digital, requested); return;
        case kParamBritishHpfEnabled: setSwitch (params.hpfEnabled, on); return;
        case kParamBritishLpfEnabled: setSwitch (params.lpfEnabled, on); return;
        case kParamBritishMode:
            params.setEqMode (on ? EqMode::GType : EqMode::EType);
            return;
        case kParamEqType:
            if (requested >= -0.5f && requested < 0.5f)
                params.setEqMode (EqMode::Digital);
            else if (requested >= 1.5f && requested < 2.5f)
                params.setEqMode (params.eqBlackMode.load (std::memory_order_relaxed) ? EqMode::GType : EqMode::EType);
            return;
        case kParamBypass: params.eqEnabled.store (! on, std::memory_order_release); return;
        default: break;
    }

    const auto band = bandValue (control);
    if (band.member == nullptr) return;
    const float clamped = std::clamp (requested, band.low, band.high);
    switch (control)
    {
        case kParamBritishLfFreq: params.moveEqFreq (EqFreq::Lf, clamped); break;
        case kParamBritishLmFreq: params.moveEqFreq (EqFreq::Lm, clamped); break;
        case kParamBritishHmFreq: params.moveEqFreq (EqFreq::Hm, clamped); break;
        case kParamBritishHfFreq: params.moveEqFreq (EqFreq::Hf, clamped); break;
        default: params.moveEqBand (params.*band.member, clamped); break;
    }
}
}
