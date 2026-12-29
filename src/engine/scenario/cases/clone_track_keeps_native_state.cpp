#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "../../AudioEngine.h"
#include "../../Transport.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../foundation/Json.h"
#include "../../../session/AutomationRecorder.h"
#include "../../../session/ParamEditAction.h"
#include "../../../session/RegionEditActions.h"
#include "../../../session/SavedLv2States.h"
#include "../../../session/Session.h"
#include "../../../session/SessionSerializer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace duskstudio::scenario
{
namespace
{
#if DUSKSTUDIO_HAS_NATIVE_CLAP || DUSKSTUDIO_HAS_NATIVE_LV2 || DUSKSTUDIO_HAS_NATIVE_VST3
constexpr int kSourceTrack = 2;
constexpr int kCloneTrack  = 5;

struct SavedInsert
{
    std::string path, pluginId, state;
};

[[maybe_unused]] SavedInsert savedClap (const Track& track)
{
    return { track.nativeClapPath, track.nativeClapPluginId, track.nativeClapStateBase64 };
}

[[maybe_unused]] SavedInsert savedLv2 (const Track& track)
{
    return { track.nativeLv2Path, track.nativeLv2PluginId, track.nativeLv2StateBase64 };
}

[[maybe_unused]] SavedInsert savedVst3 (const Track& track)
{
    return { track.nativeVst3Path, track.nativeVst3PluginId, track.nativeVst3StateBase64 };
}

template <typename ReadFn, typename LoadFn, typename LoadedFn>
void runFormat (ScenarioContext& ctx, const char* format, ReadFn&& read,
                LoadFn&& load, LoadedFn&& isLoaded)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    const std::string prefix = std::string (format) + ": ";

    if (! ctx.expect (load (kSourceTrack), prefix + "could not load the fixture on the source track"))
        return;

    if (! ctx.expect (engine.publishPluginStateForSave (true), prefix + "the initial save failed"))
        return;
    const SavedInsert source = read (session.track (kSourceTrack));
    if (! ctx.expect (! source.state.empty(), prefix + "the source published no state"))
        return;

    // Between picking this plug-in over a built-in and the next save, the
    // model can still name the built-in that the live slot evicted.
    session.track (kSourceTrack).builtinUnitId = "dusk.builtin.tape";

    auto& undo = engine.getUndoManager();
    undo.clearUndoHistory();
    undo.beginNewTransaction();
    if (! ctx.expect (undo.perform (new CloneTrackAction (session, engine,
                                                          kSourceTrack, kCloneTrack)),
                      prefix + "the clone action refused to run"))
        return;

    ctx.expect (session.track (kCloneTrack).builtinUnitId.empty(),
                prefix + "the clone brought back the evicted built-in");
    ctx.expect (isLoaded (kCloneTrack), prefix + "the clone left the destination slot empty");
    const SavedInsert clone = read (session.track (kCloneTrack));
    ctx.expect (clone.pluginId == source.pluginId, prefix + "the clone loaded a different plugin");
    ctx.expect (! clone.state.empty(), prefix + "the clone persisted no state");

    // A save straight after the clone has to see the same bytes on both tracks:
    // the destination's live plugin must hold the source's settings, not just
    // the session string the action wrote. Both are published through the same
    // path here - the state a slot serialises depends on whether it has a
    // file-state directory, so a blob captured by the action and one captured by
    // the save path are not comparable byte for byte.
    ctx.expect (engine.publishPluginStateForSave (true), prefix + "the save after cloning failed");
    const SavedInsert savedSource = read (session.track (kSourceTrack));
    ctx.expect (read (session.track (kCloneTrack)).state == savedSource.state,
                prefix + "the cloned plugin published different state from the source");
    ctx.expect (savedSource.state == source.state, prefix + "the source's own state changed across the clone");

    ctx.expect (undo.undo(), prefix + "undo refused");
    ctx.expect (! isLoaded (kCloneTrack), prefix + "undo left the clone loaded");
    const SavedInsert undone = read (session.track (kCloneTrack));
    ctx.expect (undone.path.empty(), prefix + "undo left the clone's persisted path behind");
    ctx.expect (undone.state.empty(), prefix + "undo left the clone's persisted state behind");
    ctx.expect (isLoaded (kSourceTrack), prefix + "undo also unloaded the source");

    ctx.expect (undo.redo(), prefix + "redo refused");
    ctx.expect (isLoaded (kCloneTrack), prefix + "redo left the destination slot empty");
    ctx.expect (engine.publishPluginStateForSave (true), prefix + "the save after redo failed");
    ctx.expect (read (session.track (kCloneTrack)).state == read (session.track (kSourceTrack)).state,
                prefix + "redo restored different state");

    undo.clearUndoHistory();
}

// No block has run since the edit, so the plug-in has yet to be handed it. A save writes
// it all the same, and the copy has it.
template <typename ReadFn, typename LoadFn, typename EditFn>
void runAfterAnEdit (ScenarioContext& ctx, const char* format, ReadFn&& read,
                     LoadFn&& load, EditFn&& edit)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    const std::string prefix = std::string (format) + " with an edit still queued: ";

    if (! ctx.expect (load (kSourceTrack), prefix + "could not load the fixture on the source track"))
        return;
    engine.publishPluginStateForSave (true);
    const auto unedited = read (session.track (kSourceTrack)).state;

    auto& undo = engine.getUndoManager();
    undo.clearUndoHistory();
    undo.beginNewTransaction();
    edit (kSourceTrack);
    if (ctx.expect (undo.perform (new CloneTrackAction (session, engine, kSourceTrack, kCloneTrack)),
                    prefix + "the clone action refused to run"))
    {
        engine.publishPluginStateForSave (true);
        const auto edited = read (session.track (kSourceTrack)).state;
        ctx.expect (edited != unedited, prefix + "a save did not write it");
        ctx.expect (read (session.track (kCloneTrack)).state == edited, prefix + "the clone missed it");
    }
    undo.clearUndoHistory();
}

#if DUSKSTUDIO_HAS_NATIVE_CLAP
// A plug-in that refuses the state it is given is left out, with that state kept, and a
// copy of it is no different. Loaded, the copy would play at its defaults, and the next
// save would write those over the state.
void runRefusedState (ScenarioContext& ctx, const std::filesystem::path& fixture)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    const std::string refused = "AH9C";   // three bytes that are no state of the fixture's
    auto& source = session.track (kSourceTrack);
    source.nativeClapPath = fixture.u8string();
    source.nativeClapPluginId = "studio.dusk.test.multi-bus";
    source.nativeClapStateBase64 = refused;
    engine.getChannelStrip (kSourceTrack).markNativeClapRestoreFailed();

    auto& undo = engine.getUndoManager();
    undo.clearUndoHistory();
    undo.beginNewTransaction();
    if (ctx.expect (undo.perform (new CloneTrackAction (session, engine, kSourceTrack, kCloneTrack)),
                    "CLAP with a refused state: the clone action refused to run"))
    {
        const auto& strip = engine.getChannelStrip (kCloneTrack);
        ctx.expect (! strip.isNativeClapLoaded() && strip.nativeClapReloadFailed(),
                    "CLAP with a refused state: the clone plays at its defaults");
        ctx.expect (engine.publishPluginStateForSave (true), "CLAP with a refused state: a save failed");
        ctx.expect (savedClap (session.track (kCloneTrack)).state == refused
                        && savedClap (source).state == refused,
                    "CLAP with a refused state: a save wrote over it");
    }
    undo.clearUndoHistory();
}
#endif

