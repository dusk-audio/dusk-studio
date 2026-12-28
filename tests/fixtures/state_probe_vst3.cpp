#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "StateProbeVst3.h"

#include <algorithm>
#include <cmath>
#include <thread>

namespace Steinberg::Vst
{
namespace
{
namespace Probe = duskstudio::test::stateprobevst3;

// The processor keeps its own copy of the gain, changed by parameter changes
// delivered to process() and saved as the component state, the way a processor
// separate from its controller does. A preset picked in the editor changes it at
// once, and the host is told that the values are new, as DAF plug-ins do it.
class StateProbeEffect final : public SingleComponentEffect, public IMidiMapping
{
public:
    static FUnknown* createInstance (void*)
    {
        return static_cast<IAudioProcessor*> (new StateProbeEffect);
    }

    tresult PLUGIN_API queryInterface (const TUID iid, void** object) override
    {
        if (FUnknownPrivate::iidEqual (iid, IMidiMapping::iid))
        {
            *object = static_cast<IMidiMapping*> (this);
            addRef();
            return kResultOk;
        }
        return SingleComponentEffect::queryInterface (iid, object);
    }
    uint32 PLUGIN_API addRef() override { return SingleComponentEffect::addRef(); }
    uint32 PLUGIN_API release() override { return SingleComponentEffect::release(); }

    tresult PLUGIN_API getMidiControllerAssignment (int32 bus, int16 channel, CtrlNumber controller, ParamID& id) override
    {
        if (bus != 0 || channel != Probe::kMappedChannel || controller != Probe::kMappedController) return kResultFalse;
        id = Probe::kGain;
        return kResultTrue;
    }

    uint32 PLUGIN_API getLatencySamples() override { return latency; }

    tresult PLUGIN_API initialize (FUnknown* context) override
    {
        const auto result = SingleComponentEffect::initialize (context);
        if (result != kResultOk) return result;
        addAudioInput (STR16 ("Input"), SpeakerArr::kStereo);
        addAudioOutput (STR16 ("Output"), SpeakerArr::kStereo);
        parameters.addParameter (STR16 ("Gain"), nullptr, 0, Probe::kDefaultGain,
                                 ParameterInfo::kCanAutomate, Probe::kGain);
        parameters.addParameter (STR16 ("Meter"), nullptr, 0, 0.0,
                                 ParameterInfo::kIsReadOnly, Probe::kMeter);
        parameters.addParameter (STR16 ("Flushes"), nullptr, 0, 0.0,
                                 ParameterInfo::kIsReadOnly, Probe::kFlushes);
        parameters.addParameter (STR16 ("Queue Errors"), nullptr, 0, 0.0,
                                 ParameterInfo::kIsReadOnly, Probe::kQueueErrors);
        parameters.addParameter (STR16 ("Activations"), nullptr, 0, 0.0,
                                 ParameterInfo::kIsReadOnly, Probe::kActivations);
        parameters.addParameter (STR16 ("Refuse Flushes"), nullptr, 1, 0.0,
                                 ParameterInfo::kNoFlags, Probe::kRefuseFlushes);
        static constexpr UnitID kA = 1, kB = 2;
        addUnit (new Unit (STR16 ("Root"), kRootUnitId, kNoParentUnitId));
        addUnit (new Unit (STR16 ("A"), kA));
        addUnit (new Unit (STR16 ("B"), kB));
        parameters.addParameter (STR16 ("A1"), nullptr, 0, 0.0, ParameterInfo::kCanAutomate, Probe::kGroupA1, kA);
        parameters.addParameter (STR16 ("B1"), nullptr, 0, 0.0, ParameterInfo::kCanAutomate, Probe::kGroupB1, kB);
        parameters.addParameter (STR16 ("A2"), nullptr, 0, 0.0, ParameterInfo::kCanAutomate, Probe::kGroupA2, kA);
        // New parameters go here, in the last unit. A binding from a standard-host session
        // names a parameter by its place in that host's list, which goes unit by unit.
        parameters.addParameter (STR16 ("State Answer"), nullptr, 3, 0.0,
                                 ParameterInfo::kNoFlags, Probe::kStateAnswer, kB);
        parameters.addParameter (STR16 ("Late Gain"), nullptr, 0, 0.0,
                                 ParameterInfo::kNoFlags, Probe::kLateGain, kB);
        parameters.addParameter (STR16 ("Knob"), nullptr, 0, 0.0,
                                 ParameterInfo::kNoFlags, Probe::kKnob, kB);
        parameters.addParameter (STR16 ("Preset"), nullptr, 0, 0.0,
                                 ParameterInfo::kNoFlags, Probe::kPreset, kB);
        parameters.addParameter (STR16 ("Behind"), nullptr, 1, 0.0,
                                 ParameterInfo::kNoFlags, Probe::kBehind, kB);
        parameters.addParameter (STR16 ("Editor State"), nullptr, 3, 0.0,
                                 ParameterInfo::kNoFlags, Probe::kEditorState, kB);
        parameters.addParameter (STR16 ("Meanwhile"), nullptr, 0, 0.0,
                                 ParameterInfo::kNoFlags, Probe::kMeanwhile, kB);
        parameters.addParameter (STR16 ("Latency"), nullptr, 0, 0.0,
                                 ParameterInfo::kIsReadOnly, Probe::kLatency, kB);
        parameters.addParameter (STR16 ("Gains Heard"), nullptr, 0, 0.0,
                                 ParameterInfo::kIsReadOnly, Probe::kGainsHeard, kB);
        parameters.addParameter (STR16 ("Announce"), nullptr, 1, 0.0,
                                 ParameterInfo::kNoFlags, Probe::kAnnounce, kB);
        parameters.addParameter (STR16 ("Stubborn"), nullptr, 1, 0.0,
                                 ParameterInfo::kNoFlags, Probe::kStubborn, kB);
        parameters.addParameter (STR16 ("Next Answer"), nullptr, 3, 0.0,
                                 ParameterInfo::kNoFlags, Probe::kNextAnswer, kB);
        parameters.addParameter (STR16 ("Quarters"), nullptr, 1, 0.0,
                                 ParameterInfo::kNoFlags, Probe::kQuarters, kB);
        parameters.addParameter (STR16 ("Program"), nullptr, 1, 0.0,
                                 ParameterInfo::kIsProgramChange, Probe::kProgram, kB);
        return kResultOk;
    }

