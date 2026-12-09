#pragma once

#include "../../../dsp/ChannelDigitalEq.h"

inline constexpr auto multiQGetInputPeakL = +[](void* instance) noexcept
{
    return static_cast<duskstudio::ChannelDigitalEq*> (instance)->getInputPeakL();
};
inline constexpr auto multiQGetInputPeakR = +[](void* instance) noexcept
{
    return static_cast<duskstudio::ChannelDigitalEq*> (instance)->getInputPeakR();
};
inline constexpr auto multiQGetOutputPeakL = +[](void* instance) noexcept
{
    return static_cast<duskstudio::ChannelDigitalEq*> (instance)->getOutputPeakL();
};
inline constexpr auto multiQGetOutputPeakR = +[](void* instance) noexcept
{
    return static_cast<duskstudio::ChannelDigitalEq*> (instance)->getOutputPeakR();
};
inline constexpr auto multiQGetOutputSpectrum = +[](void* instance) noexcept
{
    return &static_cast<duskstudio::ChannelDigitalEq*> (instance)->outputSpectrum();
};
inline constexpr auto multiQGetInputSpectrum = +[](void* instance) noexcept
{
    return &static_cast<duskstudio::ChannelDigitalEq*> (instance)->inputSpectrum();
};
inline constexpr auto multiQGetBandDynGain = +[](void* instance, int band) noexcept
{
    return static_cast<duskstudio::ChannelDigitalEq*> (instance)->getBandDynamicGain (band);
};
inline constexpr auto multiQSetSolo = +[](void* instance, int band, bool delta) noexcept
{
    static_cast<duskstudio::ChannelDigitalEq*> (instance)->setSolo (band, delta);
};
inline constexpr auto multiQGetSoloBand = +[](void* instance) noexcept
{
    return static_cast<duskstudio::ChannelDigitalEq*> (instance)->getSoloBand();
};
inline constexpr auto multiQGetSoloDelta = +[](void* instance) noexcept
{
    return static_cast<duskstudio::ChannelDigitalEq*> (instance)->getSoloDelta();
};

// The donor source also compiles the Match and limiter pages for the plug-in.
inline constexpr void (*multiQMatchStartLearnCurrent)(void*, bool) noexcept = nullptr;
inline constexpr void (*multiQMatchStartLearnReference)(void*, bool) noexcept = nullptr;
inline constexpr bool (*multiQMatchCompute)(void*) noexcept = nullptr;
inline constexpr void (*multiQMatchClear)(void*) noexcept = nullptr;
inline constexpr bool (*multiQMatchIsLearning)(void*) noexcept = nullptr;
inline constexpr bool (*multiQMatchIsLearningCurrent)(void*) noexcept = nullptr;
inline constexpr bool (*multiQMatchIsLearningReference)(void*) noexcept = nullptr;
inline constexpr int (*multiQMatchFrameCount)(void*) noexcept = nullptr;
inline constexpr bool (*multiQMatchHasCurrent)(void*) noexcept = nullptr;
inline constexpr bool (*multiQMatchHasReference)(void*) noexcept = nullptr;
inline constexpr bool (*multiQMatchHasCorrection)(void*) noexcept = nullptr;
inline constexpr void (*multiQMatchGetCurrentDb)(void*, float*, int) noexcept = nullptr;
inline constexpr void (*multiQMatchGetReferenceDb)(void*, float*, int) noexcept = nullptr;
inline constexpr void (*multiQMatchGetCorrectionDb)(void*, float*, int) noexcept = nullptr;
inline constexpr float (*multiQGetLimiterGR)(void*) noexcept = nullptr;