// Carried state that does not decode stays with a plug-in that is offline, through
// a clone over it, the Undo, the Redo, and a clone of it. Loaded, the plug-in would
// play at its defaults, and the next save would write those over the text.
template <typename WriteFn, typename ReadFn, typename OfflineFn>
void runUnreadableState (ScenarioContext& ctx, const char* format, WriteFn&& write, ReadFn&& read, OfflineFn&& isOffline)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    const auto prefix = std::string (format) + " with state that cannot be read: ";
    const std::string text = "not base64!";
    write (session.track (kCloneTrack), text);
    engine.consumePluginStateAfterLoad();
    ctx.expect (isOffline (kCloneTrack), prefix + "the plug-in was loaded with the session");
    const auto keeps = [&] (int track, const std::string& when)
    {
        ctx.expect (isOffline (track), prefix + "it is loaded after " + when);
        ctx.expect (engine.publishPluginStateForSave (true), prefix + "a save failed after " + when);
        const auto saved = read (session.track (track));
        ctx.expect (saved.state == text && ! saved.path.empty(), prefix + "the state was lost after " + when);
    };

    auto& undo = engine.getUndoManager();
    undo.clearUndoHistory();
    undo.beginNewTransaction();
    if (ctx.expect (undo.perform (new CloneTrackAction (session, engine, kSourceTrack, kCloneTrack)),
                    prefix + "an empty track was not cloned over it"))
    {
        ctx.expect (read (session.track (kCloneTrack)).path.empty(), prefix + "the clone left it on the track");
        ctx.expect (undo.undo(), prefix + "undo refused");
        keeps (kCloneTrack, "the undo");
        ctx.expect (undo.redo() && undo.undo(), prefix + "redo or the undo of it refused");
        keeps (kCloneTrack, "a redo and its undo");
    }

    undo.clearUndoHistory();
    undo.beginNewTransaction();
    if (ctx.expect (undo.perform (new CloneTrackAction (session, engine, kCloneTrack, kSourceTrack)),
                    prefix + "its track was not cloned"))
        keeps (kSourceTrack, "a clone of it");
#if DUSKSTUDIO_HAS_NATIVE_CLAP && DUSKSTUDIO_HAS_NATIVE_VST3
    // A failed pick evicts the old host, including its restore flag. The
    // session can still name the old insert until a save.
    auto& strip = engine.getChannelStrip (kSourceTrack);
    if (strip.nativeInsertRestoreFailed())
    {
        std::string error;
        const bool loaded = strip.nativeClapReloadFailed()
            ? strip.loadNativeVst3 (ctx.tempDir() / "missing.vst3", error)
            : strip.loadNativeClap (ctx.tempDir() / "missing.clap", error);
        ctx.expect (! loaded && ! strip.nativeInsertRestoreFailed(), prefix + "the failed pick did not evict it");
        undo.beginNewTransaction();
        ctx.expect (undo.perform (new CloneTrackAction (session, engine, kSourceTrack, kCloneTrack))
                    && engine.publishPluginStateForSave (true), prefix + "could not clone after the failed pick");
        ctx.expect (read (session.track (kSourceTrack)).path.empty(), prefix + "the source kept it after eviction");
        ctx.expect (read (session.track (kCloneTrack)).path.empty(), prefix + "the clone brought it back after eviction");
    }
#endif
    undo.clearUndoHistory();
}

#if DUSKSTUDIO_HAS_NATIVE_LV2
// The file-state fixture passes audio only once it has read its file back, and a restore
// makes another file in the slot's folder.
struct Lv2Files
{
    static constexpr const char* kPlugin = "urn:duskstudio:test:file-state";
    ScenarioContext& ctx;
    std::string prefix;
    Session& session = ctx.session();
    AudioEngine& engine = ctx.engine();
    std::filesystem::path file = ctx.sessionDir() / "session.json";

    bool load (int track, const std::filesystem::path& bundle)
    {
        std::string error;
        return ctx.expect (engine.getChannelStrip (track).getNativeLv2Slot().load (
                               bundle, ScenarioContext::kSampleRate, ScenarioContext::kBlockSize, error, kPlugin),
                           prefix + "could not load the fixture: " + error);
    }

    void save (const std::string& when)
    {
        ctx.expect (engine.publishPluginStateForSave (true) && SessionSerializer::save (session, file),
                    prefix + "the save " + when + " failed");
        savedlv2states::dropUnnamed (ctx.sessionDir());
    }

    void reopen (const std::string& when, bool installed = true)
    {
        ctx.expect (SessionSerializer::load (session, file), prefix + "could not reopen " + when);
        engine.consumePluginStateAfterLoad();
        ctx.expect (engine.getLastPluginLoadFailures().empty() == installed,
                    prefix + (installed ? "a plug-in reported a failure " : "no plug-in reported a failure ") + when);
    }

    void plays (int track, const std::string& when)
    {
        auto& strip = engine.getChannelStrip (track);
        const auto label = prefix + "track " + std::to_string (track + 1);
        if (! ctx.expect (strip.isNativeLv2Loaded(), label + " is offline " + when)) return;
        std::array<float, ScenarioContext::kBlockSize> left {}, right {};
        left.fill (0.25f);
        right.fill (-0.5f);
        strip.getNativeLv2Slot().processStereo (left.data(), right.data(), left.data(), right.data(),
                                                ScenarioContext::kBlockSize);
        ctx.expect (left.front() > 0.2f && right.front() < -0.4f, label + " did not find its file " + when);
        ctx.expect (strip.getNativeLv2Slot().missingStateFiles().empty(), label + " misses a file " + when);
    }
};

// The copy finds its file and makes the other, and an Undo gives a track back the plug-in
// it had with its own file, also when a save came in between.
void runLv2Files (ScenarioContext& ctx, const std::filesystem::path& fixture)
{
    Lv2Files files { ctx, "LV2 files: " };
    if (! files.load (kSourceTrack, fixture) || ! files.load (kCloneTrack, fixture)) return;
    files.save ("before the clone");
    files.reopen ("before the clone");
    files.plays (kSourceTrack, "before the clone");
    files.plays (kCloneTrack, "before the clone");

    auto& undo = files.engine.getUndoManager();
    undo.clearUndoHistory();
    undo.beginNewTransaction();
    if (ctx.expect (undo.perform (new CloneTrackAction (files.session, files.engine, kSourceTrack, kCloneTrack)),
                    "LV2 files: the clone action refused to run"))
    {
        files.plays (kCloneTrack, "in the clone");
        files.plays (kSourceTrack, "after the clone");
        // Two saves, so the generation the track had before is neither cur/ nor prev/.
        files.save ("after the clone");
        files.save ("again after the clone");
        files.plays (kCloneTrack, "once the clone is saved");

        ctx.expect (undo.undo(), "LV2 files: undo refused");
        files.plays (kCloneTrack, "after the undo");
        files.save ("after the undo");
        ctx.expect (undo.redo(), "LV2 files: redo refused");
        files.plays (kCloneTrack, "after the redo");
        files.save ("after the redo");
    }
    undo.clearUndoHistory();
    files.reopen ("after the redo");
    files.plays (kSourceTrack, "reopened after the redo");
    files.plays (kCloneTrack, "reopened after the redo");
}

