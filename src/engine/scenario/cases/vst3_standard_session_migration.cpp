#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "../../AudioEngine.h"
#include "../../PluginDescriptor.h"
#include "../../PluginSlot.h"
#include "../../builtin/BuiltinRegistry.h"
#include "../../../dsp/AuxLaneStrip.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../foundation/Base64.h"
#include "../../../foundation/Fs.h"
#include "../../../foundation/Json.h"
#include "../../../session/RegionEditActions.h"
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
constexpr std::uint32_t kGainId = 1;
constexpr std::uint32_t kGroupB1Id = 0x10002, kGroupA2Id = 0x10003;
constexpr float kSavedGain = 0.8f;
// Captured from the Linux standard host with Gain at 0.8 and A2 grouped before B1.
constexpr int kLegacyA2Index = 7;
constexpr char kLegacyState[] =
    "121.VMjLg.G....O+fWarAhckI2bo8la8HRLt.iHfTlai8FYo41Y8HRUTYTK3HxO9.BOVMEUy"
    ".Ea0cVZtMEcgQWY9vSRC8Vav8lak4Fc9fiKt3hKtXFaYw1aqLDOujzPu0Fbu4VYtQmO77hUSQ0LPwVcmklaSQWXzUlO..";
constexpr int kTrackCc = 20, kAuxCc = 21;
constexpr int kUnresolvedCc = 22;
constexpr int kUnversionedCc = 23, kBankCc = 24;

