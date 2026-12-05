#pragma once

#include "../../session/Session.h"

// The console's controls automation does not record: EQ, filters, the
// compressor, the routing and the switches. Each write does what the JUCE strip
// does on the same edit, engaging the EQ or the compressor where a user move
// would. Message thread only.
namespace duskstudio::console
{
struct Parameter
{
    enum class Kind
    {
        // Channel, index = track. Bands count 0 HF, 1 HM, 2 LM, 3 LF, as sub.
        eqBandGain, eqBandFreq, eqBandQ,
        eqBandBell,          // sub 0 (HF) or 3 (LF); 1 is bell, 0 shelf
        hpfFreq, lpfFreq, hpfEnabled, lpfEnabled,
        eqEnabled,
        eqType,              // ChannelStripParams::EqMode
        eqReset,             // every EQ control to its default; the EQ stays engaged or not
        compEnabled,
        compParam,           // sub = CompParamId; a move engages the compressor
        inputMonitor, printEffects, phaseInvert,
        busAssign,           // sub = bus
        auxSendsEnabled,
        auxSendPreFader,     // sub = send; 1 taps before the fader
        automationMode,      // AutomationMode

        // Bus, index = bus. Bands sub 0 LF, 1 mid, 2 HF.
        busEqGain, busHpf, busEqEnabled, busCompEnabled,
        busCompParam,        // sub = CompParamId; the threshold engages the compressor
        busEqReset,          // the highpass OFF and the bands flat; the EQ stays engaged or not
        busSolo, busAutomationMode,

        // Master.
        masterCompEnabled,
        masterCompParam,     // sub = CompParamId; the threshold engages the compressor
        masterEqEnabled, masterMono, masterAutomationMode,

        // Aux lane, index = lane.
        auxReturnLevel, auxMute
    };

    Kind kind = Kind::eqBandGain;
    int index = 0;
    int sub = 0;
};

// Where a mid band's Q knob returns on a double-click or a reset.
inline constexpr float kEqBandQDefault = 0.7f;

// False when the index or sub names nothing.
bool applyParameter (Session& session, const Parameter& parameter, float amount);
// What applyParameter last stored, as the control shows it.
float readParameter (const Session& session, const Parameter& parameter);
} // namespace duskstudio::console