// A copy made while the plug-in is not installed has its file in the session folder too,
// for when the plug-in is back: the snapshot it was made from goes when the program ends.
void runLv2FilesWhileOffline (ScenarioContext& ctx, const std::filesystem::path& fixture)
{
    Lv2Files files { ctx, "LV2 files, not installed: " };
    const auto installed = ctx.tempDir() / "plugins" / "file_state.lv2";
    const auto elsewhere = ctx.tempDir() / "uninstalled";
    std::error_code ec;
    std::filesystem::create_directories (installed.parent_path(), ec);
    std::filesystem::copy (fixture, installed, std::filesystem::copy_options::recursive, ec);
    if (! ctx.expect (! ec, files.prefix + "could not copy the fixture: " + ec.message())
        || ! files.load (kSourceTrack, installed))
        return;
    files.save ("before the clone");

    auto& undo = files.engine.getUndoManager();
    const auto clone = [&]
    {
        undo.clearUndoHistory();
        undo.beginNewTransaction();
        ctx.expect (undo.perform (new CloneTrackAction (files.session, files.engine, kSourceTrack, kCloneTrack)),
                    files.prefix + "the clone action refused to run");
        ctx.expect (! files.engine.getChannelStrip (kCloneTrack).isNativeLv2Loaded(),
                    files.prefix + "the clone loaded what is not there");
    };
    const auto putBack = [&] (const std::string& when)
    {
        undo.clearUndoHistory();
        std::filesystem::rename (elsewhere, installed, ec);
        ctx.expect (! ec, files.prefix + "could not put the plug-in back " + when);
        files.reopen (when);
        files.plays (kSourceTrack, when);
        files.plays (kCloneTrack, when);
    };

    std::filesystem::rename (installed, elsewhere, ec);
    files.reopen ("without the plug-in", false);
    clone();
    files.save ("after the clone");
    ctx.expect (undo.undo(), files.prefix + "undo refused");
    files.save ("after the undo");
    ctx.expect (undo.redo(), files.prefix + "redo refused");
    files.save ("after the redo");
    files.save ("again after the redo");
    putBack ("with the plug-in back");

    // Removed while the session is open, it still runs on the first track.
    std::filesystem::rename (installed, elsewhere, ec);
    clone();
    for (const char* when : { "after the clone of one that runs", "again after it", "once more after it" })
        files.save (when);
    putBack ("with the plug-in back once more");
}

// An Undo or Redo that cannot put back the files a save has removed does nothing, and
// works once it can. The steps before it stay too.
void runLv2FilesInTheWay (ScenarioContext& ctx, const std::filesystem::path& fixture)
{
    Lv2Files files { ctx, "LV2 files with something in the way: " };
    if (! files.load (kSourceTrack, fixture) || ! files.load (kCloneTrack, fixture)) return;
    files.save ("before the clone");
    files.reopen ("before the clone");

    auto& undo = files.engine.getUndoManager();
    undo.clearUndoHistory();
    auto& mute = files.session.track (kSourceTrack).strip.mute;
    const bool before = mute.load();
    undo.beginNewTransaction ("earlier edit");
    undo.perform (new ParamEditAction ([&mute, before] { mute.store (! before); },
                                       [&mute, before] { mute.store (before); }));
    undo.beginNewTransaction ("clone");
    if (! ctx.expect (undo.perform (new CloneTrackAction (files.session, files.engine, kSourceTrack, kCloneTrack)),
                      files.prefix + "the clone action refused to run"))
        return;

    const auto slot = files.engine.lv2TrackStateDirectory (kCloneTrack);
    const auto aside = ctx.tempDir() / "slot";
    const auto step = [&] (bool redo, const std::string& when)
    {
        for (int save = 0; save < 3; ++save) files.save (when);
        std::error_code ec;
        std::filesystem::rename (slot, aside, ec);
        ctx.expect (! ec && (std::ofstream (slot) << "no folder"), files.prefix + "could not get in the way " + when);
        ctx.expect (! (redo ? undo.redo() : undo.undo()), files.prefix + "it ran without the files " + when);
        ctx.expect ((redo ? undo.getRedoDescription() : undo.getUndoDescription()) == "clone",
                    files.prefix + "the refusal cost the history " + when);
        files.plays (kCloneTrack, "refused " + when);
        std::filesystem::remove (slot, ec);
        std::filesystem::rename (aside, slot, ec);
        ctx.expect (! ec, files.prefix + "could not get out of the way " + when);
        ctx.expect (redo ? undo.redo() : undo.undo(), files.prefix + "it refused with the way free " + when);
        files.plays (kCloneTrack, "with the way free " + when);
    };
    step (false, "after the clone");
    step (true, "after the undo");
    ctx.expect (undo.undo() && undo.getUndoDescription() == "earlier edit" && undo.undo() && mute.load() == before,
                files.prefix + "the earlier edit did not come back");
    undo.clearUndoHistory();
}

// Only Undo needs the destination's files. A session borrowing them from
// another session cannot write a snapshot there.
void runLv2FilesBorrowed (ScenarioContext& ctx, const std::filesystem::path& fixture)
{
    Lv2Files files { ctx, "LV2 files in another session: " };
    if (! files.load (kCloneTrack, fixture)) return;
    files.save ("before linking");
    const auto original = ctx.sessionDir();
    const auto linked = ctx.tempDir() / "linked";
    std::error_code ec;
    std::filesystem::create_directory (linked, ec);
    if (! ec) std::filesystem::copy_file (files.file, linked / "session.json", ec);
    if (! ec) std::filesystem::create_directory_symlink (original / "state", linked / "state", ec);
    if (! ctx.expect (! ec, files.prefix + "could not make the link: " + ec.message())) return;

    ctx.setSessionDirectory (linked);
    files.file = linked / "session.json";
    files.reopen ("through the link");
    files.plays (kCloneTrack, "before cloning");
    auto& undo = files.engine.getUndoManager();
    undo.clearUndoHistory();
    auto& mute = files.session.track (kSourceTrack).strip.mute;
    const bool before = mute.load();
    undo.beginNewTransaction ("earlier edit");
    undo.perform (new ParamEditAction ([&mute, before] { mute.store (! before); },
                                       [&mute, before] { mute.store (before); }));
    undo.beginNewTransaction();
    ctx.expect (! undo.perform (new CloneTrackAction (files.session, files.engine, kSourceTrack, kCloneTrack)),
                files.prefix + "the clone succeeded without a copy for undo");
    files.plays (kCloneTrack, "after the refused clone");
    ctx.expect (undo.getUndoDescription() == "earlier edit" && undo.undo() && mute.load() == before,
                files.prefix + "the refused clone cost the earlier edit");
    undo.clearUndoHistory();
    ctx.setSessionDirectory (original);
}
#endif

void clearTracks (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    for (const int t : { kSourceTrack, kCloneTrack })
    {
        auto& strip = engine.getChannelStrip (t);
        strip.unloadNativeClap();
        strip.unloadNativeLv2();
        strip.unloadNativeVst3();
        strip.unloadBuiltin();
        auto& track = session.track (t);
        track.builtinUnitId.clear();
        track.builtinStateBase64.clear();
        track.nativeClapPath.clear();
        track.nativeClapPluginId.clear();
        track.nativeClapStateBase64.clear();
        track.nativeLv2Path.clear();
        track.nativeLv2PluginId.clear();
        track.nativeLv2StateBase64.clear();
        track.nativeVst3Path.clear();
        track.nativeVst3PluginId.clear();
        track.nativeVst3StateBase64.clear();
    }
}

void runForeignInserts (ScenarioContext& ctx);