    tresult PLUGIN_API setParamNormalized (ParamID id, ParamValue value) override
    {
        if (id == Probe::kRefuseFlushes) refuseFlushes = value >= 0.5;
        if (id == Probe::kStateAnswer || id == Probe::kNextAnswer)
            (id == Probe::kStateAnswer ? stateAnswer : nextAnswer)
                = value > 0.9 ? kInternalError
                : value > 0.6 ? kResultFalse
                : value > 0.3 ? kNotImplemented : kResultOk;
        if (id == Probe::kGain)
        {
            ++gainsHeard;
            sendMeanwhile();
            if (isBehind()) return kResultOk;
            if (SingleComponentEffect::getParamNormalized (Probe::kStubborn) >= 0.5)
            {
                turnKnob (1.0);
                return kResultOk;
            }
            if (SingleComponentEffect::getParamNormalized (Probe::kQuarters) >= 0.5) value = std::round (value * 4.0) / 4.0;
        }
        if (id == Probe::kLatency && componentHandler != nullptr) componentHandler->restartComponent (kLatencyChanged);
        if (id == Probe::kKnob) turnKnob (value);
        if (id == Probe::kPreset)
        {
            dspGain = value;
            SingleComponentEffect::setParamNormalized (Probe::kGain, value);
            if (componentHandler != nullptr) componentHandler->restartComponent (kParamValuesChanged);
        }
        return SingleComponentEffect::setParamNormalized (id, value);
    }

    ParamValue PLUGIN_API getParamNormalized (ParamID id) override
    {
        const auto held = SingleComponentEffect::getParamNormalized (id);
        if (id == Probe::kGain) sendMeanwhile();
        switch (id)
        {
            case Probe::kFlushes:     return (double) flushes / Probe::kCounterScale;
            case Probe::kQueueErrors: return (double) queueErrors / Probe::kCounterScale;
            case Probe::kActivations: return (double) activations / Probe::kCounterScale;
            case Probe::kGainsHeard:  return (double) gainsHeard / Probe::kCounterScale;
            default:                  return held;
        }
    }

