#include "../Scenario.h"
#include "../ScenarioContext.h"
#include "../../AudioEngine.h"
#include "../../../dsp/AuxLaneStrip.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../foundation/Fs.h"
#include "../../../session/SavedLv2States.h"
#include "../../../session/Session.h"
#include "../../../session/SessionBackups.h"
#include "../../../session/SessionSerializer.h"

#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <utility>

namespace duskstudio::scenario
{
namespace
{
#if DUSKSTUDIO_HAS_NATIVE_LV2
namespace fs = std::filesystem;
constexpr int kTrackIndex = 0;

using PluginSlots = std::array<std::pair<lv2::NativeLv2Slot*, std::string>, 2>;

PluginSlots slotsOf (AudioEngine& engine)
{
    return { { { &engine.getChannelStrip (kTrackIndex).getNativeLv2Slot(), "on the track" },
               { &engine.getAuxLaneStrip (0).getNativeLv2Slot (0), "in the aux lane" } } };
}

// One LV2 plug-in on a track and in an aux lane, saved and opened as the window
// does it.
class SavedPlugins
{
public:
    explicit SavedPlugins (ScenarioContext& context) : ctx (context) {}

    bool load (const fs::path& fixture, const char* plugin)
    {
        std::string error;
        ctx.cleanup ([&engine = ctx.engine()]
        {
            for (const auto& entry : slotsOf (engine)) entry.first->unload();
        });
        for (const auto& [slot, where] : slots())
            if (! ctx.expect (slot->load (fixture, ScenarioContext::kSampleRate, ScenarioContext::kBlockSize,
                                          error, plugin), "could not load the plug-in " + where + ": " + error))
                return false;
        return true;
    }

    void setGain (double gain)
    {
        for (const auto& [slot, where] : slots())
            if (const auto* param = gainOf (*slot); ctx.expect (param != nullptr, "no Gain to set " + where))
                slot->setParamValue (param->id, gain);
    }

    // What a save does up to the writing of session.json, where it can fail.
    void captureState()
    {
        ctx.expect (ctx.engine().publishPluginStateForSave (true), "the plug-ins' state could not be captured");
    }

    // Returns the backup the save leaves.
    fs::path save()
    {
        captureState();
        const auto file = sessionFile();
        ctx.expect (SessionSerializer::save (ctx.session(), file), "the session could not be saved");
        sessionbackups::keepSaved (ctx.sessionDir(), std::chrono::system_clock::now(),
                                   dusk::fs::loadFileAsString (file));
        savedlv2states::dropUnnamed (ctx.sessionDir());
        return sessionbackups::newest (ctx.sessionDir()).value_or (fs::path {});
    }

    fs::path saveWith (double gain)
    {
        setGain (gain);
        return save();
    }

    // The window saves an opened backup as session.json at once.
    void open (const fs::path& file)
    {
        ctx.expect (SessionSerializer::load (ctx.session(), file), "could not open " + file.u8string());
        ctx.engine().consumePluginStateAfterLoad();
        if (file != sessionFile()) save();
    }

    void expectRestored (const std::string& what, double gain, bool withItsFiles)
    {
        for (const auto& failure : ctx.engine().getLastPluginLoadFailures())
            ctx.expect (false, what + ": " + failure.location + " reports " + failure.reason);
        expectGain (what, gain);
        if (withItsFiles) expectAudio (what, true);
    }

    void expectGain (const std::string& what, double gain)
    {
        for (const auto& [slot, where] : slots())
        {
            double now = -1.0;
            const auto* param = gainOf (*slot);
            if (ctx.expect (param != nullptr && slot->getParamValue (param->id, now),
                            what + ": the plug-in " + where + " is offline"))
                ctx.expect (std::abs (now - gain) < 1.0e-6, what + ": Gain " + where + " is " + std::to_string (now)
                                                            + ", not " + std::to_string (gain));
        }
    }

