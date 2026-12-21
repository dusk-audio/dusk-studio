#include "ConsoleParameters.h"

#include "../../engine/CompModeMap.h"

#if DUSKSTUDIO_HAS_DUSK_DSP
 #include "../../session/ChannelDigitalControls.h"
#endif

#include <algorithm>
#include <cmath>
#include <iterator>

namespace duskstudio::console
{
namespace
{
constexpr auto kRelaxed = std::memory_order_relaxed;
using EqFreq = ChannelStripParams::EqFreq;
using Kind = Parameter::Kind;

constexpr EqFreq kBandFreqs[4] { EqFreq::Hf, EqFreq::Hm, EqFreq::Lm, EqFreq::Lf };

template <typename Strip>
auto bandGain (Strip& strip, int band) noexcept -> decltype (&strip.hfGainDb)
{
    switch (band)
    {
        case 0: return &strip.hfGainDb;
        case 1: return &strip.hmGainDb;
        case 2: return &strip.lmGainDb;
        case 3: return &strip.lfGainDb;
        default: return nullptr;
    }
}

template <typename Strip>
auto bandQ (Strip& strip, int band) noexcept -> decltype (&strip.hmQ)
{
    return band == 1 ? &strip.hmQ : band == 2 ? &strip.lmQ : nullptr;
}

template <typename Bus>
auto busBandGain (Bus& bus, int band) noexcept -> decltype (&bus.eqLfGainDb)
{
    return band == 0 ? &bus.eqLfGainDb : band == 1 ? &bus.eqMidGainDb : band == 2 ? &bus.eqHfGainDb : nullptr;
}

bool validCompParam (int sub) noexcept
{
    return sub >= 0 && sub < (int) kCompParamCount;
}

bool resetComp (CompParams& comp, CompStage stage, int sub) noexcept
{
    if (sub == -1)
    {
        comp.resetToDefaults (stage);
        return true;
    }
    if (! validCompParam (sub)) return false;
    comp.set ((CompParamId) sub, compParamSpec ((CompParamId) sub).hostDefault);
    return true;
}

bool channelBell (const ChannelStripParams& strip, bool high) noexcept
{
   #if DUSKSTUDIO_HAS_DUSK_DSP
    if (strip.eqMode() == ChannelStripParams::EqMode::Digital)
        return channelDigitalControls::shape (strip, high ? 6 : 1) != 0;
   #endif
    return (high ? strip.eqHfBell : strip.eqLfBell).load (kRelaxed);
}

// The JUCE strip's detents, which the Tube EQ snaps to as well.
constexpr float kLfFreqSteps[] { 20.0f, 30.0f, 60.0f, 100.0f };
constexpr float kHfBoostFreqSteps[] { 3000.0f, 4000.0f, 5000.0f, 8000.0f, 10000.0f, 12000.0f, 16000.0f };
constexpr float kHfAttenFreqSteps[] { 5000.0f, 10000.0f, 20000.0f };

template <typename Master>
auto masterEqAtom (Master& master, int control) noexcept -> decltype (&master.eqLfBoost)
{
    switch ((MasterEqControl) control)
    {
        case MasterEqControl::lfBoost: return &master.eqLfBoost;
        case MasterEqControl::lfAtten: return &master.eqLfAtten;
        case MasterEqControl::lfFreq: return &master.eqLfFreq;
        case MasterEqControl::hfBoost: return &master.eqHfBoost;
        case MasterEqControl::hfBoostFreq: return &master.eqHfBoostFreq;
        case MasterEqControl::hfAtten: return &master.eqHfAtten;
        case MasterEqControl::hfAttenFreq: return &master.eqHfAttenFreq;
        case MasterEqControl::count: break;
    }
    return nullptr;
}

float masterEqStored (MasterEqControl control, float amount) noexcept
{
    int count = 0;
    const float* steps = masterEqSteps (control, count);
    if (steps == nullptr) return std::clamp (amount, 0.0f, 10.0f);
    return steps[masterEqNearestStep (control, amount)];
}

void resetMasterEq (MasterBusParams& master) noexcept
{
    static const MasterBusParams defaults;
    for (auto member : { &MasterBusParams::eqLfBoost, &MasterBusParams::eqLfAtten, &MasterBusParams::eqLfFreq,
                         &MasterBusParams::eqHfBoost, &MasterBusParams::eqHfBoostFreq,
                         &MasterBusParams::eqHfBoostBandwidth, &MasterBusParams::eqHfAtten,
                         &MasterBusParams::eqHfAttenFreq, &MasterBusParams::eqOutputGainDb,
                         &MasterBusParams::eqMidLowFreq, &MasterBusParams::eqMidLowPeak,
                         &MasterBusParams::eqMidDipFreq, &MasterBusParams::eqMidDip,
                         &MasterBusParams::eqMidHighFreq, &MasterBusParams::eqMidHighPeak })
        (master.*member).store ((defaults.*member).load (kRelaxed), kRelaxed);
    master.eqMidEnabled.store (defaults.eqMidEnabled.load (kRelaxed), kRelaxed);
    master.eqMidIn.store (defaults.eqMidIn.load (kRelaxed), kRelaxed);
}

bool tapeLinked (const MasterBusParams& master, const TapeBinding& tape)
{
    return tape.link >= 0 && tape.read (master, tape.link) >= 0.5f;
}

// As the JUCE strip edits the tape: a hand-set bias waits for AUTO BIAS to be off,
// and with the gains linked OUTPUT moves INPUT the other way.
bool writeTape (MasterBusParams& master, const TapeBinding& tape, int index, float value)
{
    if (! tape.read || ! tape.write || tape.param (index) == nullptr) return false;
    if (index == tape.bias && tape.autoBias >= 0 && tape.read (master, tape.autoBias) >= 0.5f) return false;
    if (index == tape.output && tapeLinked (master, tape))
        tape.write (master, tape.input, -value);
    else
        tape.write (master, index, value);
    master.tapeEnabled.store (true, kRelaxed);
    return true;
}

float readTape (const MasterBusParams& master, const TapeBinding& tape, int index)
{
    if (! tape.read || tape.param (index) == nullptr) return 0.0f;
    if (index == tape.output && tapeLinked (master, tape)) return -tape.read (master, tape.input);
    return tape.read (master, index);
}

void setChannelBell (ChannelStripParams& strip, bool high, bool bell) noexcept
{
    // The shelf/bell switch is the British one in every type: a Digital shape a
    // session carried goes back to its default.
   #if DUSKSTUDIO_HAS_DUSK_DSP
    strip.digitalEq.values[(std::size_t) mqidx::shape (high ? 6 : 1)].store (ChannelDigitalEqState::kDefault, kRelaxed);
   #endif
    (high ? strip.eqHfBell : strip.eqLfBell).store (bell, kRelaxed);
    strip.eqEnabled.store (true, std::memory_order_release);
}
// What the JUCE strip's Reset EQ does: each knob back to its double-click value
// through the path a turn takes, the shapes to shelf and the Digital controls to
// their defaults. The knobs engage the EQ as they move, so the engage switch is
// put back afterwards.
void resetChannelEq (ChannelStripParams& strip) noexcept
{
    using P = ChannelStripParams;
    const bool wasEnabled = strip.eqEnabled.load (kRelaxed);
    strip.moveEqFreq (EqFreq::Hpf, P::kHpfOffHz);
    strip.moveEqFreq (EqFreq::Lpf, P::kLpfOffHz);
    static constexpr float kFreqDefaults[4] { P::kHfFreqDefault, P::kHmFreqDefault, P::kLmFreqDefault,
                                              P::kLfFreqDefault };
    for (int band = 0; band < 4; ++band)
    {
        strip.moveEqBand (*bandGain (strip, band), 0.0f);
        strip.moveEqFreq (kBandFreqs[band], kFreqDefaults[band]);
        if (auto* q = bandQ (strip, band)) strip.moveEqBand (*q, kEqBandQDefault);
    }
    strip.eqLfBell.store (false, kRelaxed);
    strip.eqHfBell.store (false, kRelaxed);
    strip.digitalEq.reset();
    strip.eqEnabled.store (wasEnabled, std::memory_order_release);
}
} // namespace

const float* masterEqSteps (MasterEqControl control, int& count) noexcept
{
    switch (control)
    {
        case MasterEqControl::lfFreq: count = (int) std::size (kLfFreqSteps); return kLfFreqSteps;
        case MasterEqControl::hfBoostFreq: count = (int) std::size (kHfBoostFreqSteps); return kHfBoostFreqSteps;
        case MasterEqControl::hfAttenFreq: count = (int) std::size (kHfAttenFreqSteps); return kHfAttenFreqSteps;
        case MasterEqControl::lfBoost:
        case MasterEqControl::lfAtten:
        case MasterEqControl::hfBoost:
        case MasterEqControl::hfAtten:
        case MasterEqControl::count: break;
    }
    count = 0;
    return nullptr;
}

int masterEqNearestStep (MasterEqControl control, float hz) noexcept
{
    int count = 0;
    const float* steps = masterEqSteps (control, count);
    int best = 0;
    for (int i = 1; i < count; ++i)
        if (std::abs (steps[i] - hz) < std::abs (steps[best] - hz)) best = i;
    return best;
}

const char* masterEqName (MasterEqControl control) noexcept
{
    static constexpr const char* kNames[] { "lfBoost", "lfAtten", "lfFreq", "hfBoost", "hfBoostFreq", "hfAtten",
                                            "hfAttenFreq" };
    return kNames[std::clamp ((int) control, 0, (int) MasterEqControl::count - 1)];
}

const builtin::DafParamDesc* TapeBinding::param (int index) const noexcept
{
    return index >= 0 && index < (int) params.size() ? &params[(std::size_t) index] : nullptr;
}

bool TapeBinding::complete() const noexcept
{
    if (std::min ({ input, output, bias, autoBias, link, machine, speed }) < 0) return false;
    const auto& choices = params[(std::size_t) speed];
    return params[(std::size_t) machine].enumValues.size() == 2 && ! choices.enumValues.empty()
        && choices.enumLabels.size() == choices.enumValues.size();
}

bool TapeBinding::american (float value) const noexcept
{
    const auto* p = param (machine);
    return p != nullptr && p->enumValues.size() == 2 && std::abs (value - p->enumValues[1]) < 0.01f;
}

int TapeBinding::speedChoice (float stored) const noexcept
{
    const auto* p = param (speed);
    if (p == nullptr) return -1;
    for (std::size_t i = 0; i < p->enumValues.size(); ++i)
        if (std::abs (p->enumValues[i] - stored) < 0.01f) return (int) i;
    return -1;
}

int TapeBinding::defaultSpeedChoice() const noexcept
{
    const auto* p = param (speed);
    if (p == nullptr) return -1;
    for (std::size_t i = 0; i < p->enumLabels.size(); ++i)
        if (p->enumLabels[i] == "15 IPS") return (int) i;
    return -1;
}

bool TapeBinding::slowSpeed (int choice) const noexcept
{
    const auto* p = param (speed);
    return p != nullptr && choice >= 0 && choice < (int) p->enumLabels.size()
        && p->enumLabels[(std::size_t) choice] == "3.75 IPS";
}

std::string TapeBinding::speedLabel (int choice) const
{
    const auto* p = param (speed);
    if (p == nullptr || choice < 0 || choice >= (int) p->enumLabels.size()) return {};
    const auto& label = p->enumLabels[(std::size_t) choice];
    return label.substr (0, label.find (" IPS"));
}

TapeBinding bindTape (std::vector<builtin::DafParamDesc> params)
{
    TapeBinding tape;
    tape.params = std::move (params);
    const auto find = [&tape] (const char* symbol)
    {
        for (std::size_t i = 0; i < tape.params.size(); ++i)
        {
            const auto& p = tape.params[i];
            if (p.symbol == symbol && ! p.isOutput && ! p.isHidden) return (int) i;
        }
        return -1;
    };
    tape.input = find ("inputGain");
    tape.output = find ("outputGain");
    tape.bias = find ("bias");
    tape.autoBias = find ("autoCal");
    tape.link = find ("autoComp");
    tape.machine = find ("tapeMachine");
    tape.speed = find ("tapeSpeed");
    return tape;
}

bool applyParameter (Session& session, const Parameter& p, float amount, const TapeBinding* tape)
{
    if (! std::isfinite (amount)) return false;
    const bool on = amount >= 0.5f;
    const bool track = p.index >= 0 && p.index < SessionLayout::kNumTracks;
    const bool bus = p.index >= 0 && p.index < SessionLayout::kNumBuses;
    switch (p.kind)
    {
        case Kind::gateEnabled:
            if (! track) return false;
            session.track (p.index).strip.gateEnabled.store (on, std::memory_order_release);
            return true;
        case Kind::gateThresholdDb:
            if (! track) return false;
            session.track (p.index).strip.gateThresholdDb.store (
                std::clamp (amount, StripGate::kMinThresholdDb, StripGate::kMaxThresholdDb), kRelaxed);
            return true;
        case Kind::gateAttackMs:
            if (! track) return false;
            session.track (p.index).strip.gateAttackMs.store (
                std::clamp (amount, StripGate::kMinAttackMs, StripGate::kMaxAttackMs), kRelaxed);
            return true;
        case Kind::gateReleaseMs:
            if (! track) return false;
            session.track (p.index).strip.gateReleaseMs.store (
                std::clamp (amount, StripGate::kMinReleaseMs, StripGate::kMaxReleaseMs), kRelaxed);
            return true;
        case Kind::eqBandGain:
            if (! track || bandGain (session.track (p.index).strip, p.sub) == nullptr) return false;
            session.track (p.index).strip.moveEqBand (*bandGain (session.track (p.index).strip, p.sub), amount);
            return true;
        case Kind::eqBandFreq:
            if (! track || p.sub < 0 || p.sub > 3) return false;
            session.track (p.index).strip.moveEqFreq (kBandFreqs[p.sub], amount);
            return true;
        case Kind::eqBandQ:
            if (! track || bandQ (session.track (p.index).strip, p.sub) == nullptr) return false;
            session.track (p.index).strip.moveEqBand (*bandQ (session.track (p.index).strip, p.sub), amount);
            return true;
        case Kind::eqBandBell:
            if (! track || (p.sub != 0 && p.sub != 3)) return false;
            setChannelBell (session.track (p.index).strip, p.sub == 0, on);
            return true;
        case Kind::hpfFreq:
        case Kind::lpfFreq:
            if (! track) return false;
            session.track (p.index).strip.moveEqFreq (p.kind == Kind::hpfFreq ? EqFreq::Hpf : EqFreq::Lpf, amount);
            return true;
        case Kind::hpfEnabled:
        case Kind::lpfEnabled:
        {
            if (! track) return false;
            auto& strip = session.track (p.index).strip;
            (p.kind == Kind::hpfEnabled ? strip.hpfEnabled : strip.lpfEnabled).store (on, kRelaxed);
            if (on) strip.eqEnabled.store (true, std::memory_order_release);
            return true;
        }
        case Kind::eqEnabled:
            if (! track) return false;
            session.track (p.index).strip.eqEnabled.store (on, std::memory_order_release);
            return true;
        case Kind::eqType:
        {
            const int mode = (int) std::lround (amount);
            if (! track || mode < 0 || mode > 2) return false;
            session.track (p.index).strip.setEqMode ((ChannelStripParams::EqMode) mode);
            return true;
        }
        case Kind::eqReset:
            if (! track) return false;
            resetChannelEq (session.track (p.index).strip);
            return true;
        case Kind::compEnabled:
            if (! track) return false;
            session.track (p.index).strip.compEnabled.store (on, kRelaxed);
            return true;
        case Kind::compParam:
        {
            if (! track || ! validCompParam (p.sub)) return false;
            auto& strip = session.track (p.index).strip;
            const auto id = (CompParamId) p.sub;
            strip.comp.set (id, amount);
            // Turning LIMIT off is not a request for the compressor.
            if (id != CompParamId::OptoLimit || on) strip.armComp();
            return true;
        }
        case Kind::compMode:
        {
            if (! track || amount < 0 || amount > comp::kDigitalMode) return false;
            const int mode = (int) std::lround (amount);
            if (mode != comp::stripModeOrClamped (mode)) return false;
            auto& strip = session.track (p.index).strip;
            strip.compMode.store (mode, kRelaxed);
            strip.compModePicked.store (true, kRelaxed);
            return true;
        }
        case Kind::compReset:
            return track && resetComp (session.track (p.index).strip.comp, CompStage::Strip, p.sub);
        case Kind::compKeySource:
            return track && amount >= ChannelStripParams::kNoKeySource && amount < SessionLayout::kNumTracks
                && session.setTrackKeySource (p.index, static_cast<int> (std::lround (amount)));
        case Kind::compKeyListen:
            if (! track) return false;
            session.track (p.index).strip.compKeyListen.store (on, kRelaxed);
            return true;
        case Kind::inputMonitor:
            if (! track) return false;
            session.track (p.index).inputMonitor.store (on, kRelaxed);
            return true;
        case Kind::printEffects:
            if (! track) return false;
            session.track (p.index).printEffects.store (on, kRelaxed);
            return true;
        case Kind::phaseInvert:
            if (! track) return false;
            session.track (p.index).strip.phaseInvert.store (on, kRelaxed);
            return true;
        case Kind::busAssign:
            if (! track || p.sub < 0 || p.sub >= ChannelStripParams::kNumBuses) return false;
            session.track (p.index).strip.busAssign[(std::size_t) p.sub].store (on, kRelaxed);
            return true;
        case Kind::auxSendsEnabled:
            if (! track) return false;
            session.track (p.index).strip.auxSendsBypassed.store (! on, std::memory_order_release);
            return true;
        case Kind::auxSendPreFader:
            if (! track || p.sub < 0 || p.sub >= ChannelStripParams::kNumAuxSends) return false;
            session.track (p.index).strip.auxSendPreFader[(std::size_t) p.sub].store (on, kRelaxed);
            return true;
        case Kind::automationMode:
        {
            const int mode = (int) std::lround (amount);
            if (! track || mode < 0 || mode > 3) return false;
            session.track (p.index).automationMode.store (mode, kRelaxed);
            return true;
        }

        case Kind::busEqGain:
            if (! bus || busBandGain (session.bus (p.index).strip, p.sub) == nullptr) return false;
            session.bus (p.index).strip.moveEqGain (*busBandGain (session.bus (p.index).strip, p.sub), amount);
            return true;
        case Kind::busHpf:
            if (! bus) return false;
            session.bus (p.index).strip.moveHpf (amount);
            return true;
        case Kind::busEqEnabled:
            if (! bus) return false;
            session.bus (p.index).strip.eqEnabled.store (on, std::memory_order_release);
            return true;
        case Kind::busCompEnabled:
            if (! bus) return false;
            session.bus (p.index).strip.compEnabled.store (on, std::memory_order_release);
            return true;
        case Kind::busCompParam:
        {
            if (! bus || ! validCompParam (p.sub)) return false;
            auto& strip = session.bus (p.index).strip;
            strip.comp.set ((CompParamId) p.sub, amount);
            if ((CompParamId) p.sub == CompParamId::BusThreshold)
                strip.compEnabled.store (true, std::memory_order_release);
            return true;
        }
        case Kind::busCompReset:
            return bus && resetComp (session.bus (p.index).strip.comp, CompStage::Bus, p.sub);
        case Kind::busCompKeySource:
            return bus && amount >= ChannelStripParams::kNoKeySource && amount < SessionLayout::kNumTracks
                && session.setBusKeySource (p.index, static_cast<int> (std::lround (amount)));
        case Kind::busCompKeyListen:
            if (! bus) return false;
            session.bus (p.index).strip.compKeyListen.store (on, kRelaxed);
            return true;
        case Kind::busEqReset:
        {
            if (! bus) return false;
            auto& strip = session.bus (p.index).strip;
            strip.hpfEnabled.store (false, kRelaxed);
            strip.hpfFreq.store (BusParams::kHpfOffHz, kRelaxed);
            strip.eqLfGainDb.store (0.0f, kRelaxed);
            strip.eqMidGainDb.store (0.0f, kRelaxed);
            strip.eqHfGainDb.store (0.0f, kRelaxed);
            return true;
        }
        case Kind::busSolo:
            if (! bus) return false;
            session.setBusSoloed (p.index, on);
            return true;
        case Kind::busAutomationMode:
        {
            const int mode = (int) std::lround (amount);
            if (! bus || mode < 0 || mode > 3) return false;
            session.bus (p.index).strip.automationMode.store (mode, kRelaxed);
            return true;
        }

        case Kind::masterCompEnabled:
            session.master().compEnabled.store (on, kRelaxed);
            return true;
        case Kind::masterCompParam:
            if (! validCompParam (p.sub)) return false;
            session.master().comp.set ((CompParamId) p.sub, amount);
            if ((CompParamId) p.sub == CompParamId::BusThreshold)
                session.master().compEnabled.store (true, kRelaxed);
            return true;
        case Kind::masterCompReset:
            return resetComp (session.master().comp, CompStage::Bus, p.sub);
        case Kind::masterEqEnabled:
            session.master().eqEnabled.store (on, kRelaxed);
            return true;
        case Kind::masterMono:
            session.master().monoSum.store (on, kRelaxed);
            return true;
        case Kind::masterAutomationMode:
        {
            const int mode = (int) std::lround (amount);
            if (mode < 0 || mode > 3) return false;
            session.master().automationMode.store (mode, kRelaxed);
            return true;
        }
        case Kind::masterMute:
            session.master().mute.store (on, std::memory_order_release);
            return true;
        case Kind::masterEqControl:
        {
            auto* atom = masterEqAtom (session.master(), p.sub);
            if (atom == nullptr) return false;
            atom->store (masterEqStored ((MasterEqControl) p.sub, amount), kRelaxed);
            session.master().eqEnabled.store (true, std::memory_order_release);
            return true;
        }
        case Kind::masterEqReset:
            resetMasterEq (session.master());
            return true;
        case Kind::masterTapeEnabled:
            session.master().tapeEnabled.store (on, kRelaxed);
            return true;
        case Kind::masterTapeParam:
            return tape != nullptr && writeTape (session.master(), *tape, p.sub, amount);

        case Kind::auxReturnLevel:
            if (p.index < 0 || p.index >= Session::kNumAuxLanes) return false;
            session.auxLane (p.index).params.returnLevelDb.store (amount, kRelaxed);
            return true;
        case Kind::auxMute:
            if (p.index < 0 || p.index >= Session::kNumAuxLanes) return false;
            session.auxLane (p.index).params.mute.store (on, kRelaxed);
            return true;
    }
    return false;
}

float readParameter (const Session& session, const Parameter& p, const TapeBinding* tape)
{
    const bool track = p.index >= 0 && p.index < SessionLayout::kNumTracks;
    const bool bus = p.index >= 0 && p.index < SessionLayout::kNumBuses;
    const auto flag = [] (bool v) { return v ? 1.0f : 0.0f; };
    if (! track && p.kind <= Kind::automationMode) return 0.0f;
    if (! bus && p.kind >= Kind::busEqGain && p.kind <= Kind::busAutomationMode) return 0.0f;
    const auto& s = session;
    switch (p.kind)
    {
        case Kind::gateEnabled: return flag (s.track (p.index).strip.gateEnabled.load (std::memory_order_acquire));
        case Kind::gateThresholdDb: return s.track (p.index).strip.gateThresholdDb.load (kRelaxed);
        case Kind::gateAttackMs: return s.track (p.index).strip.gateAttackMs.load (kRelaxed);
        case Kind::gateReleaseMs: return s.track (p.index).strip.gateReleaseMs.load (kRelaxed);
        case Kind::eqBandGain:
        {
            const auto* gain = bandGain (s.track (p.index).strip, p.sub);
            return gain != nullptr ? gain->load (kRelaxed) : 0.0f;
        }
        case Kind::eqBandFreq:
            return p.sub >= 0 && p.sub < 4 ? s.track (p.index).strip.eqFreq (kBandFreqs[p.sub]).load (kRelaxed) : 0.0f;
        case Kind::eqBandQ:
        {
            const auto* q = bandQ (s.track (p.index).strip, p.sub);
            return q != nullptr ? q->load (kRelaxed) : 0.0f;
        }
        case Kind::eqBandBell: return flag (channelBell (s.track (p.index).strip, p.sub == 0));
        case Kind::hpfFreq: return s.track (p.index).strip.hpfFreq.load (kRelaxed);
        case Kind::lpfFreq: return s.track (p.index).strip.lpfFreq.load (kRelaxed);
        case Kind::hpfEnabled: return flag (s.track (p.index).strip.hpfEnabled.load (kRelaxed));
        case Kind::lpfEnabled: return flag (s.track (p.index).strip.lpfEnabled.load (kRelaxed));
        case Kind::eqEnabled: return flag (s.track (p.index).strip.eqEnabled.load (kRelaxed));
        case Kind::eqType: return (float) (int) s.track (p.index).strip.eqMode();
        case Kind::eqReset: return 0.0f;
        case Kind::compEnabled: return flag (s.track (p.index).strip.compEnabled.load (kRelaxed));
        case Kind::compParam: return validCompParam (p.sub) ? s.track (p.index).strip.comp.get ((CompParamId) p.sub) : 0.0f;
        case Kind::compMode: return (float) comp::compModeOf (s.track (p.index).strip);
        case Kind::compReset: return 0.0f;
        case Kind::compKeySource: return static_cast<float> (s.track (p.index).strip.compKeySource.load (kRelaxed));
        case Kind::compKeyListen: return flag (s.track (p.index).strip.compKeyListen.load (kRelaxed));
        case Kind::inputMonitor: return flag (s.track (p.index).inputMonitor.load (kRelaxed));
        case Kind::printEffects: return flag (s.track (p.index).printEffects.load (kRelaxed));
        case Kind::phaseInvert: return flag (s.track (p.index).strip.phaseInvert.load (kRelaxed));
        case Kind::busAssign:
            return p.sub >= 0 && p.sub < ChannelStripParams::kNumBuses
                ? flag (s.track (p.index).strip.busAssign[(std::size_t) p.sub].load (kRelaxed)) : 0.0f;
        case Kind::auxSendsEnabled: return flag (! s.track (p.index).strip.auxSendsBypassed.load (kRelaxed));
        case Kind::auxSendPreFader:
            return p.sub >= 0 && p.sub < ChannelStripParams::kNumAuxSends
                ? flag (s.track (p.index).strip.auxSendPreFader[(std::size_t) p.sub].load (kRelaxed)) : 0.0f;
        case Kind::automationMode: return (float) s.track (p.index).automationMode.load (kRelaxed);
        case Kind::busEqGain:
        {
            const auto* gain = busBandGain (s.bus (p.index).strip, p.sub);
            return gain != nullptr ? gain->load (kRelaxed) : 0.0f;
        }
        case Kind::busHpf:
            return s.bus (p.index).strip.hpfEnabled.load (kRelaxed) ? s.bus (p.index).strip.hpfFreq.load (kRelaxed)
                                                                    : BusParams::kHpfOffHz;
        case Kind::busEqEnabled: return flag (s.bus (p.index).strip.eqEnabled.load (kRelaxed));
        case Kind::busCompEnabled: return flag (s.bus (p.index).strip.compEnabled.load (kRelaxed));
        case Kind::busCompParam: return validCompParam (p.sub) ? s.bus (p.index).strip.comp.get ((CompParamId) p.sub) : 0.0f;
        case Kind::busCompReset: return 0.0f;
        case Kind::busCompKeySource: return static_cast<float> (s.bus (p.index).strip.compKeySource.load (kRelaxed));
        case Kind::busCompKeyListen: return flag (s.bus (p.index).strip.compKeyListen.load (kRelaxed));
        case Kind::busEqReset: return 0.0f;
        case Kind::busSolo: return flag (s.bus (p.index).strip.solo.load (kRelaxed));
        case Kind::busAutomationMode: return (float) s.bus (p.index).strip.automationMode.load (kRelaxed);
        case Kind::masterCompEnabled: return flag (s.master().compEnabled.load (kRelaxed));
        case Kind::masterCompParam: return validCompParam (p.sub) ? s.master().comp.get ((CompParamId) p.sub) : 0.0f;
        case Kind::masterCompReset: return 0.0f;
        case Kind::masterEqEnabled: return flag (s.master().eqEnabled.load (kRelaxed));
        case Kind::masterMono: return flag (s.master().monoSum.load (kRelaxed));
        case Kind::masterAutomationMode: return (float) s.master().automationMode.load (kRelaxed);
        case Kind::masterMute: return flag (s.master().mute.load (kRelaxed));
        case Kind::masterEqControl:
        {
            const auto* atom = masterEqAtom (s.master(), p.sub);
            return atom != nullptr ? atom->load (kRelaxed) : 0.0f;
        }
        case Kind::masterEqReset: return 0.0f;
        case Kind::masterTapeEnabled: return flag (s.master().tapeEnabled.load (kRelaxed));
        case Kind::masterTapeParam: return tape != nullptr ? readTape (s.master(), *tape, p.sub) : 0.0f;
        case Kind::auxReturnLevel:
            return p.index >= 0 && p.index < Session::kNumAuxLanes
                ? s.auxLane (p.index).params.returnLevelDb.load (kRelaxed) : 0.0f;
        case Kind::auxMute:
            return p.index >= 0 && p.index < Session::kNumAuxLanes
                ? flag (s.auxLane (p.index).params.mute.load (kRelaxed)) : 0.0f;
    }
    return 0.0f;
}
} // namespace duskstudio::console