ScenarioResult runStandardSessionReopensNative (ScenarioContext& ctx)
{
    const auto fixture = ctx.fixture ("state_probe.vst3");
    if (! fixture) return ScenarioResult::skip ("missing fixture: state_probe.vst3");
    auto& engine = ctx.engine();
    auto& session = ctx.session();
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
        track.nativeVst3Path = {};
        track.nativeVst3PluginId = {};
        track.nativeVst3StateBase64 = {};
        laneModel.nativeVst3Path[0] = {};
        laneModel.nativeVst3PluginId[0] = {};
        laneModel.nativeVst3StateBase64[0] = {};
        if (! strip.isPrepared() || ! lane.isPrepared())
            engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    });

    PluginDescriptor descriptor;
    descriptor.name = "Dusk State Probe Fixture";
    descriptor.version = "1.0.0";
    descriptor.formatName = "VST3";
    descriptor.backend = PluginBackend::JuceLegacy;
    descriptor.location = fixture->u8string();
    descriptor.uniqueId = -1827199074;
    descriptor.deprecatedUid = -1289076608;

    MidiBinding trackBinding;
    trackBinding.dataNumber = kTrackCc;
    trackBinding.target = MidiBindingTarget::TrackPluginParam;
    trackBinding.targetIndex = kTrack;
    trackBinding.paramIndex = kLegacyA2Index;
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
        vst3::standardhost::classReference (descriptor.uniqueId, descriptor.deprecatedUid), {}, std::nullopt };
    MidiBinding bankBinding = trackBinding;
    bankBinding.dataNumber = kBankCc;
    bankBinding.target = MidiBindingTarget::TrackPluginParamBank;
    session.midiBindings.publish (
        std::make_unique<std::vector<MidiBinding>> (
            std::vector<MidiBinding> { trackBinding, auxBinding, unresolved, unversioned, bankBinding }));
    const auto path = ctx.sessionDir() / "standard-vst3-session.json";
    if (! ctx.expect (SessionSerializer::save (session, path), "the blank session did not save"))
        return ctx.verdict();
    auto legacySession = dusk::json::Json::parse (dusk::fs::loadFileAsString (path));
    auto& trackSlot = legacySession.at ("tracks").at (kTrack);
    auto& auxSlot = legacySession.at ("aux_lanes").at (kLane).at ("plugin_slots").at (0);
    trackSlot["plugin_descriptor"] = descriptor.toJsonObject();
    trackSlot["plugin_state"] = kLegacyState;
    std::string xmlPath;
    for (const char ch : descriptor.location)
    {
        if (ch == '&') xmlPath += "&amp;";
        else if (ch == '"') xmlPath += "&quot;";
        else if (ch == '<') xmlPath += "&lt;";
        else if (ch == '>') xmlPath += "&gt;";
        else xmlPath += ch;
    }
    auxSlot.erase ("plugin_descriptor");
    auxSlot["plugin_desc_xml"] = "<PLUGIN format=\"VST3\" file=\"" + xmlPath
        + "\" version=\"1.0.0\" uniqueId=\"9317279e\" uid=\"b32a4080\"/>";
    auxSlot["plugin_state"] = kLegacyState;
    if (! ctx.expect (dusk::fs::writeStringToFile (path, legacySession.dump()), "the legacy session did not save")
        || ! ctx.expect (SessionSerializer::load (
                session, path, nullptr, SessionSerializer::Vst3LoadPolicy::MigrateLegacy),
                "the legacy session did not reopen"))
        return ctx.verdict();
    const auto& beforeRestore = session.midiBindings.current();
    if (! ctx.expect (beforeRestore.size() == 5, "load changed the binding count"))
        return ctx.verdict();
    const auto seeded = [&descriptor] (const std::optional<Vst3BindingParameter>& param)
    {
        return param && param->classReference == vst3::standardhost::classReference (
                   descriptor.uniqueId, descriptor.deprecatedUid)
            && param->legacyVersion == descriptor.version && ! param->id;
    };
    ctx.expect (seeded (beforeRestore[0].vst3Parameter) && seeded (beforeRestore[1].vst3Parameter)
                && seeded (beforeRestore[2].vst3Parameter)
                && seeded (beforeRestore[4].vst3BankParameters[0]),
                "load did not seed track, AUX and banked VST3 bindings before restore");
    ctx.expect (beforeRestore[3].vst3Parameter && beforeRestore[3].vst3Parameter->legacyVersion.empty()
                && ! beforeRestore[4].vst3BankParameters[1],
                "load changed existing binding metadata or set it on a bank without a VST3");
    engine.consumePluginStateAfterLoad();

    for (const auto& failure : engine.getLastPluginLoadFailures())
        ctx.expect (false, "reopening reported " + failure.location + ": " + failure.reason);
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
                               const juce::String& standardState, const std::string& nativePath,
                               const std::string& nativeId)
    {
        const std::string prefix = std::string (where) + ": ";
        if (! ctx.expect (loaded, prefix + "the VST3 did not reopen in the native host")) return;
        const auto parameterOrder = slot.legacyParameterOrder();
        const auto a2 = static_cast<std::size_t> (kLegacyA2Index);
        ctx.expect (a2 + 1 < parameterOrder.size() && parameterOrder[a2] == kGroupA2Id
                     && parameterOrder[a2 + 1] == kGroupB1Id,
                    prefix + "the native metadata did not recover the legacy order");
        ctx.expect (! standardDescriptor.has_value() && standardState.isEmpty(),
                    prefix + "the session still names the standard host");
        ctx.expect (std::filesystem::u8path (nativePath).filename() == fixture->filename(),
                    prefix + "the native reference names another bundle");
        ctx.expect (nativeId == classId,
                    prefix + "the native reference did not settle on the probe's class id");
        double gain = -1.0;
        ctx.expect (slot.getParamValue (kGainId, gain) && std::abs (gain - (double) kSavedGain) < 1.0e-6,
                    prefix + "the standard host's saved gain did not come back (" + std::to_string (gain) + ")");
    };
    reopened ("track", strip.getNativeVst3Slot(), strip.isNativeVst3Loaded(), track.pluginDescriptor,
              track.pluginStateBase64, track.nativeVst3Path, track.nativeVst3PluginId);
    reopened ("aux lane", lane.getNativeVst3Slot (0), lane.isNativeVst3Loaded (0), laneModel.pluginDescriptor[0],
              laneModel.pluginStateBase64[0], laneModel.nativeVst3Path[0].toStdString(),
              laneModel.nativeVst3PluginId[0].toStdString());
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
    if (! ctx.expect (SessionSerializer::save (session, path), "the migrated session did not save"))
        return ctx.verdict();

    engine.suspendProcessing();
    strip.unloadNativeVst3();
    lane.unloadNativeVst3 (0);
    engine.resumeProcessing();
    if (! ctx.expect (SessionSerializer::load (session, path), "the migrated session did not reopen"))
        return ctx.verdict();
    engine.consumePluginStateAfterLoad();
    checkBindings (32, 57);

    engine.suspendProcessing();
    strip.unloadNativeVst3();
    lane.unloadNativeVst3 (0);
    strip.resetPreparationForScenario();
    lane.resetPreparationForScenario();
    engine.resumeProcessing();
    // The same binding also drives a later bank. The first bank resolves its
    // VST3 identity before Sunset moves the second bank's oscillator control.
    auto& synth = session.track (kTrack + Session::kBankSize);
    auto& synthStrip = engine.getChannelStrip (kTrack + Session::kBankSize);
    const bool hasSynth = builtin::findUnit ("dusk.builtin.synth") != nullptr;
    if (hasSynth)
    {
        ctx.keep (synthStrip.insertMode);
        ctx.cleanup ([&synth, &synthStrip, id = synth.builtinUnitId, state = synth.builtinStateBase64]
        {
            synthStrip.unloadBuiltin();
            synth.builtinUnitId = id;
            synth.builtinStateBase64 = state;
        });
        synthStrip.resetPreparationForScenario();
        const std::string legacy = R"({"id":"dusk.builtin.synth","version":1,"params":{"osc1_wave":1}})";
        synth.builtinUnitId = "dusk.builtin.synth";
        synth.builtinStateBase64 = dusk::base64::encode ((const std::uint8_t*) legacy.data(), legacy.size());
    }
    session.midiBindings.mutate ([&descriptor] (std::vector<MidiBinding>& bindings)
    {
        const auto defer = [&descriptor] (std::optional<Vst3BindingParameter>& value)
        {
            if (! value || ! value->id) return;
            value->legacyVersion = descriptor.version;
            value->id.reset();
        };
        for (auto& binding : bindings)
        {
            defer (binding.vst3Parameter);
            for (auto& value : binding.vst3BankParameters) defer (value);
        }
    });
    if (! ctx.expect (SessionSerializer::save (session, path), "the pending session did not save")
        || ! ctx.expect (SessionSerializer::load (session, path), "the pending session did not reopen"))
        return ctx.verdict();
    engine.consumePluginStateAfterLoad();
    if (! ctx.expect (strip.hasPendingNativeVst3Restore() && lane.hasPendingNativeVst3Restore (0),
                      "the fixture did not defer both VST3 restores"))
        return ctx.verdict();
    CloneTrackAction clone (session, engine, kTrack + 1, kTrack);
    if (clone.perform())
    {
        ctx.expect (false, "Clone displaced a VST3 before its MIDI bindings could resolve");
        clone.undo();
    }
    const auto pendingBindings = session.midiBindings.current();
    if (! ctx.expect (pendingBindings.size() == 5 && pendingBindings.back().vst3BankParameters[0],
                      "the pending VST3 bindings did not reopen"))
        return ctx.verdict();
    const auto move = planBlockMove ({ kTrack }, kTrack + 2);
    const auto withBinding = [&] (const MidiBinding& binding)
    {
        session.midiBindings.mutate ([&] (std::vector<MidiBinding>& rows) { rows = { binding }; });
        return trackMoveRefusalFor (session, engine, move).kind;
    };
    ctx.expect (withBinding (pendingBindings.front()) == TrackMoveRefusal::Kind::Loading,
                "Move displaced a VST3 before its binding could resolve");
    auto nextBank = pendingBindings.back();
    nextBank.targetIndex = kTrack + 1;
    ctx.expect (withBinding (nextBank) == TrackMoveRefusal::Kind::Loading,
                "Move could resolve another track's banked VST3 binding");
    nextBank.vst3BankParameters[0]->id = kGroupA2Id;
    ctx.expect (withBinding (nextBank) == TrackMoveRefusal::Kind::None,
                "an already resolved VST3 binding prevented a move");
    session.midiBindings.mutate ([&] (std::vector<MidiBinding>& rows) { rows = pendingBindings; });
    auto baseline = engine.capturePluginNormalizationBaseline();
    auto baselineJson = dusk::fs::loadFileAsString (path);
    engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    if (hasSynth)
    {
        int index = -1;
        for (const auto& binding : session.midiBindings.current())
            if (binding.dataNumber == kBankCc) index = binding.paramIndexForBank (1);
        const auto* info = synthStrip.getBuiltinSlot().paramInfo (index);
        ctx.expect (info != nullptr && info->id != nullptr && std::string (info->id) == "osc1Wave",
                    "the VST3 identity on the first bank prevented Sunset migration on the second");
    }
    const auto checkRestoredGain = [&] (const char* where, const vst3::NativeVst3Slot& slot)
    {
        double gain = -1.0;
        ctx.expect (slot.isLoaded() && slot.getPluginId() == classId
                        && slot.getParamValue (kGainId, gain) && std::abs (gain - (double) kSavedGain) < 1.0e-6,
                    std::string (where) + ": the deferred native reload did not restore the probe and its saved gain");
    };
    checkRestoredGain ("track", strip.getNativeVst3Slot());
    checkRestoredGain ("aux lane", lane.getNativeVst3Slot (0));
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
