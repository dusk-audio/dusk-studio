#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "../../AudioEngine.h"
#include "../../../dsp/AuxLaneStrip.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../foundation/Base64.h"
#include "../../../session/RegionEditActions.h"
#include "../../../session/Session.h"
#include "../../vst3/Vst3StateBlob.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// A change made in a plug-in waits for its next block, and a bypassed insert runs none.
namespace duskstudio::scenario
{
namespace
{
#if DUSKSTUDIO_HAS_NATIVE_VST3
constexpr int kTrack = 5;
constexpr int kAuxLane = 2;
constexpr int kAuxSlot = 0;
constexpr std::uint32_t kGain = 1;
constexpr std::uint32_t kRefuseFlushes = 6;
constexpr std::uint32_t kStateAnswer = 7;

// The gain the state probe's processor plays with, as its state holds it.
double gainIn (const std::vector<std::uint8_t>& state)
{
    vst3::stateblob::Streams streams;
    double gain = -1.0;
    if (vst3::stateblob::unpack (state, streams) && streams.componentSize == sizeof gain)
        std::memcpy (&gain, streams.component, sizeof gain);
    return gain;
}

// Far more edits can come from an editor meanwhile than the queue holds, and the
// newest are the ones that count. The track plays nothing, so the slot is called
// directly.
std::optional<ScenarioResult> bypassedInsertGetsNewestEdits (ScenarioContext& ctx)
{
    auto& slot = ctx.engine().getChannelStrip (kTrack).getNativeVst3Slot();
    ctx.cleanup ([&slot]
    {
        slot.setBypassed (false);
        slot.unload();
    });
    std::string why;
    if (! ctx.expect (slot.load (*ctx.fixture ("state_probe.vst3"), ScenarioContext::kSampleRate,
                                 ScenarioContext::kBlockSize, why),
                      "could not load the state probe: " + why))
        return ctx.verdict();

    const auto gainAfterBlock = [&slot]
    {
        std::vector<float> left ((std::size_t) ScenarioContext::kBlockSize), right (left);
        slot.processStereo (left.data(), right.data(), left.data(), right.data(), ScenarioContext::kBlockSize);
        std::vector<std::uint8_t> state;
        return slot.saveState (state) ? gainIn (state) : -1.0;
    };
    slot.setBypassed (true);
    const double before = gainAfterBlock();
    static constexpr int kMoves = 2000;
    for (int i = 0; i <= kMoves; ++i)
        slot.setParamValue (kGain, 0.75 * i / kMoves);
    ctx.expect (std::abs (gainAfterBlock() - before) < 1.0e-9, "the bypassed insert took an edit in");
    slot.setBypassed (false);
    if (! ctx.expect (std::abs (gainAfterBlock() - before) > 0.1, "the insert took no edit in once it ran"))
        return ctx.verdict();
    ctx.waitUntil ([gainAfterBlock] { return std::abs (gainAfterBlock() - 0.75) < 1.0e-9; }, 3000,
                   [&ctx] { ctx.complete (ctx.verdict()); }, "the plug-in never got the last edit");
    return std::nullopt;
}

// A plug-in whose insert runs no blocks gets its changes from the Save, and a VST3 may
// refuse them then. The state it returns lacks them, so the Save asks.
std::optional<ScenarioResult> saveAsksAboutRefusedChanges (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& trackSlot = engine.getChannelStrip (kTrack).getNativeVst3Slot();
    auto& auxSlot = engine.getAuxLaneStrip (kAuxLane).getNativeVst3Slot (kAuxSlot);
    ctx.cleanup ([&trackSlot, &auxSlot]
    {
        trackSlot.unload();
        auxSlot.unload();
    });
    const auto fixture = *ctx.fixture ("state_probe.vst3");
    std::string why;
    for (auto* slot : { &trackSlot, &auxSlot })
        if (! ctx.expect (slot->load (fixture, ScenarioContext::kSampleRate, ScenarioContext::kBlockSize, why),
                          "could not load the state probe: " + why))
            return ctx.verdict();
    if (! ctx.expect (engine.publishPluginStateForSave (true, nullptr, &why), "the first Save asked: " + why))
        return ctx.verdict();

    const auto gainInSession = [&state = ctx.session().track (kTrack).nativeVst3StateBase64]
    { return gainIn (dusk::base64::decode (state.data(), state.size())); };
    const auto unsavedSince = [&engine] (const AudioEngine::PluginStateBaseline& saved)
    {
        auto baseline = engine.pluginStateBaseline();
        baseline.keepUncapturedFrom (saved);
        return engine.pluginStateChangedSince (baseline);
    };
    const auto saved = engine.pluginStateBaseline();
    trackSlot.setParamValue (kGain, 0.25);
    ctx.expect (trackSlot.flushPendingWrites(), "the track's plug-in did not take a change");
    for (auto* slot : { &trackSlot, &auxSlot })
    {
        slot->setParamValue (kRefuseFlushes, 1.0);
        slot->setParamValue (kGain, 0.75);
    }

    const auto line = [name = fixture.stem().u8string()] (const std::string& where)
    { return where + " - " + name + ": it did not take its latest changes"; };
    const auto listed = line ("Track " + std::to_string (kTrack + 1)) + "\n"
                      + line ("Aux " + std::to_string (kAuxLane + 1) + " slot " + std::to_string (kAuxSlot + 1));
    AudioEngine::PreparedPluginState refused, kept;
    ctx.expect (engine.preparePluginStateForSave (refused, why), "the Save asked before it had read anything: " + why);
    ctx.expect (! engine.publishPluginStateForSave (true, &refused, &why), "the Save did not ask");
    ctx.expect (why == listed, "the Save did not list both plug-ins with the reason: " + why);

    ctx.expect (engine.preparePluginStateForSave (kept, why, &refused) && why.empty()
                    && engine.publishPluginStateForSave (true, &kept, &why) && why.empty(),
                "Save anyway asked again: " + why);
    ctx.expect (std::abs (gainInSession() - 0.25) < 1.0e-9, "Save anyway lost a change the plug-in had taken");
    ctx.expect (unsavedSince (saved), "the refused changes count as saved");

    for (auto* slot : { &trackSlot, &auxSlot })
        slot->setParamValue (kRefuseFlushes, 0.0);
    ctx.expect (engine.publishPluginStateForSave (true, nullptr, &why), "a Save after it asked: " + why);
    ctx.expect (std::abs (gainInSession() - 0.75) < 1.0e-9, "the next Save left the change out");
    ctx.expect (! unsavedSince (saved), "the next Save left something unsaved");
    return ctx.verdict();
}

// A clone needs both the source's current sound and the destination's for Undo.
std::optional<ScenarioResult> cloneNeedsBothStates (ScenarioContext& ctx)
{
    static constexpr int kOther = kTrack + 1;
    auto& engine = ctx.engine();
    auto& slot = engine.getChannelStrip (kTrack).getNativeVst3Slot();
    auto& other = engine.getChannelStrip (kOther).getNativeVst3Slot();
    auto& undo = engine.getUndoManager();
    undo.clearUndoHistory();
    ctx.cleanup ([&slot, &other, &undo]
    {
        undo.clearUndoHistory();
        slot.unload();
        other.unload();
    });
    std::string why;
    if (! ctx.expect (slot.load (*ctx.fixture ("state_probe.vst3"), ScenarioContext::kSampleRate,
                                 ScenarioContext::kBlockSize, why),
                      "could not load the state probe: " + why))
        return ctx.verdict();
    slot.setParamValue (kGain, 0.25);
    if (! ctx.expect (engine.publishPluginStateForSave (true), "could not save the initial gain"))
        return ctx.verdict();
    const auto generation = slot.generation();
    for (const auto refusal : { kRefuseFlushes, kStateAnswer })
    {
        slot.setParamValue (refusal, 1.0);
        slot.setParamValue (kGain, 0.75);
        for (const int source : { kOther, kTrack })
        {
            const int destination = source == kTrack ? kOther : kTrack;
            undo.beginNewTransaction();
            if (! ctx.expect (! undo.perform (new CloneTrackAction (ctx.session(), engine, source, destination)),
                              source == kTrack ? "cloned a stale source" : "lost the destination's edit for Undo"))
                return ctx.verdict();
            ctx.expect (! undo.canUndo() && slot.generation() == generation && ! other.isLoaded(),
                        "a refused clone changed a track or left an undo step");
        }
        slot.setParamValue (refusal, 0.0);
        std::vector<std::uint8_t> state;
        ctx.expect (slot.flushPendingWrites() && slot.saveState (state) && std::abs (gainIn (state) - 0.75) < 1.0e-9,
                    "the slot lost the edit it could not give the clone");
    }
    return ctx.verdict();
}
#endif

const ScenarioRegistrar newestEdits { Scenario {
    "vst3.bypassed_insert_gets_newest_edits", { "vst3", "plugin" }, Needs::Engine,
    { "state_probe.vst3" },
#if DUSKSTUDIO_HAS_NATIVE_VST3
    bypassedInsertGetsNewestEdits
#else
    [] (ScenarioContext&) -> std::optional<ScenarioResult>
    { return ScenarioResult::skip ("built without the native VST3 host"); }
#endif
} };

const ScenarioRegistrar refusedChanges { Scenario {
    "vst3.save_asks_about_refused_changes", { "vst3", "state", "plugin" }, Needs::Engine,
    { "state_probe.vst3" },
#if DUSKSTUDIO_HAS_NATIVE_VST3
    saveAsksAboutRefusedChanges
#else
    [] (ScenarioContext&) -> std::optional<ScenarioResult>
    { return ScenarioResult::skip ("built without the native VST3 host"); }
#endif
} };

const ScenarioRegistrar cloneStates { Scenario {
    "vst3.clone_needs_both_states", { "vst3", "state", "plugin", "clone" }, Needs::Engine,
    { "state_probe.vst3" },
#if DUSKSTUDIO_HAS_NATIVE_VST3
    cloneNeedsBothStates
#else
    [] (ScenarioContext&) -> std::optional<ScenarioResult>
    { return ScenarioResult::skip ("built without the native VST3 host"); }
#endif
} };
} // namespace
} // namespace duskstudio::scenario