ScenarioResult runClone (ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    std::string missing;
    const auto find = [&ctx, &missing] (const char* name)
    {
        auto path = ctx.fixture (name);
        if (! path) missing += (missing.empty() ? "" : ", ") + std::string (name);
        return path;
    };

   #if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (const auto fixture = find ("multi_bus.clap"))
    {
        runFormat (ctx, "CLAP", savedClap,
                   [&] (int track)
                   {
                       auto& slot = engine.getChannelStrip (track).getNativeClapSlot();
                       std::string error;
                       if (! slot.load (*fixture, ScenarioContext::kSampleRate,
                                        ScenarioContext::kBlockSize, error,
                                        "studio.dusk.test.multi-bus"))
                       {
                           ctx.note ("CLAP load error: " + error);
                           return false;
                       }
                       // The fixture's state is its processed-block count.
                       std::array<float, ScenarioContext::kBlockSize> left {};
                       std::array<float, ScenarioContext::kBlockSize> right {};
                       for (int i = 0; i < 3; ++i)
                           slot.processStereo (left.data(), right.data(), left.data(),
                                               right.data(), ScenarioContext::kBlockSize);
                       return true;
                   },
                   [&] (int track) { return engine.getChannelStrip (track).isNativeClapLoaded(); });
        clearTracks (ctx);
        runRefusedState (ctx, *fixture);
        clearTracks (ctx);
        runUnreadableState (ctx, "CLAP",
                            [&] (Track& track, const std::string& state)
                            {
                                track.nativeClapPath = fixture->u8string();
                                track.nativeClapPluginId = "studio.dusk.test.multi-bus";
                                track.nativeClapStateBase64 = state;
                            },
                            savedClap,
                            [&] (int track) { return ! engine.getChannelStrip (track).isNativeClapLoaded(); });
        clearTracks (ctx);
    }
    if (const auto fixture = find ("param_touch.clap"))
    {
        const auto slotOf = [&engine] (int track) -> auto& { return engine.getChannelStrip (track).getNativeClapSlot(); };
        runAfterAnEdit (ctx, "CLAP", savedClap,
                        [&] (int track)
                        {
                            std::string error;
                            return slotOf (track).load (*fixture, ScenarioContext::kSampleRate,
                                                        ScenarioContext::kBlockSize, error,
                                                        "studio.dusk.test.param-touch");
                        },
                        [&] (int track) { slotOf (track).setParamValue (slotOf (track).paramInfo (0)->id, 0.25); });
        clearTracks (ctx);
    }
   #else
    runUnreadableState (ctx, "CLAP",
                        [] (Track& track, const std::string& state)
                        {
                            track.nativeClapPath = "foreign.clap";
                            track.nativeClapStateBase64 = state;
                        },
                        savedClap, [&] (int track) { return ! engine.getChannelStrip (track).isNativeClapLoaded(); });
    clearTracks (ctx);
   #endif

   #if DUSKSTUDIO_HAS_NATIVE_LV2
    if (const auto fixture = find ("file_state.lv2"))
    {
        runFormat (ctx, "LV2", savedLv2,
                   [&] (int track)
                   {
                       auto& slot = engine.getChannelStrip (track).getNativeLv2Slot();
                       std::string error;
                       if (! slot.load (*fixture, ScenarioContext::kSampleRate,
                                        ScenarioContext::kBlockSize, error,
                                        "urn:duskstudio:test:control-state"))
                       {
                           ctx.note ("LV2 load error: " + error);
                           return false;
                       }
                       for (int i = 0; i < slot.paramCount(); ++i)
                           if (const auto* info = slot.paramInfo (i);
                               info != nullptr && info->name == "Gain")
                               slot.setParamValue (info->id, 0.75);
                       return true;
                   },
                   [&] (int track) { return engine.getChannelStrip (track).isNativeLv2Loaded(); });
        clearTracks (ctx);
        runLv2Files (ctx, *fixture);
        clearTracks (ctx);
        runLv2FilesWhileOffline (ctx, *fixture);
        clearTracks (ctx);
        runLv2FilesInTheWay (ctx, *fixture);
        clearTracks (ctx);
        runLv2FilesBorrowed (ctx, *fixture);
        clearTracks (ctx);
        runUnreadableState (ctx, "LV2",
                            [&] (Track& track, const std::string& state)
                            {
                                track.nativeLv2Path = fixture->u8string();
                                track.nativeLv2PluginId = "urn:duskstudio:test:control-state";
                                track.nativeLv2StateBase64 = state;
                            },
                            savedLv2,
                            [&] (int track) { return ! engine.getChannelStrip (track).isNativeLv2Loaded(); });
        clearTracks (ctx);
    }
    if (const auto fixture = find ("state_probe.lv2"))
    {
        const auto slotOf = [&engine] (int track) -> auto& { return engine.getChannelStrip (track).getNativeLv2Slot(); };
        runAfterAnEdit (ctx, "LV2", savedLv2,
                        [&] (int track)
                        {
                            std::string error;
                            return slotOf (track).load (*fixture, ScenarioContext::kSampleRate,
                                                        ScenarioContext::kBlockSize, error);
                        },
                        [&] (int track)
                        {
                            for (int i = 0; i < slotOf (track).paramCount(); ++i)
                                if (const auto* info = slotOf (track).paramInfo (i); info->isPatchProperty)
                                    slotOf (track).setParamValue (info->id, 0.25);
                        });
        clearTracks (ctx);
    }
   #endif

   #if DUSKSTUDIO_HAS_NATIVE_VST3
    if (const auto fixture = find ("relayout.vst3"))
    {
        runFormat (ctx, "VST3", savedVst3,
                   [&] (int track)
                   {
                       auto& slot = engine.getChannelStrip (track).getNativeVst3Slot();
                       std::string error;
                       if (! slot.load (*fixture, ScenarioContext::kSampleRate,
                                        ScenarioContext::kBlockSize, error))
                       {
                           ctx.note ("VST3 load error: " + error);
                           return false;
                       }
                       for (int i = 0; i < slot.paramCount(); ++i)
                           if (const auto* info = slot.paramInfo (i);
                               info != nullptr && info->name == "Latency Mode")
                               slot.setParamValue (info->id, 1.0);
                       // This fixture requires audio buses and refuses a zero-sample flush.
                       std::array<float, ScenarioContext::kBlockSize> left {}, right {};
                       slot.processStereo (left.data(), right.data(), left.data(), right.data(),
                                           ScenarioContext::kBlockSize);
                       return ! slot.lastBlockFailed();
                   },
                   [&] (int track) { return engine.getChannelStrip (track).isNativeVst3Loaded(); });
        clearTracks (ctx);
        runUnreadableState (ctx, "VST3",
                            [&] (Track& track, const std::string& state)
                            {
                                track.nativeVst3Path = fixture->u8string();
                                track.nativeVst3StateBase64 = state;
                            },
                            savedVst3,
                            [&] (int track) { return ! engine.getChannelStrip (track).isNativeVst3Loaded(); });
        clearTracks (ctx);
    }
    // Its processor keeps its own copy of the gain, changed only by an edit handed to it.
    if (const auto fixture = find ("state_probe.vst3"))
    {
        const auto slotOf = [&engine] (int track) -> auto& { return engine.getChannelStrip (track).getNativeVst3Slot(); };
        runAfterAnEdit (ctx, "VST3", savedVst3,
                        [&] (int track)
                        {
                            std::string error;
                            return slotOf (track).load (*fixture, ScenarioContext::kSampleRate,
                                                        ScenarioContext::kBlockSize, error);
                        },
                        [&] (int track)
                        {
                            for (int i = 0; i < slotOf (track).paramCount(); ++i)
                                if (const auto* info = slotOf (track).paramInfo (i); info->name == "Gain")
                                    slotOf (track).setParamValue (info->id, 0.25);
                        });
        clearTracks (ctx);
    }
   #else
    runUnreadableState (ctx, "VST3",
                        [] (Track& track, const std::string& state)
                        {
                            track.nativeVst3Path = "foreign.vst3";
                            track.nativeVst3StateBase64 = state;
                        },
                        savedVst3, [&] (int track) { return ! engine.getChannelStrip (track).isNativeVst3Loaded(); });
    clearTracks (ctx);
   #endif

    runUnreadableState (ctx, "Built-in",
                        [] (Track& track, const std::string& state)
                        {
                            track.builtinUnitId = "dusk.builtin.tape";
                            track.builtinStateBase64 = state;
                        },
                        [] (const Track& track) { return SavedInsert { track.builtinUnitId, {}, track.builtinStateBase64 }; },
                        [&] (int track) { return ! engine.getChannelStrip (track).isBuiltinLoaded(); });
    clearTracks (ctx);
    runForeignInserts (ctx);

    const auto verdict = ctx.verdict();
    if (verdict.status != ScenarioStatus::Fail && ! missing.empty())
        return ScenarioResult::skip ("missing fixture: " + missing);
    return verdict;
}
#endif

