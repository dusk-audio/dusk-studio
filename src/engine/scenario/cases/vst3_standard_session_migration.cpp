#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "OopStubHarness.h"
#include "../../AudioEngine.h"
#include "../../PluginManager.h"
#include "../../PluginSlot.h"
#include "../../../dsp/AuxLaneStrip.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../foundation/Fs.h"
#include "../../../foundation/Json.h"
#include "../../../session/Session.h"
#include "../../../session/SessionSerializer.h"
#if DUSKSTUDIO_HAS_NATIVE_VST3
 #include "../../vst3/Vst3Bundle.h"
 #include "../../vst3/Vst3StandardHostReference.h"
#endif

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A session an older Dusk Studio saved with a VST3 in the standard host, on a
// channel insert and on an aux lane, reopens with both in the native VST3 host
// and the state the standard host wrote.
namespace duskstudio::scenario
{
namespace
{
#if DUSKSTUDIO_HAS_NATIVE_VST3
constexpr int kTrack = 3;
constexpr int kLane = 2;
// The state probe's Gain: it reaches the saved state only through process().
constexpr std::uint32_t kGainId = 1;
constexpr std::uint32_t kGroupB1Id = 0x10002, kGroupA2Id = 0x10003;
constexpr float kSavedGain = 0.8f;
constexpr int kTrackCc = 20, kAuxCc = 21;
constexpr int kUnresolvedCc = 22;
constexpr int kUnversionedCc = 23, kBankCc = 24;

ScenarioResult runStandardSessionReopensNative (ScenarioContext& ctx)
{
    const auto fixture = ctx.fixture ("state_probe.vst3");
    if (! fixture) return ScenarioResult::skip ("missing fixture: state_probe.vst3");
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& manager = engine.getPluginManager();
    auto& strip = engine.getChannelStrip (kTrack);
    auto& lane = engine.getAuxLaneStrip (kLane);
    auto& standard = strip.getPluginSlot();
    auto& track = session.track (kTrack);
    auto& laneModel = session.auxLane (kLane);
    ctx.keep (strip.insertMode);
    ctx.keep (lane.insertMode[0]);
    ctx.keep (session.activeBank);
    ctx.cleanup ([&session, bindings = session.midiBindings.current()]
    {
        session.midiBindings.publish (std::make_unique<std::vector<MidiBinding>> (bindings));
    });
    ctx.cleanup ([&engine, &strip, &lane, &standard, &track, &laneModel]
    {
        engine.suspendProcessing();
        strip.unloadNativeVst3();
        lane.unloadNativeVst3 (0);
        engine.resumeProcessing();
        standard.unload();
        standard.setBypassed (false);
        track.nativeVst3Path = {};
        track.nativeVst3PluginId = {};
        track.nativeVst3StateBase64 = {};
        laneModel.nativeVst3Path[0] = {};
        laneModel.nativeVst3PluginId[0] = {};
        laneModel.nativeVst3StateBase64[0] = {};
    });

    // What the older build saved: the probe in the standard host, its gain
    // moved, held off the audio path since that host's render is not
    // real-time safe.
    oopstub::allowStandardVst3 (ctx, manager);
    standard.setBypassed (true);
    juce::String error;
    const juce::File probeFile (fixture->u8string().c_str());
    if (! ctx.expect (standard.loadFromFile (probeFile, error),
                      "the standard host did not load the probe: " + error.toStdString()))
        return ctx.verdict();
    bool gainSet = false;
    int legacyIndex = -1, b1Index = -1, index = 0;
    for (juce::AudioProcessorParameter* parameter : standard.getInstance()->getParameters())
    {
        const auto name = parameter->getName (32).toStdString();
        if (name == "Gain")
        {
            parameter->setValueNotifyingHost (kSavedGain);
            gainSet = true;
        }
        else if (name == "A2") legacyIndex = index;
        else if (name == "B1") b1Index = index;
        ++index;
    }
    if (! ctx.expect (gainSet, "the probe has no Gain parameter")) return ctx.verdict();
    if (! ctx.expect (legacyIndex >= 0 && b1Index == legacyIndex + 1,
                      "the standard host did not group A2 before B1")) return ctx.verdict();
    const auto descriptor = standard.getDescriptorForSave();
    const juce::String state = standard.getStateBase64ForSave();
    standard.unload();
    standard.setBypassed (false);
    manager.allowStandardHostVst3ForTests (false);
    if (! ctx.expect (descriptor.has_value() && state.isNotEmpty(), "the standard host saved no reference or state"))
        return ctx.verdict();

    track.pluginDescriptor = descriptor;
    track.pluginLegacyDescriptionXml.clear();
    track.pluginStateBase64 = state;
    laneModel.pluginDescriptor[0] = descriptor;
    laneModel.pluginLegacyDescriptionXml[0].clear();
    laneModel.pluginStateBase64[0] = state;
    MidiBinding trackBinding;
    trackBinding.dataNumber = kTrackCc;
    trackBinding.target = MidiBindingTarget::TrackPluginParam;
    trackBinding.targetIndex = kTrack;
    trackBinding.paramIndex = legacyIndex;
    MidiBinding auxBinding = trackBinding;
    auxBinding.dataNumber = kAuxCc;
    auxBinding.target = MidiBindingTarget::AuxPluginParam;
    auxBinding.targetIndex = kLane;
    MidiBinding unresolved = trackBinding;
    unresolved.dataNumber = kUnresolvedCc;
    unresolved.paramIndex = kMaxBindingParamIndex;
    MidiBinding unversioned = trackBinding;
    unversioned.dataNumber = kUnversionedCc;
    unversioned.vst3Parameter = Vst3BindingParameter {
        vst3::standardhost::classReference (descriptor->uniqueId, descriptor->deprecatedUid), {}, std::nullopt };
    MidiBinding bankBinding = trackBinding;
    bankBinding.dataNumber = kBankCc;
    bankBinding.target = MidiBindingTarget::TrackPluginParamBank;
    session.midiBindings.publish (
        std::make_unique<std::vector<MidiBinding>> (
            std::vector<MidiBinding> { trackBinding, auxBinding, unresolved, unversioned, bankBinding }));
    const auto path = ctx.sessionDir() / "standard-vst3-session.json";
    if (! ctx.expect (SessionSerializer::save (session, path), "the standard-host session did not save")
        || ! ctx.expect (SessionSerializer::load (session, path), "the standard-host session did not reopen"))
        return ctx.verdict();
    engine.consumePluginStateAfterLoad();

    for (const auto& failure : engine.getLastPluginLoadFailures())
        ctx.expect (false, "reopening reported " + failure.location.toStdString() + ": " + failure.reason);
    ctx.expect (! standard.holdsPlugin() && ! lane.getPluginSlot (0).holdsPlugin(),
                "the standard host still holds the VST3");

    vst3::Vst3Bundle bundle;
    std::string bundleError;
    if (! ctx.expect (bundle.load (fixture->u8string(), bundleError) && bundle.plugins().size() == 1,
                      "could not read the probe's class: " + bundleError))
        return ctx.verdict();
    const auto classId = bundle.plugins().front().id;
    const auto reopened = [&] (const char* where, vst3::NativeVst3Slot& slot, bool loaded,
                               const std::optional<PluginDescriptor>& standardDescriptor,
                               const juce::String& standardState, const juce::String& nativePath,
                               const juce::String& nativeId)
    {
        const std::string prefix = std::string (where) + ": ";
        if (! ctx.expect (loaded, prefix + "the VST3 did not reopen in the native host")) return;
        const auto parameterOrder = slot.legacyParameterOrder();
        const auto a2 = static_cast<std::size_t> (legacyIndex);
        ctx.expect (a2 + 1 < parameterOrder.size() && parameterOrder[a2] == kGroupA2Id
                     && parameterOrder[a2 + 1] == kGroupB1Id,
                    prefix + "the native metadata did not recover the legacy order");
        ctx.expect (! standardDescriptor.has_value() && standardState.isEmpty(),
                    prefix + "the session still names the standard host");
        ctx.expect (std::filesystem::u8path (nativePath.toStdString()).filename() == fixture->filename(),
                    prefix + "the native reference names another bundle");
        ctx.expect (nativeId.toStdString() == classId,
                    prefix + "the native reference did not settle on the probe's class id");
        double gain = -1.0;
        ctx.expect (slot.getParamValue (kGainId, gain) && std::abs (gain - (double) kSavedGain) < 1.0e-6,
                    prefix + "the standard host's saved gain did not come back (" + std::to_string (gain) + ")");
    };
    reopened ("track", strip.getNativeVst3Slot(), strip.isNativeVst3Loaded(), track.pluginDescriptor,
              track.pluginStateBase64, track.nativeVst3Path, track.nativeVst3PluginId);
    reopened ("aux lane", lane.getNativeVst3Slot (0), lane.isNativeVst3Loaded (0), laneModel.pluginDescriptor[0],
              laneModel.pluginStateBase64[0], laneModel.nativeVst3Path[0], laneModel.nativeVst3PluginId[0]);
    const auto checkBindings = [&] (std::uint8_t trackValue, std::uint8_t auxValue)
    {
        session.activeBank.store (0, std::memory_order_relaxed);
        dusk::MidiBuffer messages;
        const std::uint8_t trackCc[] { 0xb0, kTrackCc, trackValue };
        const std::uint8_t auxCc[] { 0xb0, kAuxCc, auxValue };
        const std::uint8_t unresolvedCc[] { 0xb0, kUnresolvedCc, 127 };
        const std::uint8_t unversionedCc[] { 0xb0, kUnversionedCc, 127 };
        messages.addEvent (trackCc, 3, 0);
        messages.addEvent (auxCc, 3, 0);
        messages.addEvent (unresolvedCc, 3, 0);
        messages.addEvent (unversionedCc, 3, 0);
        ctx.pumpWithMidi (0, std::move (messages));
        engine.serviceNativeParamQueues();
        const auto check = [&ctx] (const char* where, const vst3::NativeVst3Slot& slot, std::uint8_t value)
        {
            const std::string prefix = std::string (where) + ": ";
            double a2 = -1.0, b1 = -1.0;
            ctx.expect (slot.getParamValue (kGroupA2Id, a2) && std::abs (a2 - value / 127.0) < 1.0e-6,
                        prefix + "the learned CC missed A2 (" + std::to_string (a2) + ")");
            ctx.expect (slot.getParamValue (kGroupB1Id, b1) && std::abs (b1) < 1.0e-6,
                        prefix + "the learned CC moved B1 (" + std::to_string (b1) + ")");
        };
        check ("track", strip.getNativeVst3Slot(), trackValue);
        check ("aux lane", lane.getNativeVst3Slot (0), auxValue);
        dusk::MidiBuffer bankMessages;
        const std::uint8_t bankCc[] { 0xb0, kBankCc, 17 };
        bankMessages.addEvent (bankCc, 3, 0);
        ctx.pumpWithMidi (0, std::move (bankMessages));
        engine.serviceNativeParamQueues();
        check ("banked track", strip.getNativeVst3Slot(), 17);
        for (const auto& binding : session.midiBindings.current())
        {
            if (binding.dataNumber == kUnresolvedCc)
                ctx.expect (binding.paramIndex == kMaxBindingParamIndex
                                && binding.vst3Parameter && ! binding.vst3Parameter->id,
                            "the unresolved VST3 binding lost its original index or activated");
            if (binding.dataNumber == kUnversionedCc)
                ctx.expect (binding.vst3Parameter && ! binding.vst3Parameter->id,
                            "an unversioned legacy binding activated");
            if (binding.dataNumber == kBankCc)
                ctx.expect (binding.vst3BankParameters[0] && binding.vst3BankParameters[0]->id == kGroupA2Id
                                && ! binding.vst3BankParameters[1] && ! binding.vst3BankParameters[2],
                            "the legacy bank binding lost or extended its plug-in identity");
        }
    };
    checkBindings (95, 83);
    engine.publishPluginStateForSave (true);
    if (! ctx.expect (SessionSerializer::save (session, path), "the migrated session did not save")
        || ! ctx.expect (SessionSerializer::load (session, path), "the migrated session did not reopen"))
        return ctx.verdict();
    engine.consumePluginStateAfterLoad();
    checkBindings (32, 57);

    engine.suspendProcessing();
    strip.unloadNativeVst3();
    lane.unloadNativeVst3 (0);
    strip.setPendingNativeVst3 (probeFile, {}, track.nativeVst3PluginId);
    lane.setPendingNativeVst3 (0, probeFile, {}, laneModel.nativeVst3PluginId[0]);
    session.midiBindings.mutate ([&descriptor] (std::vector<MidiBinding>& bindings)
    {
        const auto defer = [&descriptor] (std::optional<Vst3BindingParameter>& value)
        {
            if (! value || ! value->id) return;
            value->legacyVersion = descriptor->version;
            value->id.reset();
        };
        for (auto& binding : bindings)
        {
            defer (binding.vst3Parameter);
            for (auto& value : binding.vst3BankParameters) defer (value);
        }
    });
    engine.resumeProcessing();
    if (! ctx.expect (strip.hasPendingNativeVst3Restore() && lane.hasPendingNativeVst3Restore (0),
                      "the fixture did not defer both VST3 restores")
        || ! ctx.expect (SessionSerializer::save (session, path), "the pending session did not save")
        || ! ctx.expect (SessionSerializer::load (session, path), "the pending session did not reopen"))
        return ctx.verdict();
    auto baseline = engine.capturePluginNormalizationBaseline();
    auto baselineJson = dusk::fs::loadFileAsString (path);
    engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    if (ctx.expect (engine.normalizePluginBaseline (baseline, baselineJson),
                    "deferred MIDI binding resolution did not normalize the saved baseline")
        && ctx.expect (SessionSerializer::save (session, path), "the resolved session did not save"))
    {
        const auto rows = [] (const std::string& text)
        {
            const auto data = dusk::json::Json::parse (text);
            return dusk::json::array (dusk::json::child (data, "transport"), "midi_bindings");
        };
        ctx.expect (rows (baselineJson) == rows (dusk::fs::loadFileAsString (path)),
                    "deferred MIDI bindings made an untouched session appear edited");
    }
    checkBindings (42, 69);
    return ctx.verdict();
}
#endif

const ScenarioRegistrar registrar { Scenario {
    "vst3.standard_session_reopens_native", { "vst3", "plugin", "session" }, Needs::Engine,
    { "state_probe.vst3" },
    [] (ScenarioContext& ctx) -> std::optional<ScenarioResult>
    {
       #if DUSKSTUDIO_HAS_NATIVE_VST3
        return runStandardSessionReopensNative (ctx);
       #else
        (void) ctx;
        return ScenarioResult::skip ("built without the native VST3 host");
       #endif
    }
} };
} // namespace
} // namespace duskstudio::scenario
