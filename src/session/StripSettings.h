#pragma once

#include "ChannelDigitalEqState.h"
#include "CompParams.h"

#include <array>
#include <cstdint>

namespace duskstudio
{
struct ChannelStripParams;

// Names one set of channel settings: phase, insert, gate, EQ and compressor.
// 0 = unknown.
using StripSettingsId = std::uint64_t;

// An id not used before in this session or any other, so a region pasted from
// another session never matches a strip here. Message thread only.
StripSettingsId newStripSettingsId();

// One set of channel settings as plain values: everything a strip does to its
// signal before the fader, which is what PRINT puts into a take. The insert
// itself is the track's, so a set only says whether it is bypassed. Members are
// named as in ChannelStripParams. Message thread only.
struct StripSettings
{
    struct DigitalEq
    {
        ChannelDigitalEqState::Snapshot values {};
        std::array<int, 3> presets {};
    };

    // What a new strip holds.
    StripSettings();
    explicit StripSettings (const ChannelStripParams& strip) noexcept;
    // A strip that leaves its signal as it is: a new strip's settings, with the
    // insert bypassed.
    static const StripSettings& clean();

    // Its key source goes with it, so a set a track keeps must hold one
    // Session::canKeyTrackFrom allows.
    void putOn (ChannelStripParams& strip) const noexcept;
    // Every setting is the same, whatever the sets are called.
    bool sameAs (const StripSettings& other) const noexcept;

    StripSettingsId id = 0;

    bool phaseInvert = false;
    bool insertBypassed = false;

    float gateThresholdDb = 0.0f, gateAttackMs = 0.0f, gateReleaseMs = 0.0f;
    bool  gateEnabled = false;

    bool  hpfEnabled = false, lpfEnabled = false;
    float hpfFreq = 0.0f, lpfFreq = 0.0f;
    float lfGainDb = 0.0f, lfFreq = 0.0f;
    float lmGainDb = 0.0f, lmFreq = 0.0f, lmQ = 0.0f;
    float hmGainDb = 0.0f, hmFreq = 0.0f, hmQ = 0.0f;
    float hfGainDb = 0.0f, hfFreq = 0.0f;
    bool  eqLfBell = false, eqHfBell = false;
    DigitalEq digitalEq;
    bool  eqBlackMode = false, eqDigitalMode = false, eqEnabled = false;
    // LegacyEqDial::raw.
    std::uint64_t hpfDial = 0, lpfDial = 0;

    bool compEnabled = false;
    int  compMode = 0;
    bool compModePicked = false;
    CompParams::Values comp {};
    int  compKeySource = 0;
    bool compKeyListen = false;
};
} // namespace duskstudio