// A converted older session's filter plays its format-7 dial while its
// frequency and voicing are the ones it was converted under. Clone Track
// copies the dial with both, and each band's marking, so the copy sounds like
// its source, and the undo puts back the destination's own.
ScenarioResult runCloneEqDials (ScenarioContext& ctx)
{
    using EqFreq = ChannelStripParams::EqFreq;
    constexpr int kSource = 3;
    constexpr int kDest   = 4;
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& src = session.track (kSource).strip;
    auto& dst = session.track (kDest).strip;

    const auto words = [] (const ChannelStripParams& strip)
    {
        return std::array<std::uint64_t, 2> { strip.hpfDial.raw(), strip.lpfDial.raw() };
    };
    const auto srcWords = words (src);
    ctx.cleanup ([&src, srcWords]
    {
        src.hpfDial.setRaw (srcWords[0]);
        src.lpfDial.setRaw (srcWords[1]);
    });
    for (const auto f : { EqFreq::Hpf, EqFreq::Lpf, EqFreq::Lf })
        ctx.keep (src.eqFreq (f));
    ctx.keep (src.eqBlackMode);
    ctx.keep (src.lpfEnabled);
    auto& undo = engine.getUndoManager();
    ctx.cleanup ([&undo] { undo.clearUndoHistory(); });

    const auto dialOf = [] (const ChannelStripParams& strip, const LegacyEqDial& dial, const std::atomic<float>& freq)
    {
        float hz = 0.0f;
        return dial.dialFor (freq, strip.eqBlackMode.load(), hz);
    };
    const auto hold = [] (ChannelStripParams& strip, LegacyEqDial& dial, std::atomic<float>& freq, float hz, float at)
    {
        freq.store (hz);
        dial.set (at, hz, strip.eqBlackMode.load());
    };
    src.eqBlackMode.store (true);
    src.lpfEnabled.store (true);
    src.lfFreq.store (400.0f);
    hold (src, src.hpfDial, src.hpfFreq, 316.0f, 300.0f);
    hold (src, src.lpfDial, src.lpfFreq, 9000.0f, 12000.0f);

    const auto dstBefore = words (dst);
    const bool dstBlack = dst.eqBlackMode.load();
    const float dstLpf = dst.lpfFreq.load();
    const float dstLf = dst.lfFreq.load();

    undo.clearUndoHistory();
    undo.beginNewTransaction();
    if (! ctx.expect (undo.perform (new CloneTrackAction (session, engine, kSource, kDest)),
                      "the clone action refused to run"))
        return ctx.verdict();
    const auto copied = [&]
    {
        return dst.eqBlackMode.load() && std::abs (dst.lpfFreq.load() - 9000.0f) < 1.0e-3f
               && dst.lpfEnabled.load() && std::abs (dst.lfFreq.load() - 400.0f) < 1.0e-3f
               && words (dst) == words (src)
               && dialOf (dst, dst.hpfDial, dst.hpfFreq) > 0.0f && dialOf (dst, dst.lpfDial, dst.lpfFreq) > 0.0f;
    };
    ctx.expect (copied(), "the clone did not carry the source's dials, LF marking, voicing and LPF");

    ctx.expect (undo.undo(), "undo refused");
    const bool restored = dst.eqBlackMode.load() == dstBlack && std::abs (dst.lpfFreq.load() - dstLpf) < 1.0e-3f
                          && std::abs (dst.lfFreq.load() - dstLf) < 1.0e-3f && words (dst) == dstBefore;
    ctx.expect (restored, "undo did not put back the destination's own dials, LF marking, voicing and LPF");

    ctx.expect (undo.redo(), "redo refused");
    ctx.expect (copied(), "redo did not carry the source's dials again");
    ctx.expect (undo.undo(), "the closing undo refused");
    return ctx.verdict();
}

nlohmann::json savedTrack (const Session& session, int index)
{
    const auto root = nlohmann::json::parse (SessionSerializer::serialize (session).toStdString(),
                                             nullptr, false);
    const auto& tracks = dusk::json::array (root, "tracks");
    return index < (int) tracks.size() ? tracks[(size_t) index] : nlohmann::json {};
}