    tresult PLUGIN_API setActive (TBool state) override
    {
        if (state) ++activations;
        active = state != 0;
        return SingleComponentEffect::setActive (state);
    }

    tresult PLUGIN_API setProcessing (TBool) override { return kResultOk; }

    tresult PLUGIN_API process (ProcessData& data) override
    {
        if (! active) ++queueErrors;
        if (data.numSamples == 0)
        {
            if (data.numInputs != 0 || data.numOutputs != 0) ++queueErrors;
            ++flushes;
            if (refuseFlushes) return refuse();
            if (SingleComponentEffect::getParamNormalized (Probe::kAnnounce) >= 0.5 && componentHandler != nullptr)
                componentHandler->restartComponent (kParamValuesChanged);
        }
        else if (data.numInputs == 1 && data.inputs[0].numChannels == 2
                 && data.inputs[0].channelBuffers32[0][0] == Probe::kRefuseBlock)
            return refuse();
        if (auto* changes = data.inputParameterChanges)
            for (int32 i = 0; i < changes->getParameterCount(); ++i)
            {
                auto* queue = changes->getParameterData (i);
                if (queue == nullptr || queue->getParameterId() != Probe::kGain) continue;
                int32 offset = 0;
                ParamValue value = 0.0;
                if (queue->getPoint (queue->getPointCount() - 1, offset, value) != kResultTrue) continue;
                dspGain = value;
                if (isBehind()) SingleComponentEffect::setParamNormalized (Probe::kGain, value);
            }
        auto* outChanges = data.outputParameterChanges;
        if (dspGain > Probe::kHighestGain)
        {
            dspGain = Probe::kHighestGain;
            if (outChanges != nullptr) report (*outChanges, Probe::kGain, 0, dspGain);
        }
        if (data.numSamples == 0) return kResultOk;

        if (data.numInputs != 1 || data.numOutputs != 1 || data.inputs == nullptr
            || data.outputs == nullptr || data.inputs[0].numChannels != 2
            || data.outputs[0].numChannels != 2)
            return kResultFalse;
        float peak = 0.0f;
        for (int32 channel = 0; channel < 2; ++channel)
        {
            const auto* in = data.inputs[0].channelBuffers32[channel];
            auto* out = data.outputs[0].channelBuffers32[channel];
            for (int32 i = 0; i < data.numSamples; ++i)
            {
                peak = std::max (peak, std::abs (in[i]));
                out[i] = in[i];
            }
        }

        if (outChanges == nullptr) return kResultOk;
        report (*outChanges, Probe::kMeter, 0, peak);
        report (*outChanges, Probe::kMeter, data.numSamples - 1, peak);
        const float trigger = data.inputs[0].channelBuffers32[0][0];
        if (trigger == Probe::kReportGain || trigger == Probe::kReportProgram)
        {
            dspGain = Probe::kReportedGain;
            report (*outChanges, Probe::kGain, 0, dspGain);
            if (trigger == Probe::kReportProgram) report (*outChanges, Probe::kProgram, 0, 1.0);
        }
        else if (trigger == Probe::kReportThenPreset)
        {
            dspGain = Probe::kReportedGain;
            report (*outChanges, Probe::kGain, 0, dspGain);
            std::thread ([this] { setParamNormalized (Probe::kPreset, Probe::kPresetMeanwhile); }).join();
            if (componentHandler != nullptr) componentHandler->restartComponent (kParamValuesChanged);
        }
        else if (trigger == Probe::kReportUndeclared)
            report (*outChanges, Probe::kUndeclared, 0, 1.0);
        else if (trigger == Probe::kReportEmptyQueue)
        {
            int32 index = -1;
            if (outChanges->addParameterData (Probe::kGain, index) == nullptr) ++queueErrors;
        }
        else if (trigger == Probe::kReportLatency)
        {
            latency = Probe::kNewLatency;
            report (*outChanges, Probe::kLatency, 0, 1.0);
        }
        return kResultOk;
    }

