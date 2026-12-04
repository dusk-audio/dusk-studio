#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "OopStubHarness.h"
#include "../../AudioEngine.h"
#include "../../PluginManager.h"
#include "../../PluginSlot.h"
#include "../../../dsp/AuxLaneStrip.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../session/Session.h"
#include "../../../session/SessionSerializer.h"
#if DUSKSTUDIO_HAS_NATIVE_VST3
 #include "../../vst3/Vst3Bundle.h"
#endif

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <type_traits>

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
constexpr float kSavedGain = 0.8f;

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
    using SessionFile = std::decay_t<decltype (session.getSessionDirectory())>;
    decltype (standard.getLoadedName()) error;
    if (! ctx.expect (standard.loadFromFile (SessionFile (fixture->u8string().c_str()), error),
                      "the standard host did not load the probe: " + error.toStdString()))
        return ctx.verdict();
    bool gainSet = false;
    for (auto* parameter : standard.getInstance()->getParameters())
        if (parameter->getName (32).toStdString() == "Gain")
        {
            parameter->setValueNotifyingHost (kSavedGain);
            gainSet = true;
        }
    if (! ctx.expect (gainSet, "the probe has no Gain parameter")) return ctx.verdict();
    const auto descriptor = standard.getDescriptorForSave();
    const auto state = standard.getStateBase64ForSave();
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
                               const auto& standardState, const auto& nativePath, const auto& nativeId)
    {
        const std::string prefix = std::string (where) + ": ";
        if (! ctx.expect (loaded, prefix + "the VST3 did not reopen in the native host")) return;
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