#if DUSKSTUDIO_HAS_NATIVE_CLAP || DUSKSTUDIO_HAS_NATIVE_LV2 || DUSKSTUDIO_HAS_NATIVE_VST3
void runForeignInserts (ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& undo = engine.getUndoManager();
    const auto original = ctx.sessionDir() / "before-foreign-inserts.json";
    if (! ctx.expect (SessionSerializer::save (session, original), "could not save before the foreign insert test"))
        return;
    ctx.cleanup ([&session, &engine, &undo, original]
    {
        undo.clearUndoHistory();
        if (SessionSerializer::load (session, original)) engine.consumePluginStateAfterLoad();
    });

    const auto file = ctx.sessionDir() / "foreign-inserts.json";
    nlohmann::json root;
    root["tracks"][kSourceTrack] = { { "builtin_id", "dusk.builtin.tape" }, { "builtin_state", "bad!" } };
    root["tracks"][kCloneTrack] = { { "native_au_identifier", "aufx:Test:Dusk" }, { "native_au_state", "unreadable!" } };
    static constexpr int kSoundfontTrack = 11;
    const auto offlinePath = (ctx.tempDir() / std::filesystem::u8path (u8"Clavichord \u266d.sfz")).u8string();
    root["tracks"][kSoundfontTrack] = { { "native_multisample_path", offlinePath },
                                        { "native_multisample_state", "unreadable!" } };
#if ! DUSKSTUDIO_HAS_NATIVE_LV2
    static constexpr int kLv2Track = 10;
    root["tracks"][kLv2Track] = { { "native_lv2_path", "foreign.lv2" },
                                  { "native_lv2_plugin", "urn:duskstudio:test:file-state" },
                                  { "native_lv2_state", "QUJD" } };
#endif
    std::ofstream (file) << root;
    if (! ctx.expect (SessionSerializer::load (session, file), "could not read the foreign inserts")) return;
    engine.consumePluginStateAfterLoad();
    const auto check = [&] (int index, bool au, const std::string& when)
    {
        ctx.expect (engine.publishPluginStateForSave (true), "could not save " + when);
        const auto saved = savedTrack (session, index);
        ctx.expect (au ? saved.value ("native_au_identifier", "") == "aufx:Test:Dusk"
                         && saved.value ("native_au_state", "") == "unreadable!" && ! saved.contains ("builtin_id")
                       : saved.value ("builtin_id", "") == "dusk.builtin.tape"
                         && saved.value ("builtin_state", "") == "bad!" && ! saved.contains ("native_au_identifier"),
                    "wrong insert or state " + when);
    };
    check (kCloneTrack, true, "before cloning");
    undo.beginNewTransaction();
    if (! ctx.expect (undo.perform (new CloneTrackAction (session, engine, kSourceTrack, kCloneTrack)),
                      "could not clone over the Audio Unit")) return;
    check (kCloneTrack, false, "after cloning over the Audio Unit");
    ctx.expect (undo.undo(), "could not undo over the Audio Unit");
    check (kCloneTrack, true, "after restoring the Audio Unit");
    ctx.expect (undo.redo(), "could not redo over the Audio Unit");
    check (kCloneTrack, false, "after redoing over the Audio Unit");
    ctx.expect (undo.undo(), "could not undo a second time");
    undo.beginNewTransaction();
    ctx.expect (undo.perform (new CloneTrackAction (session, engine, kCloneTrack, kSourceTrack)),
                "could not clone the Audio Unit");
    check (kSourceTrack, true, "after cloning the Audio Unit");

    const auto cloneSoundfontTrack = [&]
    {
        undo.beginNewTransaction();
        return undo.perform (new CloneTrackAction (session, engine, kSoundfontTrack, kCloneTrack))
            && engine.publishPluginStateForSave (true);
    };
    ctx.expect (cloneSoundfontTrack()
                && savedTrack (session, kCloneTrack).value ("native_multisample_path", "") == offlinePath
                && savedTrack (session, kCloneTrack).value ("native_multisample_state", "") == "unreadable!",
                "the clone lost an offline soundfont");
#if DUSKSTUDIO_HAS_MULTISAMPLE
    ctx.expect (engine.getChannelStrip (kCloneTrack).nativeMultisampleReloadFailed(),
                "the clone did not report its offline soundfont");
#endif
    ctx.expect (undo.undo(), "could not undo the soundfont clone");
#if DUSKSTUDIO_HAS_MULTISAMPLE
    ctx.expect (! engine.getChannelStrip (kCloneTrack).nativeMultisampleReloadFailed(),
                "undo kept the discarded soundfont's offline warning");
#endif
    ctx.expect (! savedTrack (session, kCloneTrack).contains ("native_multisample_path"),
                "undo left the soundfont in the saved track");
    check (kCloneTrack, true, "after undoing the soundfont clone");

#if DUSKSTUDIO_HAS_MULTISAMPLE && DUSKSTUDIO_HAS_NATIVE_CLAP
    auto& strip = engine.getChannelStrip (kSoundfontTrack);
    std::string error;
    ctx.expect (! strip.loadNativeClap (ctx.tempDir() / "missing.clap", error)
                && ! strip.nativeMultisampleReloadFailed(), "the failed pick did not evict the soundfont");
    ctx.expect (cloneSoundfontTrack(), "could not clone after the failed pick");
    ctx.expect (! savedTrack (session, kSoundfontTrack).contains ("native_multisample_path"),
                "the source still saved the evicted soundfont");
    ctx.expect (! savedTrack (session, kCloneTrack).contains ("native_multisample_path"),
                "the clone brought back the evicted soundfont");
#endif

#if ! DUSKSTUDIO_HAS_NATIVE_LV2
    const auto before = savedTrack (session, kLv2Track);
    ctx.expect (before.value ("native_lv2_state", "") == "QUJD", "the session lost the LV2 state before cloning");
    const auto other = savedTrack (session, kSourceTrack);
    for (const int source : { kSourceTrack, kLv2Track })
    {
        const int destination = source == kSourceTrack ? kLv2Track : kSourceTrack;
        undo.beginNewTransaction();
        ctx.expect (! undo.perform (new CloneTrackAction (session, engine, source, destination)),
                    "cloned without a host to preserve the LV2 files");
        ctx.expect (savedTrack (session, kLv2Track) == before && savedTrack (session, kSourceTrack) == other,
                    "the refused LV2 clone changed a track");
    }
#endif

#if DUSKSTUDIO_HAS_MULTISAMPLE
    const auto pending = ctx.tempDir() / "pending.sfz";
    std::ofstream (pending) << "<region> key=60 sample=*sine\n";
    ctx.expect (engine.requestNativeMultisampleLoad (kCloneTrack, pending)
                && engine.hasPendingMultisampleLoad (kCloneTrack), "could not queue the destination soundfont");
    undo.beginNewTransaction();
    ctx.expect (undo.perform (new CloneTrackAction (session, engine, kSourceTrack, kCloneTrack))
                && ! engine.hasPendingMultisampleLoad (kCloneTrack),
                "cloning left the previous soundfont request active");
    engine.cancelNativeMultisampleLoad (kCloneTrack);
    // A cancelled request can still be decoding. Bounce waits for that
    // worker even after the slot has discarded the request.
    ctx.cleanupOnceSettled ([&engine]
    {
        engine.serviceMultisampleLoads();
        return ! engine.hasPendingMultisampleLoads();
    }, 10000, "the cancelled clone soundfont did not drain");
#endif

    undo.clearUndoHistory();
    auto& source = engine.getChannelStrip (kSourceTrack);
    auto& dest = engine.getChannelStrip (kCloneTrack);
    source.resetPreparationForScenario();
    dest.resetPreparationForScenario();
    root = {};
#if DUSKSTUDIO_HAS_NATIVE_AU
    static constexpr int kAuTrack = 7;
    auto& auSource = engine.getChannelStrip (kAuTrack);
    auSource.resetPreparationForScenario();
    root["tracks"][kAuTrack] = { { "native_au_identifier", "AudioUnit:Effects/aufx,Test,Dusk" } };
#endif
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    const auto fixture = ctx.fixture ("multi_bus.clap");
    if (fixture)
        root["tracks"][kSourceTrack] = { { "native_clap_path", fixture->u8string() },
                                         { "native_clap_plugin", "studio.dusk.test.multi-bus" } };
#endif
    root["tracks"][kCloneTrack] = { { "builtin_id", "dusk.builtin.utility" } };
    std::ofstream (file) << root;
    ctx.expect (SessionSerializer::load (session, file), "could not open pending inserts");
    engine.consumePluginStateAfterLoad();
#if DUSKSTUDIO_HAS_NATIVE_AU
    undo.beginNewTransaction();
    ctx.expect (auSource.hasPendingNativeAuRestore()
                && undo.perform (new CloneTrackAction (session, engine, kAuTrack, kCloneTrack))
                && dest.hasPendingNativeAuRestore(), "the clone did not queue its Audio Unit");
    ctx.expect (undo.undo() && ! dest.hasPendingNativeAuRestore() && dest.hasPendingBuiltinRestore(),
                "Undo left the pending Audio Unit on the destination");
    auSource.unloadNativeAu();
#endif
    undo.beginNewTransaction();
    ctx.expect (undo.perform (new CloneTrackAction (session, engine, kSourceTrack, kCloneTrack)),
                "could not clone before opening the device");
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (fixture)
        ctx.expect (dest.hasPendingNativeClapRestore(), "the clone did not queue its CLAP insert");
#endif
    ctx.expect (undo.undo() && dest.hasPendingBuiltinRestore(), "Undo lost the pending built-in");
    engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    ctx.expect (dest.isBuiltinLoaded() && dest.getBuiltinSlot().getPluginId() == "dusk.builtin.utility",
                "Undo lost the destination insert before opening the device");
    ctx.expect (undo.redo() && ! dest.isBuiltinLoaded(), "Redo left the destination insert loaded");
#if DUSKSTUDIO_HAS_NATIVE_CLAP
    if (fixture)
        ctx.expect (source.isNativeClapLoaded() && dest.isNativeClapLoaded(),
                    "Redo lost the CLAP insert after opening the device");
#endif
}
#endif

// Sorts every leaf path of a against b into the ones that agree and the ones
// that do not. Objects and same-length arrays are walked, so one missed key or
// element is named rather than hidden in its parent.
void compareLeaves (const nlohmann::json& a, const nlohmann::json& b, const std::string& path,
                    std::vector<std::string>& same, std::vector<std::string>& different)
{
    static const nlohmann::json absent;
    if (a.is_object() && b.is_object())
    {
        std::set<std::string> keys;
        for (auto it = a.begin(); it != a.end(); ++it) keys.insert (it.key());
        for (auto it = b.begin(); it != b.end(); ++it) keys.insert (it.key());
        for (const auto& key : keys)
        {
            const auto ia = a.find (key);
            const auto ib = b.find (key);
            compareLeaves (ia != a.end() ? *ia : absent, ib != b.end() ? *ib : absent,
                           path + "/" + key, same, different);
        }
        return;
    }
    if (a.is_array() && b.is_array() && a.size() == b.size() && ! a.empty())
    {
        for (size_t i = 0; i < a.size(); ++i)
            compareLeaves (a[i], b[i], path + "[" + std::to_string (i) + "]", same, different);
        return;
    }
    (a == b ? same : different).push_back (path);
}

