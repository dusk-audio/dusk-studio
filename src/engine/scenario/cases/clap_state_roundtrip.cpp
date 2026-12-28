#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "OopStubHarness.h"
#include "../../AudioEngine.h"
#include "../../MidiBindingMigration.h"
#include "../../builtin/BuiltinRegistry.h"
#include "../../../dsp/AuxLaneStrip.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../foundation/Base64.h"
#include "../../../foundation/Fs.h"
#include "../../../foundation/MidiBuffer.h"
#include "../../../session/MidiBindings.h"
#include "../../../session/RegionEditActions.h"
#include "../../../session/Session.h"
#include "../../../session/SessionSerializer.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace duskstudio::scenario
{
namespace
{
#if DUSKSTUDIO_HAS_NATIVE_CLAP
constexpr int kTrackIndex   = 4;
constexpr int kAuxLaneIndex = 3;
constexpr int kAuxSlotIndex = 0;
constexpr const char* kPluginId = "studio.dusk.test.multi-bus";

ScenarioResult runRoundTrip (ScenarioContext& ctx)
{
    const auto fixture = *ctx.fixture ("multi_bus.clap");
    auto& session = ctx.session();
    auto& engine = ctx.engine();

    auto& trackStrip = engine.getChannelStrip (kTrackIndex);
    auto& auxStrip = engine.getAuxLaneStrip (kAuxLaneIndex);

    std::string error;
    const bool trackLoaded = trackStrip.getNativeClapSlot().load (
        fixture, ScenarioContext::kSampleRate, ScenarioContext::kBlockSize, error, kPluginId);
    if (! ctx.expect (trackLoaded, "could not load the track fixture"))
        ctx.note ("track load error: " + error);

    error.clear();
    const bool auxLoaded = auxStrip.getNativeClapSlot (kAuxSlotIndex).load (
        fixture, ScenarioContext::kSampleRate, ScenarioContext::kBlockSize, error, kPluginId);
    if (! ctx.expect (auxLoaded, "could not load the aux fixture"))
        ctx.note ("aux load error: " + error);

    if (! trackLoaded || ! auxLoaded)
        return ctx.verdict();

    // Different block counts on the two instances so their states diverge.
    std::array<float, ScenarioContext::kBlockSize> left {};
    std::array<float, ScenarioContext::kBlockSize> right {};
    trackStrip.getNativeClapSlot().processStereo (
        left.data(), right.data(), left.data(), right.data(), ScenarioContext::kBlockSize);
    for (int i = 0; i < 3; ++i)
        auxStrip.getNativeClapSlot (kAuxSlotIndex).processStereo (
            left.data(), right.data(), left.data(), right.data(), ScenarioContext::kBlockSize);

    engine.publishPluginStateForSave (true);
    const auto trackPath = session.track (kTrackIndex).nativeClapPath;
    const auto trackId = session.track (kTrackIndex).nativeClapPluginId;
    const auto trackState = session.track (kTrackIndex).nativeClapStateBase64;
    const auto auxPath = session.auxLane (kAuxLaneIndex).nativeClapPath[(std::size_t) kAuxSlotIndex];
    const auto auxId = session.auxLane (kAuxLaneIndex).nativeClapPluginId[(std::size_t) kAuxSlotIndex];
    const auto auxState = session.auxLane (kAuxLaneIndex).nativeClapStateBase64[(std::size_t) kAuxSlotIndex];

    ctx.expect (trackPath == fixture.u8string(), "track path was not published");
    ctx.expect (auxPath.toStdString() == fixture.u8string(), "aux path was not published");
    ctx.expect (trackId == kPluginId, "track plugin ID was not published");
    ctx.expect (auxId == kPluginId, "aux plugin ID was not published");
    ctx.expect (! trackState.empty(), "track state was empty");
    ctx.expect (! auxState.empty(), "aux state was empty");
    ctx.expect (auxState != trackState, "track and aux state did not diverge");

    const auto& sessionDir = ctx.tempDir();
    if (sessionDir.empty())
        return ScenarioResult::fail ("could not create the temporary session directory");
    const auto sessionFile = sessionDir / "session.json";
    ctx.expect (SessionSerializer::save (session, sessionFile), "session JSON save failed");
    ctx.expect (SessionSerializer::load (session, sessionFile), "session JSON load failed");

    ctx.expect (session.track (kTrackIndex).nativeClapStateBase64 == trackState,
            "track state changed in session JSON");
    ctx.expect (session.auxLane (kAuxLaneIndex).nativeClapStateBase64[(std::size_t) kAuxSlotIndex] == auxState,
            "aux state changed in session JSON");

    engine.consumePluginStateAfterLoad();
    ctx.expect (engine.getLastPluginLoadFailures().empty(), "restore reported a plugin load failure");
    engine.publishPluginStateForSave (true);
    ctx.expect (session.track (kTrackIndex).nativeClapStateBase64 == trackState,
            "track state changed after restore");
    ctx.expect (session.auxLane (kAuxLaneIndex).nativeClapStateBase64[(std::size_t) kAuxSlotIndex] == auxState,
            "aux state changed after restore");

    // A plug-in that rejects a saved blob must not remain audible at defaults
    // while the save path silently preserves the old blob. Both the prepared
    // engine slots and the pre-prepare deferred strip path get the rejecting
    // fixture.
    const std::array<std::uint8_t, 3> corruptState { 0x00, 0x7f, 0x42 };
    const char* const corruptBase64 = "AH9C";   // RFC 4648: { 0x00, 0x7f, 0x42 }
    session.track (kTrackIndex).nativeClapStateBase64 = corruptBase64;
    session.auxLane (kAuxLaneIndex).nativeClapStateBase64[(std::size_t) kAuxSlotIndex] = corruptBase64;

    engine.consumePluginStateAfterLoad();
    ctx.expect (! trackStrip.isNativeClapLoaded(),
            "prepared track stayed online after rejecting saved state");
    ctx.expect (! auxStrip.isNativeClapLoaded (kAuxSlotIndex),
            "prepared aux stayed online after rejecting saved state");
    ctx.expect (trackStrip.nativeClapReloadFailed(),
            "prepared track did not preserve its failed-restore reference");
    ctx.expect (auxStrip.nativeClapReloadFailed (kAuxSlotIndex),
            "prepared aux did not preserve its failed-restore reference");
    const auto& preparedFailures = engine.getLastPluginLoadFailures();
    if (ctx.expect (preparedFailures.size() == 2,
                "prepared rejection did not report both track and aux failures"))
    {
        ctx.expect (preparedFailures[0].format == "CLAP"
                    && preparedFailures[0].reason.find ("3 bytes") != std::string::npos
                    && preparedFailures[0].reason.find ("offline") != std::string::npos,
                "prepared track rejection omitted format or reason");
        ctx.expect (preparedFailures[1].format == "CLAP"
                    && preparedFailures[1].reason.find ("3 bytes") != std::string::npos
                    && preparedFailures[1].reason.find ("offline") != std::string::npos,
                "prepared aux rejection omitted format or reason");
    }
    engine.publishPluginStateForSave (true);
    ctx.expect (session.track (kTrackIndex).nativeClapStateBase64 == corruptBase64,
            "prepared track rejection discarded the saved state");
    ctx.expect (session.auxLane (kAuxLaneIndex).nativeClapStateBase64[(std::size_t) kAuxSlotIndex] == corruptBase64,
            "prepared aux rejection discarded the saved state");

    const char* const unreadableStateText = "*** not base64 ***";
    session.track (kTrackIndex).nativeClapStateBase64 = unreadableStateText;
    session.auxLane (kAuxLaneIndex).nativeClapStateBase64[(std::size_t) kAuxSlotIndex] = unreadableStateText;

    engine.consumePluginStateAfterLoad();
    ctx.expect (! trackStrip.isNativeClapLoaded(),
            "track with unreadable state came online at defaults");
    ctx.expect (! auxStrip.isNativeClapLoaded (kAuxSlotIndex),
            "aux with unreadable state came online at defaults");
    ctx.expect (trackStrip.nativeClapReloadFailed(),
            "track with unreadable state lost its failed-restore reference");
    ctx.expect (auxStrip.nativeClapReloadFailed (kAuxSlotIndex),
            "aux with unreadable state lost its failed-restore reference");
    const auto& unreadableFailures = engine.getLastPluginLoadFailures();
    if (ctx.expect (unreadableFailures.size() == 2,
                "unreadable state did not report both track and aux failures"))
    {
        ctx.expect (unreadableFailures[0].reason.find ("18 bytes") != std::string::npos
                    && unreadableFailures[0].reason.find ("unreadable") != std::string::npos,
                "unreadable track state omitted its encoded size or reason");
        ctx.expect (unreadableFailures[1].reason.find ("18 bytes") != std::string::npos
                    && unreadableFailures[1].reason.find ("unreadable") != std::string::npos,
                "unreadable aux state omitted its encoded size or reason");
    }
    engine.publishPluginStateForSave (true);
    ctx.expect (session.track (kTrackIndex).nativeClapStateBase64 == unreadableStateText,
            "unreadable track state did not survive publish");
    ctx.expect (session.auxLane (kAuxLaneIndex).nativeClapStateBase64[(std::size_t) kAuxSlotIndex] == unreadableStateText,
            "unreadable aux state did not survive publish");

    const std::vector<std::uint8_t> corruptBlob (corruptState.begin(), corruptState.end());

    ChannelStrip deferredTrack;
    deferredTrack.setPendingNativeClap (std::filesystem::u8path (trackPath), corruptBlob, kPluginId);
    deferredTrack.prepare (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    ctx.expect (! deferredTrack.isNativeClapLoaded(),
            "deferred track stayed online after rejecting saved state");
    ctx.expect (deferredTrack.nativeClapReloadFailed(),
            "deferred track did not preserve its failed-restore reference");
    const auto deferredTrackFailures = deferredTrack.takeNativeRestoreFailures();
    ctx.expect (deferredTrackFailures.size() == 1
                && deferredTrackFailures[0].format == "CLAP"
                && deferredTrackFailures[0].reason.find ("3 bytes") != std::string::npos,
            "deferred track rejection omitted format or reason");

    AuxLaneStrip deferredAux;
    deferredAux.setPendingNativeClap (kAuxSlotIndex, auxPath, corruptBlob, kPluginId);
    deferredAux.prepare (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    ctx.expect (! deferredAux.isNativeClapLoaded (kAuxSlotIndex),
            "deferred aux stayed online after rejecting saved state");
    ctx.expect (deferredAux.nativeClapReloadFailed (kAuxSlotIndex),
            "deferred aux did not preserve its failed-restore reference");
    const auto deferredAuxFailures = deferredAux.takeNativeRestoreFailures();
    ctx.expect (deferredAuxFailures.size() == 1
                && deferredAuxFailures[0].slotIndex == kAuxSlotIndex
                && deferredAuxFailures[0].format == "CLAP"
                && deferredAuxFailures[0].reason.find ("3 bytes") != std::string::npos,
            "deferred aux rejection omitted slot, format, or reason");

    return ctx.verdict();
}

ScenarioResult runCheapNativeIdentity (ScenarioContext& ctx)
{
    const auto fixture = *ctx.fixture ("multi_bus.clap");
    auto& engine = ctx.engine();
    auto& track = ctx.session().track (kTrackIndex);
    auto& lane = ctx.session().auxLane (kAuxLaneIndex);
    auto& trackStrip = engine.getChannelStrip (kTrackIndex);
    auto& auxStrip = engine.getAuxLaneStrip (kAuxLaneIndex);
    ctx.cleanup ([&trackStrip, &auxStrip]
    {
        trackStrip.unloadNativeClap();
        auxStrip.unloadNativeClap (kAuxSlotIndex);
    });
    const auto priorState = engine.getTransport().getState();
    ctx.cleanup ([&engine, priorState] { engine.getTransport().setState (priorState); });
    std::string error;
    if (! ctx.expect (trackStrip.getNativeClapSlot().load (fixture, ScenarioContext::kSampleRate,
                         ScenarioContext::kBlockSize, error, kPluginId), "could not load track CLAP: " + error)
        || ! ctx.expect (auxStrip.getNativeClapSlot (kAuxSlotIndex).load (fixture, ScenarioContext::kSampleRate,
                         ScenarioContext::kBlockSize, error, kPluginId), "could not load aux CLAP: " + error))
        return ctx.verdict();
    const auto saveCount = [] (auto& slot)
    {
        const auto* plugin = slot.getInstance()->getPlugin();
        return static_cast<const std::uint32_t*> (plugin->get_extension (plugin, "studio.dusk.test.state-save-count"));
    };
    const auto* trackSaves = saveCount (trackStrip.getNativeClapSlot());
    const auto* auxSaves = saveCount (auxStrip.getNativeClapSlot (kAuxSlotIndex));
    if (! ctx.expect (trackSaves != nullptr && auxSaves != nullptr, "the CLAP save counter extension is missing"))
        return ctx.verdict();
    track.nativeClapPath = "old.clap";
    track.nativeClapPluginId = "old-plugin";
    track.nativeClapStateBase64 = "old-track-state";
    lane.nativeClapPath[kAuxSlotIndex] = "old.clap";
    lane.nativeClapPluginId[kAuxSlotIndex] = "old-plugin";
    lane.nativeClapStateBase64[kAuxSlotIndex] = "old-aux-state";
    engine.getTransport().setState (Transport::State::Playing);
    ctx.expect (engine.publishPluginStateForSave (false), "capture-free publication failed");
    ctx.expect (track.nativeClapPath == fixture.u8string() && track.nativeClapPluginId == kPluginId,
                "capture-free publication missed the track's native identity");
    ctx.expect (lane.nativeClapPath[kAuxSlotIndex].toStdString() == fixture.u8string()
                    && lane.nativeClapPluginId[kAuxSlotIndex] == kPluginId,
                "capture-free publication missed the aux slot's native identity");
    ctx.expect (track.nativeClapStateBase64.empty() && lane.nativeClapStateBase64[kAuxSlotIndex].empty(),
                "a replacement retained state owned by its predecessor");
    track.nativeClapStateBase64 = "cached-track-state";
    lane.nativeClapStateBase64[kAuxSlotIndex] = "cached-aux-state";
    ctx.expect (engine.publishPluginStateForSave (false), "repeated capture-free publication failed");
    ctx.expect (track.nativeClapStateBase64 == "cached-track-state"
                    && lane.nativeClapStateBase64[kAuxSlotIndex] == "cached-aux-state",
                "capture-free publication changed matching opaque state");
    ctx.expect (*trackSaves == 0 && *auxSaves == 0, "capture-free publication called CLAP state save");
    ctx.expect (engine.getTransport().isPlaying(), "capture-free publication stopped playback");
    trackStrip.unloadNativeClap();
    auxStrip.unloadNativeClap (kAuxSlotIndex);
    ctx.expect (engine.publishPluginStateForSave (false), "empty native-slot publication failed");
    ctx.expect (track.nativeClapPath.empty() && track.nativeClapPluginId.empty()
                    && track.nativeClapStateBase64.empty(), "capture-free publication missed track removal");
    ctx.expect (lane.nativeClapPath[kAuxSlotIndex].isEmpty() && lane.nativeClapPluginId[kAuxSlotIndex].isEmpty()
                    && lane.nativeClapStateBase64[kAuxSlotIndex].empty(),
                "capture-free publication missed aux slot removal");

    const char* const legacyState = "RFNLQwEAAAAAAAAA";
    const std::vector<std::uint8_t> legacyBytes { 'D', 'S', 'K', 'C', 1, 0, 0, 0, 0, 0, 0, 0 };
    const auto legacyReferences = [&]
    {
        track.nativeClapPath = fixture.u8string();
        track.nativeClapPluginId.clear();
        track.nativeClapStateBase64 = legacyState;
        lane.nativeClapPath[kAuxSlotIndex] = fixture.u8string().c_str();
        lane.nativeClapPluginId[kAuxSlotIndex].clear();
        lane.nativeClapStateBase64[kAuxSlotIndex] = legacyState;
    };
    legacyReferences();
    trackStrip.setPendingNativeClap (fixture, legacyBytes);
    auxStrip.setPendingNativeClap (kAuxSlotIndex, lane.nativeClapPath[kAuxSlotIndex], legacyBytes);
    ctx.expect (trackStrip.hasPendingNativeClapRestore() && auxStrip.hasPendingNativeClapRestore (kAuxSlotIndex),
                "queued restores were not visible before prepare");
    ctx.expect (engine.publishPluginStateForSave (false), "pending native restore publication failed");
    ctx.expect (track.nativeClapStateBase64 == legacyState && lane.nativeClapStateBase64[kAuxSlotIndex] == legacyState,
                "capture-free publication discarded a queued restore");
    trackStrip.unloadNativeClap();
    auxStrip.unloadNativeClap (kAuxSlotIndex);
    ctx.expect (! trackStrip.hasPendingNativeClapRestore() && ! auxStrip.hasPendingNativeClapRestore (kAuxSlotIndex),
                "explicit unload left a queued restore behind");
    ctx.expect (engine.publishPluginStateForSave (false), "removed pending restore publication failed");
    ctx.expect (track.nativeClapPath.empty() && track.nativeClapStateBase64.empty()
                    && lane.nativeClapPath[kAuxSlotIndex].isEmpty() && lane.nativeClapStateBase64[kAuxSlotIndex].empty(),
                "a removed pending restore was retained as an offline plug-in");

    legacyReferences();
    engine.getTransport().setState (Transport::State::Stopped);
    engine.consumePluginStateAfterLoad();
    if (! ctx.expect (engine.getLastPluginLoadFailures().empty() && trackStrip.isNativeClapLoaded()
                         && auxStrip.isNativeClapLoaded (kAuxSlotIndex), "the legacy-ID fixture did not restore"))
        return ctx.verdict();
    ctx.expect (track.nativeClapPluginId == kPluginId && lane.nativeClapPluginId[kAuxSlotIndex] == kPluginId,
                "accepted restore did not publish its canonical plug-in ID");
    ctx.expect (track.nativeClapStateBase64 == legacyState && lane.nativeClapStateBase64[kAuxSlotIndex] == legacyState,
                "accepted restore changed its opaque state");
    const auto baseline = SessionSerializer::serialize (ctx.session());
    ctx.expect (engine.publishPluginStateForSave (false), "restored identity publication failed");
    ctx.expect (SessionSerializer::serialize (ctx.session()) == baseline,
                "capture-free publication dirtied a freshly restored legacy-ID session");
    ctx.expect (*saveCount (trackStrip.getNativeClapSlot()) == 0
                    && *saveCount (auxStrip.getNativeClapSlot (kAuxSlotIndex)) == 0,
                "legacy-ID normalization captured opaque state");

    trackStrip.unloadNativeClap();
    auxStrip.unloadNativeClap (kAuxSlotIndex);
    legacyReferences();
    trackStrip.setPendingNativeClap (fixture, legacyBytes);
    auxStrip.setPendingNativeClap (kAuxSlotIndex, lane.nativeClapPath[kAuxSlotIndex], legacyBytes);
    engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    if (! ctx.expect (trackStrip.isNativeClapLoaded() && auxStrip.isNativeClapLoaded (kAuxSlotIndex),
                      "prepare did not finish the queued native restores"))
        return ctx.verdict();
    ctx.expect (! trackStrip.hasPendingNativeClapRestore() && ! auxStrip.hasPendingNativeClapRestore (kAuxSlotIndex),
                "successful prepare left pending restore references");
    ctx.expect (track.nativeClapPluginId == kPluginId && lane.nativeClapPluginId[kAuxSlotIndex] == kPluginId,
                "prepare did not publish accepted canonical plug-in IDs");
    ctx.expect (track.nativeClapStateBase64 == legacyState && lane.nativeClapStateBase64[kAuxSlotIndex] == legacyState,
                "prepare changed accepted opaque state");
    const auto preparedBaseline = SessionSerializer::serialize (ctx.session());
    ctx.expect (engine.publishPluginStateForSave (false), "prepared identity publication failed");
    ctx.expect (SessionSerializer::serialize (ctx.session()) == preparedBaseline,
                "capture-free publication changed accepted deferred-restore state");
    ctx.expect (*saveCount (trackStrip.getNativeClapSlot()) == 0
                    && *saveCount (auxStrip.getNativeClapSlot (kAuxSlotIndex)) == 0,
                "deferred restore normalization captured opaque state");
    return ctx.verdict();
}
#endif

#if DUSKSTUDIO_HAS_NATIVE_VST3
ScenarioResult runCheapStandardIdentity (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& track = ctx.session().track (4);
    auto& lane = ctx.session().auxLane (3);
    auto& trackSlot = engine.getChannelStrip (4).getPluginSlot();
    auto& auxSlot = engine.getAuxLaneStrip (3).getPluginSlot (0);
    oopstub::allowStandardVst3 (ctx, engine.getPluginManager());
    ctx.cleanup ([&trackSlot, &auxSlot]
    {
        trackSlot.unload();
        auxSlot.unload();
        trackSlot.setBypassed (false);
        auxSlot.setBypassed (false);
    });
    const auto priorState = engine.getTransport().getState();
    ctx.cleanup ([&engine, priorState] { engine.getTransport().setState (priorState); });
    using SessionFile = decltype (ctx.session().getSessionDirectory());
    const SessionFile fixture (ctx.fixture ("relayout.vst3")->u8string().c_str());
    // Held out of the audio path from the start: only the identity is under
    // test, and the standard host's VST3 render is not real-time safe.
    trackSlot.setBypassed (true);
    auxSlot.setBypassed (true);
    decltype (trackSlot.getLoadedName()) error;
    if (! ctx.expect (trackSlot.loadFromFile (fixture, error), "could not load standard track insert: " + error.toStdString())
        || ! ctx.expect (auxSlot.loadFromFile (fixture, error), "could not load standard aux insert: " + error.toStdString()))
        return ctx.verdict();
    const auto trackDescriptor = trackSlot.getDescriptorForSave (0);
    const auto auxDescriptor = auxSlot.getDescriptorForSave (0);
    if (! ctx.expect (trackDescriptor.has_value() && auxDescriptor.has_value(), "loaded standard inserts have no descriptors"))
        return ctx.verdict();
    track.pluginStateBase64 = "old-track-state";
    lane.pluginStateBase64[0] = "old-aux-state";
    engine.getTransport().setState (Transport::State::Playing);
    ctx.expect (engine.publishPluginStateForSave (false), "standard identity publication failed");
    ctx.expect (track.pluginDescriptor == trackDescriptor && lane.pluginDescriptor[0] == auxDescriptor,
                "capture-free publication missed loaded standard insert descriptors");
    ctx.expect (track.pluginStateBase64.isEmpty() && lane.pluginStateBase64[0].isEmpty(),
                "a new standard insert retained state with no matching owner");
    track.pluginStateBase64 = "cached-track-state";
    lane.pluginStateBase64[0] = "cached-aux-state";
    ctx.expect (engine.publishPluginStateForSave (false), "standard repeated publication failed");
    ctx.expect (track.pluginStateBase64 == "cached-track-state" && lane.pluginStateBase64[0] == "cached-aux-state",
                "capture-free publication read standard insert state");
    ctx.expect (engine.getTransport().isPlaying(), "standard identity publication stopped playback");
    trackSlot.unload();
    auxSlot.unload();
    ctx.expect (engine.publishPluginStateForSave (false), "empty standard insert publication failed");
    ctx.expect (! track.pluginDescriptor.has_value() && track.pluginLegacyDescriptionXml.isEmpty()
                    && track.pluginStateBase64.isEmpty(), "capture-free publication missed standard track removal");
    ctx.expect (! lane.pluginDescriptor[0].has_value() && lane.pluginLegacyDescriptionXml[0].isEmpty()
                    && lane.pluginStateBase64[0].isEmpty(), "capture-free publication missed standard aux removal");
    return ctx.verdict();
}
#endif

ScenarioResult runPendingBuiltinState (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& strip = engine.getChannelStrip (0);
    auto& aux = engine.getAuxLaneStrip (0);
    auto& track = session.track (0);
    auto& lane = session.auxLane (0);
    ctx.keep (strip.insertMode);
    ctx.keep (aux.insertMode[0]);
    ctx.keep (track.hardwareInsert.enabled);
    ctx.keep (lane.hardwareInserts[0].enabled);
    ctx.keep (session.activeBank);
    ctx.cleanup ([&engine, &strip, &aux, &track, &lane,
                  trackId = track.builtinUnitId, trackPreset = track.builtinStateBase64,
                  auxId = lane.builtinUnitId[0], auxPreset = lane.builtinStateBase64[0]]
    {
        strip.unloadBuiltin();
        aux.unloadBuiltin (0);
        track.builtinUnitId = trackId;
        track.builtinStateBase64 = trackPreset;
        lane.builtinUnitId[0] = auxId;
        lane.builtinStateBase64[0] = auxPreset;
        if (! strip.isPrepared() || ! aux.isPrepared())
            engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    });

    const bool hasTape = builtin::findUnit ("dusk.builtin.tape") != nullptr;
    const std::string auxUnit = hasTape ? "dusk.builtin.tape" : "dusk.builtin.utility";
    const auto& directory = ctx.tempDir();
    if (directory.empty()) return ScenarioResult::fail ("could not create the temporary session directory");
    const auto original = directory / "original.json";
    const auto saved = directory / "saved.json";
    std::string error;
    if (! ctx.expect (strip.loadBuiltin ("dusk.builtin.utility", error), "could not load Utility on the track")
        || ! ctx.expect (aux.loadBuiltin (0, auxUnit, error), "could not load the aux built-in")
        || ! ctx.expect (engine.publishPluginStateForSave (true) && SessionSerializer::save (session, original),
                         "could not save the original built-ins"))
        return ctx.verdict();
    const auto trackState = track.builtinStateBase64;
    const auto auxState = lane.builtinStateBase64[0];
    if (! ctx.expect (! trackState.empty() && ! auxState.empty(), "a built-in supplied no state"))
        return ctx.verdict();

    strip.unloadBuiltin();
    aux.unloadBuiltin (0);
    strip.resetPreparationForScenario();
    aux.resetPreparationForScenario();
    for (const bool capture : { false, true })
    {
        if (! ctx.expect (SessionSerializer::load (session, original), "could not reopen the original session"))
            return ctx.verdict();
        engine.consumePluginStateAfterLoad();
        ctx.expect (! strip.isBuiltinLoaded() && ! aux.isBuiltinLoaded (0), "the built-ins loaded before prepare");
        if (! ctx.expect (engine.publishPluginStateForSave (capture) && SessionSerializer::save (session, saved)
                          && SessionSerializer::load (session, saved), "could not round-trip the unprepared session"))
            return ctx.verdict();
        const std::string action = capture ? "Save" : "Autosave";
        ctx.expect (track.builtinUnitId == "dusk.builtin.utility" && track.builtinStateBase64 == trackState,
                    action + " lost the pending track built-in");
        ctx.expect (lane.builtinUnitId[0] == auxUnit && lane.builtinStateBase64[0] == auxState,
                    action + " lost the pending aux built-in");
        if (! capture)
        {
            strip.unloadBuiltin();
            aux.unloadBuiltin (0);
            ctx.expect (engine.publishPluginStateForSave (false)
                        && track.builtinUnitId.empty() && track.builtinStateBase64.empty()
                        && lane.builtinUnitId[0].empty() && lane.builtinStateBase64[0].empty(),
                        "explicitly unloaded built-ins survived before prepare");
        }
    }
    engine.consumePluginStateAfterLoad();
    engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    ctx.expect (strip.isBuiltinLoaded() && aux.isBuiltinLoaded (0), "first prepare did not restore both built-ins");
    if (! hasTape) return ctx.verdict();

    // The knob unit's Output binding must travel with its version 1 preset
    // until Tape Machine 2 actually accepts that preset.
    strip.unloadBuiltin();
    aux.unloadBuiltin (0);
    strip.resetPreparationForScenario();
    aux.resetPreparationForScenario();
    const std::string legacy = R"({"id":"dusk.builtin.tape","version":1,"params":{"output":-3}})";
    const auto preset = dusk::base64::encode ((const std::uint8_t*) legacy.data(), legacy.size());
    track.builtinUnitId = lane.builtinUnitId[0] = "dusk.builtin.tape";
    track.builtinStateBase64 = lane.builtinStateBase64[0] = preset;
    ctx.cleanup ([&session, savedBindings = session.midiBindings.current()]
    {
        session.midiBindings.mutate ([&] (std::vector<MidiBinding>& binds) { binds = savedBindings; });
    });
    static constexpr int kOutput = 8;
    MidiBinding trackBinding, auxBinding;
    trackBinding.target = MidiBindingTarget::TrackPluginParam;
    trackBinding.dataNumber = 74;
    auxBinding.target = MidiBindingTarget::AuxPluginParam;
    auxBinding.dataNumber = 75;
    trackBinding.paramIndex = auxBinding.paramIndex = kOutput;
    auto obsolete = trackBinding;
    obsolete.dataNumber = 76;
    obsolete.paramIndex = 99;
    auto banked = trackBinding;
    banked.dataNumber = 77;
    banked.target = MidiBindingTarget::TrackPluginParamBank;
    banked.vst3BankParameters[2] = Vst3BindingParameter { "other-bank", {}, 42 };
    auto bankedObsolete = banked;
    bankedObsolete.dataNumber = 78;
    bankedObsolete.paramIndex = 16; // Auto Comp is outside the legacy knob list.
    session.midiBindings.mutate ([&] (std::vector<MidiBinding>& binds)
    {
        binds = { trackBinding, auxBinding, obsolete, banked, bankedObsolete };
    });
    const auto boundIndex = [&session] (int cc)
    {
        for (const auto& b : session.midiBindings.current())
            if (b.dataNumber == cc) return b.paramIndex;
        return -1;
    };
    engine.consumePluginStateAfterLoad();
    if (! ctx.expect (engine.publishPluginStateForSave (true) && SessionSerializer::save (session, saved)
                      && SessionSerializer::load (session, saved), "could not round-trip the pending knob units"))
        return ctx.verdict();
    ctx.expect (track.builtinStateBase64 == preset && lane.builtinStateBase64[0] == preset,
                "the pending knob presets changed before prepare");
    ctx.expect (boundIndex (74) == kOutput && boundIndex (75) == kOutput && boundIndex (76) == 99,
                "Save wrote new binding indices beside the old knob presets");
    engine.consumePluginStateAfterLoad();
    CloneTrackAction clone (session, engine, 1, 0);
    if (clone.perform())
    {
        ctx.expect (false, "Clone displaced a preset before the destination bindings could migrate");
        clone.undo();
    }
    ctx.expect (strip.hasPendingBuiltinRestore() && track.builtinStateBase64 == preset && boundIndex (74) == kOutput,
                "the refused clone changed the pending preset or its binding");
    const auto allBindings = session.midiBindings.current();
    session.midiBindings.mutate ([&] (std::vector<MidiBinding>& binds) { binds = { banked }; });
    CloneTrackAction bankClone (session, engine, 1, 0);
    if (bankClone.perform())
    {
        ctx.expect (false, "Clone displaced a preset with a pending banked binding");
        bankClone.undo();
    }
    const auto move = planBlockMove ({ 0 }, 2);
    const auto blocked = [&] (const TrackMovePlan& plan)
    {
        return trackMoveRefusalFor (session, engine, plan).kind == TrackMoveRefusal::Kind::Loading;
    };
    ctx.expect (blocked (move), "Move left the old banked Output without its preset");
    const auto bindOnly = [&] (const MidiBinding& binding)
    {
        session.midiBindings.mutate ([&] (std::vector<MidiBinding>& binds) { binds = { binding }; });
    };
    auto nextTrack = trackBinding;
    nextTrack.targetIndex = 1;
    nextTrack.paramIndex = 16;
    bindOnly (nextTrack);
    ctx.expect (blocked (move), "Move would drop the next track's Auto Comp binding");
    auto nextBank = bankedObsolete;
    nextBank.targetIndex = 1;
    bindOnly (nextBank);
    ctx.expect (blocked (planBlockMove ({ 3 }, 0)), "a shift would disable the next banked Auto Comp binding");
    bindOnly (auxBinding);
    if (ctx.expect (commitTrackMove (engine, move), "an aux binding blocked an unrelated track move"))
    {
        bindOnly (trackBinding);
        ctx.expect (! undoTransaction (engine) && &engine.getStrip (1) == &strip,
                    "Undo moved the old preset onto a new binding");
        bindOnly (auxBinding);
        if (&engine.getStrip (1) == &strip) ctx.expect (undoTransaction (engine), "could not undo a safe move");
        bindOnly (nextBank);
        ctx.expect (! engine.getUndoManager().redo() && &engine.getStrip (0) == &strip,
                    "Redo moved the old preset onto a new banked binding");
        bindOnly (auxBinding);
        if (&engine.getStrip (1) == &strip) ctx.expect (undoTransaction (engine), "could not restore the track order");
        engine.getUndoManager().clearUndoHistory();
    }
    session.midiBindings.mutate ([&] (std::vector<MidiBinding>& binds) { binds = allBindings; });
    if (! ctx.expect (SessionSerializer::save (session, original), "could not capture the pre-device baseline"))
        return ctx.verdict();
    auto baseline = engine.capturePluginNormalizationBaseline();
    auto baselineJson = dusk::fs::loadFileAsString (original);
    auto autosave = baseline;
    auto autosaveJson = baselineJson;
    engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    const auto isOutput = [&boundIndex] (const builtin::NativeBuiltinSlot& slot, int cc)
    {
        const int index = boundIndex (cc);
        const auto* info = slot.paramInfo (index);
        return info != nullptr && info->id != nullptr && std::string (info->id) == "outputGain"
            && std::abs (slot.getParamValue (index) + 3.0f) < 1.0e-6f;
    };
    ctx.expect (isOutput (strip.getBuiltinSlot(), 74), "the track binding moved off Output after prepare");
    ctx.expect (isOutput (aux.getBuiltinSlot (0), 75), "the aux binding moved off Output after prepare");
    ctx.expect (boundIndex (76) == -1, "the obsolete binding survived the knob migration");
    if (! ctx.expect (engine.publishPluginStateForSave (false) && SessionSerializer::save (session, saved),
                      "could not save the migrated knob presets"))
        return ctx.verdict();
    const auto migrated = dusk::fs::loadFileAsString (saved);
    ctx.expect (engine.normalizePluginBaseline (baseline, baselineJson) && baselineJson == migrated,
                "deferred knob presets and bindings made an untouched session appear edited");

    strip.getBuiltinSlot().setParamValue (boundIndex (74), 2.0f);
    aux.getBuiltinSlot (0).setParamValue (boundIndex (75), 4.0f);
    session.midiBindings.mutate ([] (std::vector<MidiBinding>& binds) { binds.clear(); });
    const auto edited = directory / "edited.json";
    if (! ctx.expect (engine.publishPluginStateForSave (false) && SessionSerializer::save (session, edited),
                      "could not snapshot edits after prepare"))
        return ctx.verdict();
    ctx.expect (engine.normalizePluginBaseline (autosave, autosaveJson) && autosaveJson == migrated
                && autosaveJson != dusk::fs::loadFileAsString (edited),
                "the autosave baseline did not distinguish a deferred restore from later edits");
    if (! ctx.expect (SessionSerializer::load (session, saved), "could not reopen the migrated knob presets"))
        return ctx.verdict();
    engine.consumePluginStateAfterLoad();
    ctx.expect (track.builtinStateBase64 != preset && lane.builtinStateBase64[0] != preset
                && isOutput (strip.getBuiltinSlot(), 74) && isOutput (aux.getBuiltinSlot (0), 75),
                "Output bindings did not survive the prepared session round-trip");

    const auto restored = deserializeBindingsPreset (serializeBindingsPreset (session.midiBindings.current()));
    if (! ctx.expect (restored.has_value(), "could not reopen the migrated MIDI preset"))
        return ctx.verdict();
    session.midiBindings.mutate ([&] (std::vector<MidiBinding>& binds) { binds = *restored; });
    for (const auto& binding : *restored)
        if (binding.dataNumber == 77)
            ctx.expect (binding.vst3BankParameters[2] && binding.vst3BankParameters[2]->id == 42,
                        "the third bank lost its VST3 identity");
    auto& other = engine.getChannelStrip (Session::kBankSize);
    if (! ctx.expect (other.loadBuiltin ("dusk.builtin.tape", error), "could not load Tape on the second bank"))
        return ctx.verdict();
    ctx.cleanup ([&other] { other.unloadBuiltin(); });
    for (int bank : { 0, 1 })
    {
        session.activeBank.store (bank, std::memory_order_relaxed);
        auto& slot = engine.getChannelStrip (bank * Session::kBankSize).getBuiltinSlot();
        const int output = boundIndex (74);
        slot.setParamValue (output, 0.0f);
        slot.setParamValue (kOutput, 0.0f);
        slot.setParamValue (16, 0.0f);
        dusk::MidiBuffer events;
        const std::uint8_t cc[] { 0xb0, 77, 127 }, missing[] { 0xb0, 78, 127 };
        events.addEvent (cc, 3, 0);
        events.addEvent (missing, 3, 0);
        ctx.pumpWithMidi (0, std::move (events));
        engine.serviceNativeParamQueues();
        ctx.expect (std::abs (slot.getParamValue (output) - (bank == 0 ? 12.0f : 0.0f)) < 1.0e-6f,
                    "banked Output drove the wrong parameter on bank " + std::to_string (bank + 1));
        ctx.expect (std::abs (slot.getParamValue (kOutput) - (float) bank) < 1.0e-6f
                    && std::abs (slot.getParamValue (16) - (float) bank) < 1.0e-6f,
                    "banked Auto Cal or Auto Comp moved on the wrong bank " + std::to_string (bank + 1));
    }
    other.unloadBuiltin();

    if (! ctx.expect (SessionSerializer::load (session, original), "could not reopen the old knob presets"))
        return ctx.verdict();
    engine.consumePluginStateAfterLoad();
    ctx.expect (SessionSerializer::save (session, saved) && dusk::fs::loadFileAsString (saved) == migrated,
                "immediate knob migration left a stale preset in the saved baseline");

    const auto readyPreset = serializeBindingsPreset (session.midiBindings.current());
    strip.unloadBuiltin();
    aux.unloadBuiltin (0);
    strip.resetPreparationForScenario();
    aux.resetPreparationForScenario();
    if (! ctx.expect (SessionSerializer::load (session, original), "could not queue the old knob presets"))
        return ctx.verdict();
    engine.consumePluginStateAfterLoad();
    ctx.expect (serializeBindingsPreset (session.midiBindings.current()) != readyPreset
                && ! canTransferMidiBindingsPreset (engine, session.midiBindings.current()),
                "Export allowed legacy knob indices in a current binding preset");

    // Tape Machine 2's Auto Comp is outside the old knob unit's parameter list.
    trackBinding.paramIndex = auxBinding.paramIndex = banked.paramIndex = 16;
    auto typed = trackBinding;
    typed.dataNumber = 79;
    typed.vst3Parameter = Vst3BindingParameter { "other-insert", {}, 42 };
    const auto incoming = deserializeBindingsPreset (
        serializeBindingsPreset ({ trackBinding, auxBinding, banked, typed }));
    if (! ctx.expect (incoming && incoming->size() == 4, "the current binding preset did not parse"))
        return ctx.verdict();
    ctx.expect (! canTransferMidiBindingsPreset (engine, *incoming)
                && ! canTransferMidiBindingsPreset (engine, { trackBinding })
                && ! canTransferMidiBindingsPreset (engine, { auxBinding })
                && ! canTransferMidiBindingsPreset (engine, { banked }),
                "Import allowed a pending track, aux or banked migration to reinterpret Auto Comp");
    auto otherTrack = trackBinding;
    otherTrack.targetIndex = 1;
    auto unchanged = auxBinding;
    unchanged.paramIndex = 0;
    auto typedBank = banked;
    typedBank.vst3BankParameters[0] = typed.vst3Parameter;
    const std::vector<MidiBinding> unaffected { otherTrack, unchanged, typedBank, incoming->back() };
    if (! ctx.expect (canTransferMidiBindingsPreset (engine, {})
                      && canTransferMidiBindingsPreset (engine, unaffected),
                      "pending knobs prevented a clear or an unrelated preset transfer"))
        return ctx.verdict();
    session.midiBindings.mutate ([&] (std::vector<MidiBinding>& binds) { binds = unaffected; });
    if (! ctx.expect (SessionSerializer::save (session, original), "could not save the imported bindings"))
        return ctx.verdict();
    baseline = engine.capturePluginNormalizationBaseline();
    baselineJson = dusk::fs::loadFileAsString (original);
    engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    ctx.expect (canTransferMidiBindingsPreset (engine, *incoming),
                "current bindings stayed blocked after the first prepare");
    ctx.expect (boundIndex (79) == 16 && serializeBindingsPreset (session.midiBindings.current())
                == serializeBindingsPreset (unaffected), "the old knobs changed an unrelated or typed VST3 binding");
    ctx.expect (engine.publishPluginStateForSave (false) && SessionSerializer::save (session, saved)
                && engine.normalizePluginBaseline (baseline, baselineJson)
                && baselineJson == dusk::fs::loadFileAsString (saved),
                "deferred knob migration made the saved binding preset appear edited");
    return ctx.verdict();
}

const ScenarioRegistrar pendingBuiltinRegistrar { Scenario {
    "plugin.pending_builtin_state_before_prepare", { "plugin", "state", "autosave" }, Needs::Engine, {},
    [] (ScenarioContext& ctx) -> std::optional<ScenarioResult> { return runPendingBuiltinState (ctx); }
} };

const ScenarioRegistrar registrar { Scenario {
    "clap.state_roundtrip",
    { "clap", "state", "plugin" },
    Needs::Engine,
    { "multi_bus.clap" },
    [] (ScenarioContext& ctx) -> std::optional<ScenarioResult>
    {
       #if DUSKSTUDIO_HAS_NATIVE_CLAP
        return runRoundTrip (ctx);
       #else
        (void) ctx;
        return ScenarioResult::skip ("built without the native CLAP host");
       #endif
    }
} };
const ScenarioRegistrar cheapNativeIdentityRegistrar { Scenario {
    "plugin.native_identity_without_capture", { "plugin", "state", "autosave" }, Needs::Engine, { "multi_bus.clap" },
    [] (ScenarioContext& ctx) -> std::optional<ScenarioResult>
    {
       #if DUSKSTUDIO_HAS_NATIVE_CLAP
        return runCheapNativeIdentity (ctx);
       #else
        (void) ctx;
        return ScenarioResult::skip ("built without the native CLAP host");
       #endif
    }
} };
const ScenarioRegistrar cheapStandardIdentityRegistrar { Scenario {
    "plugin.standard_identity_without_capture", { "plugin", "state", "autosave" }, Needs::Engine, { "relayout.vst3" },
    [] (ScenarioContext& ctx) -> std::optional<ScenarioResult>
    {
       #if DUSKSTUDIO_HAS_NATIVE_VST3
        return runCheapStandardIdentity (ctx);
       #else
        (void) ctx;
        return ScenarioResult::skip ("built without the VST3 fixture");
       #endif
    }
} };
} // namespace
} // namespace duskstudio::scenario