    tresult PLUGIN_API getState (IBStream* state) override
    {
        if (state == nullptr) return kInvalidArgument;
        if (stateAnswer != kResultOk) return stateAnswer;
        int32 written = 0;
        return state->write (&dspGain, sizeof (dspGain), &written) == kResultOk
                   && written == sizeof (dspGain)
            ? kResultOk : kResultFalse;
    }

    tresult PLUGIN_API setState (IBStream* state) override
    {
        if (state == nullptr) return kInvalidArgument;
        double value = 0.0;
        int32 bytesRead = 0;
        if (state->read (&value, sizeof (value), &bytesRead) != kResultOk || bytesRead != sizeof (value)
            || ! (value >= 0.0 && value <= 1.0))
            return kResultFalse;
        dspGain = value;
        SingleComponentEffect::setParamNormalized (Probe::kGain, dspGain);
        return kResultOk;
    }

    tresult PLUGIN_API getEditorState (IBStream* state) override
    {
        const auto answer = SingleComponentEffect::getParamNormalized (Probe::kEditorState);
        if (answer < 0.3) return SingleComponentEffect::getEditorState (state);
        if (answer > 0.6) return answer > 0.9 ? kInternalError : kResultFalse;
        char scale = 'S';
        return state->write (&scale, 1);
    }

    tresult PLUGIN_API setEditorState (IBStream*) override { return kResultOk; }

private:
    bool isBehind() { return SingleComponentEffect::getParamNormalized (Probe::kBehind) >= 0.5; }

    void turnKnob (double gain)
    {
        SingleComponentEffect::setParamNormalized (Probe::kGain, gain);
        performEdit (Probe::kGain, gain);
    }

    void sendMeanwhile()
    {
        const auto gain = SingleComponentEffect::getParamNormalized (Probe::kMeanwhile);
        if (gain <= 0.0) return;
        SingleComponentEffect::setParamNormalized (Probe::kMeanwhile, 0.0);
        turnKnob (gain);
    }

    // Turns a call down before it reads anything the call brought.
    tresult refuse()
    {
        const auto late = SingleComponentEffect::getParamNormalized (Probe::kLateGain);
        if (late > 0.0) performEdit (Probe::kGain, late);
        return kResultFalse;
    }

    // Writes one point, then reads the collector back as a plug-in may.
    void report (IParameterChanges& changes, ParamID id, int32 offset, double value)
    {
        int32 index = -1;
        auto* queue = changes.addParameterData (id, index);
        if (queue == nullptr || index < 0 || changes.getParameterData (index) != queue
            || queue->getParameterId() != id)
        {
            ++queueErrors;
            return;
        }
        int32 pointIndex = -1;
        if (queue->addPoint (offset, value, pointIndex) != kResultTrue || pointIndex < 0)
        {
            ++queueErrors;
            return;
        }
        int32 readOffset = -1;
        ParamValue readValue = -1.0;
        if (queue->getPoint (pointIndex, readOffset, readValue) != kResultTrue
            || readOffset != offset || readValue != value)
            ++queueErrors;
    }

    double dspGain = Probe::kDefaultGain;
    int32 flushes = 0, queueErrors = 0, activations = 0, gainsHeard = 0;
    uint32 latency = 0;
    bool active = false, refuseFlushes = false;
    static inline tresult nextAnswer = kResultOk;
    tresult stateAnswer = nextAnswer;
};
} // namespace
} // namespace Steinberg::Vst

BEGIN_FACTORY_DEF ("Dusk Audio", "https://dusk.audio", "support@dusk.audio")
    DEF_CLASS2 (INLINE_UID (0x5E0B7C21, 0x9A4F4E3B, 0x8C2D17F0, 0x3B6A91D4),
                PClassInfo::kManyInstances, kVstAudioEffectClass,
                "Dusk State Probe Fixture", 0, "Fx", "1.0.0", kVstVersionString,
                Steinberg::Vst::StateProbeEffect::createInstance)
END_FACTORY