std::string joined (const std::vector<std::string>& paths)
{
    std::string out;
    for (const auto& p : paths) out += (out.empty() ? "" : ", ") + p;
    return out;
}

// A clone carries everything a save writes for its source, bar the name it
// tags, and the undo puts the destination's own back. The source is moved off
// the destination's value on every key a save writes before cloning, and the
// case fails while any key is left unmoved, so a key the save learns later
// fails here until it is set below - and then again if the clone drops it.
ScenarioResult runCloneSavedFields (ScenarioContext& ctx)
{
    static constexpr int kOriginalKey = 6;
    static constexpr int kKeyTrack    = 7;
    static constexpr int kSource      = 8;
    static constexpr int kDest        = 9;
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& src = session.track (kSource);
    auto& undo = engine.getUndoManager();
    ctx.cleanup ([&undo] { undo.clearUndoHistory(); });

    const auto set = [&ctx] (auto& atom, auto value)
    {
        ctx.keep (atom);
        atom.store (value);
    };

    const auto colourWas = src.colour;
    const auto midiInWas = src.midiInputIdentifier;
    const auto midiOutWas = src.midiOutputIdentifier;
    const auto settingsWas = src.stripSettingsId;
    const auto routingWas = src.hardwareInsert.routing.current();
    auto& srcStrip = engine.getChannelStrip (kSource);
    auto& dstStrip = engine.getChannelStrip (kDest);
    ctx.keep (srcStrip.insertMode);
    ctx.cleanup ([&src, colourWas, midiInWas, midiOutWas, settingsWas, routingWas]
    {
        src.colour = colourWas;
        src.stripSettingsId = settingsWas;
        src.settingsAside.reset();
        src.recordingSettingsOnStrip = false;
        src.midiInputIdentifier = midiInWas;
        src.midiOutputIdentifier = midiOutWas;
        src.hardwareInsert.routing.publish (std::make_unique<HardwareInsertRouting> (routingWas));
    });

    auto& dstTrack = session.track (kDest);
    ctx.keep (dstTrack.strip.compKeySource);
    if (! ctx.expect (session.setTrackKeySource (kDest, kOriginalKey),
                      "could not set the destination's original key"))
        return ctx.verdict();
    src.name = "Source";
    src.colour = ~dstTrack.colour | 0xff000000u;

    auto& st = src.strip;
    set (st.faderDb, -7.25f);
    set (st.pan, 0.35f);
    set (st.mute, true);
    set (st.solo, true);
    set (st.phaseInvert, true);
    set (st.insertBypassed, true);
    set (st.faderGroupId, 3);
    set (src.inputMonitor, true);
    set (src.printEffects, true);
    src.stripSettingsId = newStripSettingsId();
    set (src.inputSource, 5);
    set (src.inputSourceR, 6);
    set (src.midiInputIndex, 2);
    src.midiInputIdentifier = "scenario-midi-in";
    // Past the end of any device list, so the clone's eager open is a no-op.
    set (src.midiOutputIndex, 200);
    src.midiOutputIdentifier = "scenario-midi-out";
    set (src.midiChannel, 9);
    set (src.mode, (int) Track::Mode::Stereo);
    for (auto& bus : st.busAssign) set (bus, true);
    set (st.auxSendsBypassed, true);
    for (size_t i = 0; i < st.auxSendDb.size(); ++i)
    {
        set (st.auxSendDb[i], -3.0f - 3.0f * (float) i);
        set (st.auxSendPreFader[i], true);
    }

    set (st.gateEnabled, true);
    set (st.gateThresholdDb, -32.0f);
    set (st.gateAttackMs, 4.0f);
    set (st.gateReleaseMs, 230.0f);
    set (st.hpfEnabled, true);
    set (st.hpfFreq, 120.0f);
    set (st.lpfEnabled, true);
    set (st.lpfFreq, 9000.0f);
    set (st.eqEnabled, true);
    set (st.eqBlackMode, true);
    set (st.lfGainDb, 3.0f);
    set (st.lfFreq, 150.0f);
    set (st.lmGainDb, -2.0f);
    set (st.lmFreq, 800.0f);
    set (st.lmQ, 1.5f);
    set (st.hmGainDb, 4.0f);
    set (st.hmFreq, 4000.0f);
    set (st.hmQ, 2.0f);
    set (st.hfGainDb, -5.0f);
    set (st.hfFreq, 10000.0f);
    set (st.digitalEq.values[82], -6.0f);
    set (st.digitalEq.values[85], 2.0f);
    st.digitalEq.presets = { 3, 7, 9 };

    set (st.compEnabled, true);
    set (st.compModePicked, true);
    set (st.compMode, 1);
    ctx.keep (st.compKeySource);
    if (! ctx.expect (session.canKeyTrackFrom (kDest, kKeyTrack)
                          && session.setTrackKeySource (kSource, kKeyTrack),
                      "could not set an external key that both tracks can use"))
        return ctx.verdict();
    set (st.compKeyListen, true);
    // Every compressor parameter the strip saves, off its default: a stepped
    // one a step on, a continuous one part of the way to the far end.
    for (const auto id : compStageParams (CompStage::Strip))
    {
        const auto& spec = compParamSpec (id);
        const float farEnd = spec.hostDefault < spec.hostMax ? spec.hostMax : spec.hostMin;
        set (st.comp.atom (id), spec.integer ? (spec.hostDefault < spec.hostMax ? spec.hostDefault + 1.0f
                                                                                 : spec.hostDefault - 1.0f)
                                             : spec.hostDefault + 0.37f * (farEnd - spec.hostDefault));
    }

    // The settings on the strip are the ones the track records with; it is
    // mixed with others, which wait aside.
    src.settingsAside.emplace (st);
    src.settingsAside->id = newStripSettingsId();
    src.settingsAside->lfGainDb = -4.0f;
    src.recordingSettingsOnStrip = true;

    auto& hw = src.hardwareInsert;
    set (hw.enabled, true);
    {
        HardwareInsertRouting routing;
        routing.outputChL = 2;
        routing.outputChR = 3;
        routing.inputChL = 4;
        routing.inputChR = 5;
        routing.latencySamples = 123;
        routing.format = 1;
        hw.routing.publish (std::make_unique<HardwareInsertRouting> (routing));
    }
    set (hw.outputGainDb, -2.0f);
    set (hw.inputGainDb, 1.5f);
    set (hw.dryWet, 0.6f);
    srcStrip.insertMode.store (ChannelStrip::kInsertHardware);

    {
        AudioTake take;
        take.id = session.allocateTakeId();
        take.name = "Take 1";
        take.file = session.getAudioDirectory().getChildFile ("clone_take.wav");
        take.timelineStart = 4800;
        take.lengthInSamples = 9600;
        take.numChannels = 2;
        take.provenance = { 1000, 2, false, true, src.stripSettingsId };
        src.takes.push_back (take);
        src.regions.push_back ({});
        src.regions.back().file = take.file;
        src.regions.back().timelineStart = 4800;
        src.regions.back().lengthInSamples = 9600;
        src.regions.back().takeId = take.id;
    }
    {
        MidiRegion region;
        region.lengthInSamples = 24000;
        region.lengthInTicks = 960;
        region.notes.push_back ({ 1, 64, 90, 0, 480 });
        region.previousTakes.push_back ({});
        region.previousTakes.back().lengthInTicks = 960;
        region.previousTakes.back().notes.push_back ({ 1, 67, 80, 0, 240 });
        src.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (1, region));
    }
    for (int p = 0; p < kNumAutomationParams; ++p)
        src.automationLanes[(size_t) p].publishPoints ({ { 0, 0.25f, 120.0f },
                                                         { 48000 + p, 0.75f, 120.0f } });
    set (src.automationMode, (int) AutomationMode::Read);
    session.recomputeRtCounters();

    const auto sourceSaved = savedTrack (session, kSource);
    const auto destSaved = savedTrack (session, kDest);
    const int destInsertMode = dstStrip.insertMode.load();
    {
        std::vector<std::string> same, different;
        compareLeaves (sourceSaved, destSaved, "", same, different);
        same.erase (std::remove (same.begin(), same.end(), "/frozen"), same.end());
        if (! ctx.expect (same.empty(), "the source still matches the destination on "
                                            + joined (same) + "; set it above"))
            return ctx.verdict();
    }

    // A pass keeps its ride on the side until it closes, so a clone taken during
    // one would miss the source's ride or have the destination's dropped.
    const auto expectRefused = [&] (const std::string& when)
    {
        ctx.expect (CloneTrackAction::refusalFor (session, engine, kSource, kDest)
                        == CloneTrackAction::Refusal::Playing,
                    when + " did not report playback as the reason");
        undo.clearUndoHistory();
        undo.beginNewTransaction();
        ctx.expect (! undo.perform (new CloneTrackAction (session, engine, kSource, kDest)),
                    "a clone ran " + when);
        ctx.expect (savedTrack (session, kDest) == destSaved, "a clone refused " + when
                                                              + " still changed the destination");
        ctx.expect (dstStrip.insertMode.load() == destInsertMode,
                    "a clone refused " + when + " still changed the destination's insert mode");
    };
    for (auto* passTrack : { &src, &dstTrack })
    {
        auto& lane = passTrack->automationLanes[(size_t) AutomationParam::Pan];
        const auto laneWas = lane.pointsConst();
        AutomationPassRecorder pass (AutomationParam::Pan);
        pass.record (lane, 1000, 0.5f, 120.0f, 0, 0);
        expectRefused (passTrack == &src ? "during a pass on the source" : "during a pass on the destination");
        pass.finish (lane);
        lane.publishPoints (laneWas);
    }
    auto& transport = engine.getTransport();
    transport.setState (Transport::State::Playing);
    expectRefused ("while playing");
    transport.setState (Transport::State::Stopped);
    transport.setPlayhead (0);

    undo.clearUndoHistory();
    undo.beginNewTransaction();
    if (! ctx.expect (CloneTrackAction::refusalFor (session, engine, kSource, kDest)
                          == CloneTrackAction::Refusal::None
                      && undo.perform (new CloneTrackAction (session, engine, kSource, kDest)),
                      "the clone action refused to run"))
        return ctx.verdict();

    const auto expectCopied = [&] (const std::string& when)
    {
        const auto cloneSaved = savedTrack (session, kDest);
        std::vector<std::string> same, different;
        compareLeaves (sourceSaved, cloneSaved, "", same, different);
        for (const auto* renamed : { "/name", "/takes[0]/id", "/regions[0]/take_id" })
            different.erase (std::remove (different.begin(), different.end(), renamed), different.end());
        ctx.expect (different.empty(), when + " left " + joined (different)
                                           + " on the destination unlike the source");
        ctx.expect (dstTrack.takes.size() == 1 && dstTrack.regions.size() == 1
                        && dstTrack.takes[0].id != 0 && dstTrack.takes[0].id != src.takes[0].id
                        && dstTrack.regions[0].takeId == dstTrack.takes[0].id,
                    when + " did not give the clone's take its own id, named by its region");
        ctx.expect (dstTrack.name == "Source (copy)", when + " did not tag the clone's name");
        ctx.expect (dstStrip.insertMode.load() == ChannelStrip::kInsertHardware,
                    when + " did not carry the source's insert mode");
    };
    expectCopied ("the clone");
    ctx.expect (savedTrack (session, kSource) == sourceSaved, "the clone changed the source");
    dstTrack.automationLanes[0].publishPoints ({});
    ctx.expect (src.automationLanes[0].pointsConst().size() == 2,
                "clearing the clone's lane cleared the source's too");

    ctx.expect (undo.undo(), "undo refused");
    {
        std::vector<std::string> same, different;
        compareLeaves (destSaved, savedTrack (session, kDest), "", same, different);
        ctx.expect (different.empty(), "undo did not put back the destination's " + joined (different));
        ctx.expect (dstStrip.insertMode.load() == destInsertMode,
                    "undo did not put back the destination's insert mode");
    }

    ctx.expect (undo.redo(), "redo refused");
    expectCopied ("redo");
    ctx.expect (undo.undo(), "the closing undo refused");

    for (auto* frozen : { &src, &dstTrack })
    {
        frozen->frozen.store (true);
        CloneTrackAction refused (session, engine, kSource, kDest);
        ctx.expect (CloneTrackAction::refusalFor (session, engine, kSource, kDest)
                        == CloneTrackAction::Refusal::Frozen,
                    "a frozen track was not reported as the reason");
        ctx.expect (! refused.perform(), "a clone ran with a frozen track on one side");
        frozen->frozen.store (false);
    }
    ctx.expect (savedTrack (session, kDest) == destSaved, "a refused clone changed the destination");

    auto& keyStrip = session.track (kKeyTrack).strip;
    ctx.keep (keyStrip.compKeySource);
    if (! ctx.expect (session.setTrackKeySource (kKeyTrack, kDest),
                      "could not set up a route through the destination"))
        return ctx.verdict();

    for (const int key : { kDest, kKeyTrack })
    {
        if (! ctx.expect (session.setTrackKeySource (kSource, key)
                              && ! session.canKeyTrackFrom (kDest, key),
                          "could not set a source key that the destination cannot use"))
            return ctx.verdict();
        undo.beginNewTransaction();
        if (! ctx.expect (undo.perform (new CloneTrackAction (session, engine, kSource, kDest)),
                          "the clone refused a source with a destination-dependent key"))
            return ctx.verdict();
        ctx.expect (dstTrack.strip.compKeySource.load() == ChannelStripParams::kNoKeySource
                        && dstTrack.strip.compKeyListen.load(),
                    "the clone did not fall back to its own key and keep SC Listen");
        ctx.expect (undo.undo() && savedTrack (session, kDest) == destSaved,
                    "undo did not restore the destination after falling back to its own key");
        ctx.expect (st.compKeySource.load() == key && keyStrip.compKeySource.load() == kDest,
                    "cloning and undo changed a key outside the destination");
    }
    return ctx.verdict();
}

const ScenarioRegistrar savedFields { Scenario {
    "session.clone_track_carries_every_saved_field",
    { "session", "clone" },
    Needs::Engine,
    {},
    [] (ScenarioContext& ctx) -> std::optional<ScenarioResult> { return runCloneSavedFields (ctx); }
} };

const ScenarioRegistrar eqDials { Scenario {
    "session.clone_track_keeps_converted_eq_dials",
    { "session", "clone", "eq" },
    Needs::Engine,
    {},
    [] (ScenarioContext& ctx) -> std::optional<ScenarioResult> { return runCloneEqDials (ctx); }
} };

const ScenarioRegistrar registrar { Scenario {
    "session.clone_track_keeps_native_state",
    { "session", "clone", "plugin", "state" },
    Needs::Engine,
    {},
    [] (ScenarioContext& ctx) -> std::optional<ScenarioResult>
    {
       #if DUSKSTUDIO_HAS_NATIVE_CLAP || DUSKSTUDIO_HAS_NATIVE_LV2 || DUSKSTUDIO_HAS_NATIVE_VST3
        return runClone (ctx);
       #else
        (void) ctx;
        return ScenarioResult::skip ("built without any native plugin host");
       #endif
    }
} };
} // namespace
} // namespace duskstudio::scenario