    // The file-state plug-in passes audio only while it has read its file back.
    void expectAudio (const std::string& what, bool passes)
    {
        for (const auto& [slot, where] : slots())
        {
            std::array<float, ScenarioContext::kBlockSize> left {}, right {};
            left.fill (0.25f);
            right.fill (-0.5f);
            slot->processStereo (left.data(), right.data(), left.data(), right.data(), ScenarioContext::kBlockSize);
            const bool passed = left.front() > 0.2f && right.front() < -0.4f;
            ctx.expect (passed == passes, what + ": the plug-in " + where
                                          + (passes ? " did not find its file" : " plays a file that is gone"));
        }
    }

    // The state the session holds for each, the track's first.
    std::pair<std::string, std::string> held() const
    {
        return { ctx.session().track (kTrackIndex).nativeLv2StateBase64,
                 ctx.session().auxLane (0).nativeLv2StateBase64[0] };
    }

    fs::path sessionFile() const { return ctx.sessionDir() / "session.json"; }
    fs::path stateFolder() const { return ctx.sessionDir() / "state"; }

    int keptGenerations() const
    {
        int kept = 0;
        std::error_code error;
        for (fs::recursive_directory_iterator it (stateFolder(), error), end; ! error && it != end; it.increment (error))
            if (it->path().filename().u8string().rfind ("kept-", 0) == 0) ++kept;
        return kept;
    }

private:
    PluginSlots slots() { return slotsOf (ctx.engine()); }

    static const lv2::Lv2Instance::ParamInfo* gainOf (const lv2::NativeLv2Slot& slot)
    {
        for (int i = 0; i < slot.paramCount(); ++i)
            if (const auto* param = slot.paramInfo (i); param != nullptr && param->name == "Gain") return param;
        return nullptr;
    }

