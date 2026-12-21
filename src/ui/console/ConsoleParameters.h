#pragma once

#include "../../engine/builtin/DafPlugin.h"
#include "../../session/Session.h"

#include <functional>
#include <string>
#include <vector>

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
        // Channel, index = track.
        gateEnabled, gateThresholdDb, gateAttackMs, gateReleaseMs,
        // EQ bands count 0 HF, 1 HM, 2 LM, 3 LF, as sub.
        eqBandGain, eqBandFreq, eqBandQ,
        eqBandBell,          // sub 0 (HF) or 3 (LF); 1 is bell, 0 shelf
        hpfFreq, lpfFreq, hpfEnabled, lpfEnabled,
        eqEnabled,
        eqType,              // ChannelStripParams::EqMode
        eqReset,             // every EQ control to its default; the EQ stays engaged or not
        compEnabled,
        compParam,           // sub = CompParamId; a move engages the compressor
        compMode,            // 0 Opto, 1 FET, 2 VCA, 6 Digital
        // Back to the plug-in's default: sub = CompParamId for one control, -1 for
        // every control of the stage. The compressor stays engaged or not as it was.
        compReset,
        compKeySource,       // -1 for the strip input, otherwise a source track index
        compKeyListen,
        inputMonitor, printEffects, phaseInvert,
        busAssign,           // sub = bus
        auxSendsEnabled,
        auxSendPreFader,     // sub = send; 1 taps before the fader
        automationMode,      // AutomationMode

        // Bus, index = bus. Bands sub 0 LF, 1 mid, 2 HF.
        busEqGain, busHpf, busEqEnabled, busCompEnabled,
        busCompParam,        // sub = CompParamId; the threshold engages the compressor
        busCompReset,        // as compReset
        busCompKeySource, busCompKeyListen,
        busEqReset,          // the highpass OFF and the bands flat; the EQ stays engaged or not
        busSolo, busAutomationMode,

        // Master.
        masterCompEnabled,
        masterCompParam,     // sub = CompParamId; the threshold engages the compressor
        masterCompReset,     // as compReset
        masterEqEnabled, masterMono, masterAutomationMode,
        masterMute,
        masterEqControl,     // sub = MasterEqControl; a move engages the EQ
        masterEqReset,       // the Tube EQ, midrange included, to its defaults; engaged or not as it was
        masterTapeEnabled,
        masterTapeParam,     // sub = Tape Machine 2's parameter index; a move engages the tape

        // Aux lane, index = lane.
        auxReturnLevel, auxMute
    };

    Kind kind = Kind::eqBandGain;
    int index = 0;
    int sub = 0;
};

// Where a mid band's Q knob returns on a double-click or a reset.
inline constexpr float kEqBandQDefault = 0.7f;

// The Tube EQ controls the master strip shows, as the sub of masterEqControl. A
// gain runs 0 to 10; a frequency is in hertz and lands on the nearest step.
enum class MasterEqControl
{
    lfBoost, lfAtten, lfFreq,
    hfBoost, hfBoostFreq, hfAtten, hfAttenFreq,
    count
};

// The steps a frequency control offers, rising; null for a gain.
const float* masterEqSteps (MasterEqControl control, int& count) noexcept;
// The index of the step nearest hz; 0 for a gain.
int masterEqNearestStep (MasterEqControl control, float hz) noexcept;
// "lfBoost", "hfAttenFreq": the control's id under master.eq.
const char* masterEqName (MasterEqControl control) noexcept;

// The master tape's strip controls, by Tape Machine 2's own parameter indices.
// Only the engine's MasterTape knows the session value behind an index, so the
// host fills read and write from it; without them a tape write does nothing.
struct TapeBinding
{
    std::vector<builtin::DafParamDesc> params;
    int input = -1, output = -1, bias = -1, autoBias = -1, link = -1, machine = -1, speed = -1;

    std::function<float (const MasterBusParams& master, int index)> read;
    std::function<void (MasterBusParams& master, int index, float value)> write;
    // The plug-in's own text for a value, and typed text back to a value.
    std::function<std::string (int index, float value)> text;
    std::function<bool (int index, const std::string& text, float& value)> parse;

    // Every strip control is there, the machine is a choice of two and each speed
    // has its label: what the strip needs to show the controls at all.
    bool complete() const noexcept;
    const builtin::DafParamDesc* param (int index) const noexcept;

    // The machine's second choice is the American deck.
    bool american (float machine) const noexcept;
    // The speed list's entry a stored value picks; -1 for none.
    int speedChoice (float stored) const noexcept;
    // 15 IPS, which the Swiss deck runs a stored 3.75 at; -1 when the list has none.
    int defaultSpeedChoice() const noexcept;
    // 3.75 IPS, which only the American deck runs.
    bool slowSpeed (int choice) const noexcept;
    // The entry's label, " IPS" dropped; empty for none.
    std::string speedLabel (int choice) const;
};

// Finds the strip's controls among the plug-in's parameters by their symbols.
TapeBinding bindTape (std::vector<builtin::DafParamDesc> params);

// False when the index or sub names nothing. A tape parameter needs `tape`.
bool applyParameter (Session& session, const Parameter& parameter, float amount, const TapeBinding* tape = nullptr);
// What applyParameter last stored, as the control shows it.
float readParameter (const Session& session, const Parameter& parameter, const TapeBinding* tape = nullptr);
} // namespace duskstudio::console