    ScenarioContext& ctx;
};

ScenarioResult runEarlierSaves (ScenarioContext& ctx, const char* fixture, const char* plugin, bool keepsFiles)
{
    SavedPlugins plugins (ctx);
    if (! plugins.load (*ctx.fixture (fixture), plugin)) return ctx.verdict();

    const auto oldest = plugins.saveWith (0.25);
    const auto older = plugins.saveWith (0.50);
    const auto newest = plugins.saveWith (0.75);
    ctx.expect (oldest != older && older != newest, "the three saves left no backup each");
    ctx.expect ((plugins.keptGenerations() > 0) == keepsFiles,
                "a state older than the last two saves is kept for its files, and only for those");

    plugins.open (newest);
    plugins.expectRestored ("the newest backup", 0.75, keepsFiles);
    plugins.open (older);
    plugins.expectRestored ("the backup before it", 0.50, keepsFiles);
    plugins.open (oldest);
    plugins.expectRestored ("the backup before that", 0.25, keepsFiles);

    plugins.open (older);
    plugins.save();
    plugins.open (newest);
    plugins.expectRestored ("the save left for an older one", 0.75, keepsFiles);

    // Two saves that get as far as the plug-ins' state and then cannot write
    // session.json leave the last good one to open as it was.
    plugins.setGain (0.10);
    plugins.captureState();
    plugins.setGain (0.20);
    plugins.captureState();
    plugins.open (plugins.sessionFile());
    plugins.expectRestored ("session.json after two failed saves", 0.75, keepsFiles);

    std::error_code error;
    fs::remove_all (plugins.stateFolder(), error);
    plugins.open (oldest);
    if (! keepsFiles)
    {
        plugins.expectRestored ("a backup without the state folder", 0.25, false);
        return ctx.verdict();
    }

    const auto expectNamed = [&ctx, &plugins] (const std::string& what)
    {
        const auto& failures = ctx.engine().getLastPluginLoadFailures();
        ctx.expect (failures.size() == 2, what + " reported " + std::to_string (failures.size())
                                          + " plug-ins without their file, not 2");
        for (const auto& failure : failures)
            ctx.expect (failure.loaded && failure.reason == "payload.txt not found",
                        what + ": " + failure.location + " reports " + failure.reason);
        plugins.expectGain (what, 0.25);
        plugins.expectAudio (what, false);
    };
    expectNamed ("a backup whose files are gone");
    plugins.open (plugins.sessionFile());
    expectNamed ("the session saved from it");
    return ctx.verdict();
}

// Every file below a folder by its path there, with a link's target or a file's bytes.
std::map<std::string, std::string> contentsOf (const fs::path& folder)
{
    std::map<std::string, std::string> contents;
    std::error_code error;
    for (fs::recursive_directory_iterator it (folder, error), end; ! error && it != end; it.increment (error))
        contents[it->path().lexically_relative (folder).generic_u8string()]
            = it->is_symlink (error) ? fs::read_symlink (it->path(), error).u8string()
            : it->is_directory (error) ? std::string() : dusk::fs::loadFileAsString (it->path());
    return contents;
}

// Hands the session's file and state folder to a second one and leaves a link to
// that folder in its place.
bool moveStateToAnotherSession (ScenarioContext& ctx, const SavedPlugins& plugins, const fs::path& other)
{
    std::error_code error;
    fs::create_directories (other, error);
    if (! error) fs::rename (plugins.stateFolder(), other / "state", error);
    if (! error) fs::copy_file (plugins.sessionFile(), other / "session.json", error);
    if (! error) fs::create_directory_symlink (other / "state", plugins.stateFolder(), error);
    return ctx.expect (! error, "could not lay out the two sessions: " + error.message());
}

// A link can make one session's state folder another's. The save asks, as for any
// state it cannot capture, and changes nothing there: not when ".." behind a second
// link leads to that folder, nor when a backup is all the other session has left. A
// folder that no session holds is the session's own, wherever the link leads.
ScenarioResult runStateFolderOfAnotherSession (ScenarioContext& ctx)
{
    SavedPlugins plugins (ctx);
    if (! plugins.load (*ctx.fixture ("file_state.lv2"), "urn:duskstudio:test:file-state")) return ctx.verdict();
    plugins.saveWith (0.25);

    const auto other = ctx.tempDir() / "another session";
    if (! moveStateToAnotherSession (ctx, plugins, other)) return ctx.verdict();

    std::error_code error;
    auto& engine = ctx.engine();
    const auto theirs = contentsOf (other / "state");
    ctx.expect (! theirs.empty(), "the other session holds no state");
    const auto lastSaved = plugins.held();
    const auto savedBaseline = engine.pluginStateBaseline();
    plugins.setGain (0.50);

    AudioEngine::PreparedPluginState refused, kept;
    std::string why;
    ctx.expect (! engine.preparePluginStateForSave (refused, why, nullptr, ctx.sessionDir()), "the save did not ask");
    ctx.note (why);
    ctx.expect (why.rfind ("Track 1 - ", 0) == 0 && why.find ("\nAux 1 slot 1 - ") != std::string::npos
                    && why.find (fs::weakly_canonical (other, error).u8string()) != std::string::npos,
                "the plug-ins or the other session are not named: " + why);

    ctx.expect (engine.preparePluginStateForSave (kept, why, &refused, ctx.sessionDir()) && why.empty(),
                "Save anyway asked again: " + why);
    ctx.expect (engine.publishPluginStateForSave (true, &kept), "Save anyway did not save");
    ctx.expect (contentsOf (other / "state") == theirs, "the save changed the other session's files");
    ctx.expect (plugins.held() == lastSaved, "Save anyway did not keep the last saved state");
    auto baseline = engine.pluginStateBaseline();
    baseline.keepUncapturedFrom (savedBaseline);
    ctx.expect (engine.pluginStateChangedSince (baseline), "the changes count as saved");
    ctx.expect (engine.preparePluginStateForSave (kept, why), "a save into a new folder asked: " + why);

    const auto expectAsked = [&] (const std::string& when)
    {
        ctx.expect (! error, "could not lay out " + when + ": " + error.message());
        ctx.expect (! engine.preparePluginStateForSave (refused, why, nullptr, ctx.sessionDir()), "the save did not ask " + when);
        ctx.expect (contentsOf (other / "state") == theirs, "the save changed the other session's files " + when);
    };
    const auto shelf = ctx.tempDir() / "shelf";
    const auto backup = other / "backups" / "20261224-120000Z_session.json";
    fs::remove (plugins.stateFolder(), error);
    fs::create_directories (shelf, error);
    if (! error) fs::create_directory_symlink (other / "state", shelf / "theirs", error);
    if (! error) fs::create_directory_symlink (shelf / "theirs" / ".." / "state", plugins.stateFolder(), error);
    expectAsked ("behind a second link");
    fs::create_directories (backup.parent_path(), error);
    if (! error) fs::rename (other / "session.json", backup, error);
    expectAsked ("with a backup alone in the other session");

    fs::remove (backup, error);
    plugins.save();
    ctx.expect (contentsOf (other / "state") != theirs, "a folder no session holds was not saved into");
    plugins.open (plugins.sessionFile());
    plugins.expectRestored ("the session saved through the link", 0.50, true);
    return ctx.verdict();
}

// A state that cannot be written is one the save does not have. The save names that
// plug-in alone and asks. Save anyway keeps its last saved state and takes the other
// one fresh, and the change stays unsaved for the next save to take.
ScenarioResult runStateThatCannotBeWritten (ScenarioContext& ctx)
{
    SavedPlugins plugins (ctx);
    if (! plugins.load (*ctx.fixture ("file_state.lv2"), "urn:duskstudio:test:file-state")) return ctx.verdict();
    plugins.saveWith (0.25);

    auto& engine = ctx.engine();
    const auto lastSaved = plugins.held();
    const auto savedBaseline = engine.pluginStateBaseline();
    plugins.setGain (0.50);
    // A file where the track's slot keeps the plug-in's files.
    const auto store = plugins.stateFolder() / "lv2" / "track01" / "copy";
    const auto shelf = ctx.tempDir() / "shelf";
    std::error_code error;
    fs::rename (store, shelf, error);
    if (! ctx.expect (! error && dusk::fs::writeStringToFile (store, "in the way"), "could not block the track's files"))
        return ctx.verdict();

    AudioEngine::PreparedPluginState refused, kept;
    std::string why;
    ctx.expect (engine.preparePluginStateForSave (refused, why, nullptr, ctx.sessionDir()),
                "the save asked before it had read anything: " + why);
    ctx.expect (! engine.publishPluginStateForSave (true, &refused, &why), "the save did not ask");
    ctx.note (why);
    ctx.expect (why.rfind ("Track 1 - ", 0) == 0 && why.find ('\n') == std::string::npos
                    && why.find (": its state, or a file it uses, could not be saved") != std::string::npos,
                "the track's plug-in is not named alone: " + why);
    ctx.expect (plugins.held().first == lastSaved.first, "the refused save changed the track's last saved state");

    ctx.expect (engine.preparePluginStateForSave (kept, why, &refused, ctx.sessionDir()) && why.empty()
                    && engine.publishPluginStateForSave (true, &kept, &why) && why.empty(),
                "Save anyway asked again: " + why);
    const auto held = plugins.held();
    ctx.expect (held.first == lastSaved.first, "Save anyway did not keep the track's last saved state");
    ctx.expect (held.second != lastSaved.second, "Save anyway did not take the aux lane's state fresh");
    auto baseline = engine.pluginStateBaseline();
    baseline.keepUncapturedFrom (savedBaseline);
    ctx.expect (engine.pluginStateChangedSince (baseline), "the change on the track counts as saved");

    fs::remove (store, error);
    if (! error) fs::rename (shelf, store, error);
    if (! ctx.expect (! error, "could not put the track's files back: " + error.message())) return ctx.verdict();
    plugins.save();
    plugins.open (plugins.sessionFile());
    plugins.expectRestored ("the save after it", 0.50, true);
    return ctx.verdict();
}

// Opened through such a link, a session gets its plug-ins' settings and files, here
// from the save before the other session's last, and changes nothing there: not
// the save the other one is in the middle of, and not when the restore has to
// wait for the audio device.
ScenarioResult runOpenThroughAnotherSessionsFolder (ScenarioContext& ctx)
{
    SavedPlugins plugins (ctx);
    if (! plugins.load (*ctx.fixture ("file_state.lv2"), "urn:duskstudio:test:file-state")) return ctx.verdict();
    plugins.saveWith (0.25);
    const auto ours = dusk::fs::loadFileAsString (plugins.sessionFile());
    plugins.saveWith (0.50);

    const auto other = ctx.tempDir() / "another session";
    if (! moveStateToAnotherSession (ctx, plugins, other)
        || ! ctx.expect (dusk::fs::writeStringToFile (plugins.sessionFile(), ours), "could not write session.json"))
        return ctx.verdict();
    for (const auto* slot : { "track01", "aux1_slot1" })
    {
        const auto next = other / "state" / "lv2" / slot / "next";
        std::error_code error;
        fs::create_directories (next, error);
        ctx.expect (dusk::fs::writeStringToFile (next / "recording.txt", "being saved"),
                    std::string ("could not lay out a save in progress for ") + slot);
    }
    const auto theirs = contentsOf (other / "state");

    auto& engine = ctx.engine();
    auto& track = engine.getChannelStrip (kTrackIndex);
    auto& aux = engine.getAuxLaneStrip (0);
    const auto expectOpened = [&] (const std::string& what)
    {
        plugins.expectRestored (what, 0.25, true);
        ctx.expect (contentsOf (other / "state") == theirs, what + " changed the other session's files");
    };
    plugins.open (plugins.sessionFile());
    expectOpened ("the session opened through the link");

    ctx.cleanup ([&engine, &track, &aux]
    {
        if (! track.isPrepared() || ! aux.isPrepared())
            engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    });
    track.unloadNativeLv2();
    aux.unloadNativeLv2 (0);
    track.resetPreparationForScenario();
    aux.resetPreparationForScenario();
    plugins.open (plugins.sessionFile());
    ctx.expect (track.hasPendingNativeLv2Restore() && aux.hasPendingNativeLv2Restore (0),
                "the plug-ins were not left for the first prepare");
    engine.prepareForSelfTest (ScenarioContext::kSampleRate, ScenarioContext::kBlockSize);
    expectOpened ("the restore left for the first prepare");

    // A known slot can still be opened through its link when the folder that
    // lists the slots cannot be read. Its next/ belongs to the other session.
    const auto slots = other / "state" / "lv2";
    const auto drums = other / "drums";
    std::error_code error;
    const auto permissions = fs::status (slots, error).permissions();
    if (! error) fs::rename (slots / "track01", drums, error);
    if (! error) fs::create_directory_symlink (drums, slots / "track01", error);
    if (! error) fs::permissions (slots, fs::perms::owner_exec, error);
    if (! ctx.expect (! error, "could not restrict the slot listing: " + error.message())) return ctx.verdict();
    const auto before = contentsOf (drums);
    plugins.open (plugins.sessionFile());
    plugins.expectRestored ("the session opened without listing the slots", 0.25, true);
    AudioEngine::PreparedPluginState refused;
    std::string why;
    ctx.expect (! engine.preparePluginStateForSave (refused, why, nullptr, ctx.sessionDir())
                    && why.rfind ("Track 1 - ", 0) == 0,
                "the save did not ask about the track's slot: " + why);
    fs::permissions (slots, permissions, error);
    ctx.expect (! error && before.count ("next/recording.txt") == 1 && contentsOf (drums) == before,
                "the other session's linked slot changed");

    // Save As captures into a folder of the session's own.
    const auto own = ctx.tempDir() / "own";
    why.clear();
    ctx.expect (engine.publishPluginStateForSave (true, nullptr, &why, own), "a save into a new folder failed: " + why);
    const auto root = fs::weakly_canonical (own, error);
    for (const auto* slot : { "track01", "aux1_slot1" })
    {
        const auto payload = fs::weakly_canonical (own / "state" / "lv2" / slot / "cur" / "payload.txt", error);
        ctx.expect (dusk::fs::loadFileAsString (payload) == "dusk-lv2-file-state-v1"
                        && payload.u8string().rfind (root.u8string(), 0) == 0,
                    std::string (slot) + " keeps its file outside the new folder: " + payload.u8string());
    }
    return ctx.verdict();
}
#endif

std::optional<ScenarioResult> stateFolderOfAnotherSession (ScenarioContext& ctx)
{
   #if DUSKSTUDIO_HAS_NATIVE_LV2
    return runStateFolderOfAnotherSession (ctx);
   #else
    (void) ctx;
    return ScenarioResult::skip ("built without the native LV2 host");
   #endif
}

std::optional<ScenarioResult> stateThatCannotBeWritten (ScenarioContext& ctx)
{
   #if DUSKSTUDIO_HAS_NATIVE_LV2
    return runStateThatCannotBeWritten (ctx);
   #else
    (void) ctx;
    return ScenarioResult::skip ("built without the native LV2 host");
   #endif
}

std::optional<ScenarioResult> openThroughAnotherSessionsFolder (ScenarioContext& ctx)
{
   #if DUSKSTUDIO_HAS_NATIVE_LV2
    return runOpenThroughAnotherSessionsFolder (ctx);
   #else
    (void) ctx;
    return ScenarioResult::skip ("built without the native LV2 host");
   #endif
}

std::optional<ScenarioResult> earlierSaves (ScenarioContext& ctx, const char* fixture, const char* plugin,
                                            bool keepsFiles)
{
   #if DUSKSTUDIO_HAS_NATIVE_LV2
    return runEarlierSaves (ctx, fixture, plugin, keepsFiles);
   #else
    (void) ctx; (void) fixture; (void) plugin; (void) keepsFiles;
    return ScenarioResult::skip ("built without the native LV2 host");
   #endif
}

const ScenarioRegistrar settingsRegistrar { Scenario {
    "lv2.earlier_saves_open_with_their_settings",
    { "lv2", "state", "session", "backups" },
    Needs::Engine,
    { "state_probe.lv2" },
    [] (ScenarioContext& ctx)
    { return earlierSaves (ctx, "state_probe.lv2", "urn:duskstudio:test:state-probe", false); }
} };

const ScenarioRegistrar filesRegistrar { Scenario {
    "lv2.earlier_saves_open_with_their_files",
    { "lv2", "state", "session", "backups" },
    Needs::Engine,
    { "file_state.lv2" },
    [] (ScenarioContext& ctx)
    { return earlierSaves (ctx, "file_state.lv2", "urn:duskstudio:test:file-state", true); }
} };

const ScenarioRegistrar otherSessionRegistrar { Scenario {
    "lv2.save_asks_before_another_sessions_folder",
    { "lv2", "state", "session" },
    Needs::Engine,
    { "file_state.lv2" },
    [] (ScenarioContext& ctx) { return stateFolderOfAnotherSession (ctx); }
} };

const ScenarioRegistrar cannotBeWrittenRegistrar { Scenario {
    "lv2.save_asks_about_a_state_it_cannot_write",
    { "lv2", "state", "session" },
    Needs::Engine,
    { "file_state.lv2" },
    [] (ScenarioContext& ctx) { return stateThatCannotBeWritten (ctx); }
} };

const ScenarioRegistrar openRegistrar { Scenario {
    "lv2.open_leaves_another_sessions_folder_alone",
    { "lv2", "state", "session" },
    Needs::Engine,
    { "file_state.lv2" },
    [] (ScenarioContext& ctx) { return openThroughAnotherSessionsFolder (ctx); }
} };
} // namespace
} // namespace duskstudio::scenario
