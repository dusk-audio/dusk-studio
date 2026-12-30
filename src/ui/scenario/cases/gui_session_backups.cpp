#include "../GuiScenarioSupport.h"
#include "../../LocalTimeText.h"
#include "../../SessionOpenAlerts.h"
#include "../../../dsp/AuxLaneStrip.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../session/SessionBackups.h"
#include "../../../session/SessionSerializer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
namespace fs = std::filesystem;

std::vector<std::string> backupsIn (const fs::path& sessionDir)
{
    std::vector<std::string> names;
    std::error_code error;
    for (fs::directory_iterator it (sessionDir / "backups", error), end; ! error && it != end; it.increment (error))
        names.push_back (it->path().filename().u8string());
    std::sort (names.begin(), names.end());
    return names;
}

bool writeText (const fs::path& file, const std::string& text)
{
    std::error_code error;
    fs::create_directories (file.parent_path(), error);
    std::ofstream out (file, std::ios::binary);
    out << text;
    return static_cast<bool> (out);
}

bool absent (const fs::path& path)
{
    std::error_code error;
    return fs::symlink_status (path, error).type() == fs::file_type::not_found;
}

// A session of the folder with track 1's fader at faderDb, saved to target.
bool saveFixture (const fs::path& sessionDir, const fs::path& target, float faderDb,
                  const std::optional<AudioRegion>& region = {})
{
    auto fixture = std::make_unique<Session>();
    applySessionDirectory (*fixture, sessionDir);
    fixture->track (0).strip.faderDb.store (faderDb);
    if (region) fixture->track (1).regions = { *region };
    std::error_code error;
    fs::create_directories (target.parent_path(), error);
    return SessionSerializer::save (*fixture, target);
}

bool faderIs (const fs::path& sessionJson, float faderDb)
{
    return std::abs (savedFaderOf (sessionJson) - faderDb) < 1.0e-4f;
}

std::string savedTimeOf (const fs::path& backup)
{
    const auto savedAt = sessionbackups::savedAtOf (backup);
    return savedAt ? localMinuteText (std::chrono::system_clock::to_time_t (*savedAt)) : std::string();
}

bool anyBackupHolds (const fs::path& sessionDir, const std::string& bytes)
{
    for (const auto& name : backupsIn (sessionDir))
        if (fileBytes (sessionDir / "backups" / name) == bytes) return true;
    return false;
}

std::string alertText (const char* title, const std::string& message)
{
    return std::string (title) + "\n" + message;
}

// Every case here opens what it made, so it registers the same way back.
std::optional<ScenarioResult> beginBackupCase (GuiHost& host, ScenarioContext& ctx)
{
    auto& session = ctx.session();
    if (! ctx.engine().getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and no modal");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save the initial session");
    ctx.cleanup ([&host, &session, originalDir, restore]
    {
        host.closeStartupDialog();
        drainModals (host);
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
    });
    reopenSavedSession (host, restore);
    return std::nullopt;
}

// Each Save keeps a copy of what it wrote in backups/, and the session.json it
// replaces when no backup holds it. An autosave keeps none. Save As takes
// backups/ along.
std::optional<ScenarioResult> runSavesKeepSessionBackups (GuiHost& host, ScenarioContext& ctx)
{
    if (auto early = beginBackupCase (host, ctx)) return early;
    auto& session = ctx.session();
    const auto folder = ctx.tempDir() / "Backed up";
    const auto sessionJson = folder / "session.json";
    if (! saveFixture (folder, sessionJson, -6.0f)) return ScenarioResult::fail ("could not write the session");
    const auto opened = fileBytes (sessionJson);
    reopenSavedSession (host, sessionJson);
    if (currentSessionDirectory (session) != folder) return ScenarioResult::fail ("could not open the session");
    if (! ctx.expect (backupsIn (folder).empty(), "opening the session wrote a backup")) return ctx.verdict();

    auto& fader = session.track (0).strip.faderDb;
    const auto kept = std::make_shared<std::vector<std::string>>();
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 100, [&fader] { fader.store (-3.0f); } });
    pushFileMenuSteps (host, ctx, *steps, "Save");
    steps->push_back ({ 500, [&host, &ctx, folder, sessionJson, opened, kept]
    {
        ctx.expect (host.statusMessage() == "Saved: Backed up", "Save reported '" + host.statusMessage() + "'");
        *kept = backupsIn (folder);
        if (! ctx.expect (kept->size() == 2, "the first Save left " + std::to_string (kept->size())
                                                 + " backups, not the session.json it replaced and the one it wrote"))
            return;
        ctx.expect (fileBytes (folder / "backups" / kept->front()) == opened,
                    "the first backup is not the session.json the Save replaced");
        ctx.expect (fileBytes (folder / "backups" / kept->back()) == fileBytes (sessionJson),
                    "the newest backup is not the session.json the Save wrote");
    } });
    pushFileMenuSteps (host, ctx, *steps, "Save");
    steps->push_back ({ 500, [&ctx, &fader, folder, kept]
    {
        ctx.expect (backupsIn (folder) == *kept, "a Save with nothing changed kept another backup");
        fader.store (-1.0f);
    } });
    pushFileMenuSteps (host, ctx, *steps, "Save");
    steps->push_back ({ 500, [&host, &ctx, &fader, folder, sessionJson, kept]
    {
        const auto names = backupsIn (folder);
        if (! ctx.expect (names.size() == 3 && std::equal (kept->begin(), kept->end(), names.begin()),
                          "a Save after a change left " + std::to_string (names.size())
                              + " backups, not the two before it and one more"))
            return;
        ctx.expect (fileBytes (folder / "backups" / names.back()) == fileBytes (sessionJson),
                    "the newest backup is not the session.json the second Save wrote");
        ctx.expect (faderIs (folder / "backups" / names.back(), -1.0f), "the newest backup does not hold the change");
        *kept = names;
        fader.store (-2.0f);
        host.autosaveTick();
        ctx.expect (! absent (folder / "session.json.autosave"), "the autosave tick wrote no autosave");
        ctx.expect (backupsIn (folder) == names, "an autosave kept a backup");
    } });

    const auto copy = ctx.tempDir() / "Backed up copy";
    pushSaveAsSteps (host, ctx, *steps, copy);
    steps->push_back ({ 500, [&ctx, &session, folder, copy, kept]
    {
        ctx.expect (currentSessionDirectory (session) == copy,
                    "Save As left the session at '" + currentSessionDirectory (session).string() + "'");
        const auto copied = backupsIn (copy);
        if (! ctx.expect (copied.size() == kept->size() + 1 && std::equal (kept->begin(), kept->end(), copied.begin()),
                          "Save As left " + std::to_string (copied.size()) + " backups in the new folder, not the "
                              + std::to_string (kept->size()) + " it took along and the one it wrote"))
            return;
        for (const auto& name : *kept)
            ctx.expect (fileBytes (copy / "backups" / name) == fileBytes (folder / "backups" / name),
                        "Save As changed the backup " + name);
        ctx.expect (fileBytes (copy / "backups" / copied.back()) == fileBytes (copy / "session.json"),
                    "the new folder's newest backup is not its session.json");
        ctx.expect (backupsIn (folder) == *kept, "Save As changed the old folder's backups");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar savesKeepSessionBackups { Scenario {
    "gui.saves_keep_session_backups", { "gui", "session", "autosave" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runSavesKeepSessionBackups (host, ctx); }
} };

// A session.json that does not read raises an alert that offers the newest
// backup. Opening it saves it as session.json and keeps the damaged file in
// backups/; a backup that does not read either offers the next older one.
std::optional<ScenarioResult> runDamagedSessionOpensBackup (GuiHost& host, ScenarioContext& ctx)
{
    if (auto early = beginBackupCase (host, ctx)) return early;
    auto& session = ctx.session();
    const auto before = currentSessionDirectory (session);
    const auto folder = ctx.tempDir() / "Damaged";
    const auto sessionJson = folder / "session.json";
    const auto good = folder / "backups" / "20261101-090000Z_session.json";
    const auto broken = folder / "backups" / "20261102-090000Z_session.json";
    if (! saveFixture (folder, good, -9.0f) || ! writeText (broken, "{ also damaged")
        || ! writeText (sessionJson, "{ damaged"))
        return ScenarioResult::fail ("could not write the damaged session");
    std::error_code error;
    fs::create_directories (folder / "midi" / "tracks", error);

    openalert::WontOpen report;
    report.file = sessionJson.u8string();
    report.problem = openalert::Problem::Damaged;
    report.backup = true;
    report.backupTime = savedTimeOf (broken);
    report.keepsFile = true;
    report.midiFolder = (folder / "midi").u8string();
    ctx.expect (! host.openSession (sessionJson), "the damaged session.json reported a load");
    ctx.expect (currentSessionDirectory (session) == before, "the damaged session.json switched the session");
    ctx.expect (host.modalText() == alertText (openalert::kWontOpenTitle, openalert::wontOpenMessage (report)),
                "the alert read '" + host.modalText() + "'");
    ctx.expect (! host.clickModalButton (openalert::kOpenAutosave), "the alert offered an autosave there is not");

    // A session handed over just before the offer is chosen reaches its
    // switch after the alert has closed and before the offer loads, and is
    // refused there, so the offer never loads over it unasked.
    const auto meanwhile = ctx.tempDir() / "Handed over meanwhile";
    if (! saveFixture (meanwhile, meanwhile / "session.json", -3.0f))
        return ScenarioResult::fail ("could not write the session handed over meanwhile");
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 100, [&host, &ctx, meanwhile]
    {
        host.requestSessionSwitch (meanwhile);
        ctx.expect (host.clickModalButton (openalert::kOpenNewestBackup), "the alert did not offer the newest backup");
    } });
    steps->push_back ({ 0, [&host, &ctx, &session, before, broken, good, report]
    {
        ctx.expect (currentSessionDirectory (session) == before,
                    "a session handed over as the offer was chosen opened, at '"
                        + currentSessionDirectory (session).string() + "'");
        auto older = report;
        older.file = broken.u8string();
        older.backupTime = savedTimeOf (good);
        older.backupIsOlder = true;
        ctx.expect (host.modalText() == alertText (openalert::kWontOpenTitle, openalert::wontOpenMessage (older)),
                    "the damaged backup's alert read '" + host.modalText() + "'");
        ctx.expect (! host.clickModalButton (openalert::kOpenNewestBackup),
                    "the damaged backup's alert called the older backup the newest");
        ctx.expect (host.clickModalButton (openalert::kOpenOlderBackup), "the alert did not offer the older backup");
    },
    [&host, broken] { return host.modalText().find (broken.u8string()) != std::string::npos; },
    "opening the damaged backup raised no alert naming it" });
    steps->push_back ({ 0, [&host, &ctx, &session, folder, sessionJson, good, broken]
    {
        ctx.expect (currentSessionDirectory (session) == folder, "the older backup did not open in the session folder");
        ctx.expect (host.statusMessage() == "Saved: Damaged",
                    "opening the backup reported '" + host.statusMessage() + "' rather than saving it");
        ctx.expect (faderIs (sessionJson, -9.0f), "session.json does not hold the backup that opened");
        ctx.expect (anyBackupHolds (folder, "{ damaged"), "the session.json that would not open is not in backups/");
        ctx.expect (fileBytes (broken) == "{ also damaged" && faderIs (good, -9.0f), "opening a backup changed a backup");
        const auto names = backupsIn (folder);
        ctx.expect (! names.empty() && fileBytes (folder / "backups" / names.back()) == fileBytes (sessionJson),
                    "the newest backup is not the session.json the open saved");
        ctx.expect (absent (folder / "backups" / "session.json"), "the open saved a session.json into backups/");
    },
    [&host, &session, folder] { return host.modalStackEmpty() && currentSessionDirectory (session) == folder; },
    "the older backup did not open" });

    // Load saved session in the recovery prompt, on a damaged session.json,
    // raises the alert, which offers the autosave too.
    const auto autosave = folder / "session.json.autosave";
    steps->push_back ({ 100, [&host, &ctx, sessionJson, autosave]
    {
        if (! ctx.expect (writeText (sessionJson, "{ damaged again")
                              && saveFixture (sessionJson.parent_path(), autosave, -7.0f),
                          "could not damage the session again"))
            return;
        host.openSession (sessionJson);
        ctx.expect (host.modalText().rfind ("Recover from autosave?", 0) == 0,
                    "a damaged session.json with an autosave raised '" + host.modalText() + "', not the recovery prompt");
        ctx.expect (host.answerRecovery (GuiHost::Recovery::LoadSaved), "the recovery prompt did not take Load saved session");
    } });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.modalText().find ("\n    The autosave, from ") != std::string::npos,
                    "the alert did not offer the autosave: '" + host.modalText() + "'");
        ctx.expect (host.modalText().find ("\n    The newest backup, from ") != std::string::npos,
                    "the alert did not offer the newest backup: '" + host.modalText() + "'");
        ctx.expect (host.clickModalButton (openalert::kOpenAutosave), "the alert did not offer Open Autosave");
    },
    [&host] { return host.modalText().rfind (openalert::kWontOpenTitle, 0) == 0; },
    "Load saved session on a damaged session.json raised no alert" });
    steps->push_back ({ 0, [&ctx, folder, autosave]
    {
        ctx.expect (absent (autosave), "the autosave is still there once it was saved as session.json");
        ctx.expect (anyBackupHolds (folder, "{ damaged again"), "the session.json that would not open is not in backups/");
    },
    [&host, sessionJson] { return host.modalStackEmpty() && faderIs (sessionJson, -7.0f); },
    "Open Autosave did not save the autosave as session.json" });

    // Once a backup has failed, an autosave that fails after it offers neither
    // itself nor that backup again, only the next older one.
    const auto twice = ctx.tempDir() / "Damaged twice";
    const auto twiceAutosave = twice / "session.json.autosave";
    const auto twiceGood = twice / "backups" / "20261101-090000Z_session.json";
    const auto twiceBroken = twice / "backups" / "20261102-090000Z_session.json";
    steps->push_back ({ 100, [&host, &ctx, twice, twiceAutosave, twiceGood, twiceBroken]
    {
        if (! ctx.expect (saveFixture (twice, twiceGood, -11.0f) && writeText (twiceBroken, "{ broken backup")
                              && writeText (twiceAutosave, "{ broken autosave"),
                          "could not write the session that fails twice"))
            return;
        ctx.expect (! host.openSession (twice / "session.json"), "the session with no session.json reported a load");
        ctx.expect (host.modalText().find ("\n    The autosave") != std::string::npos,
                    "the alert did not offer the autosave: '" + host.modalText() + "'");
        ctx.expect (host.clickModalButton (openalert::kOpenNewestBackup), "the alert did not offer the newest backup");
    } });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.modalText().find ("\n    The autosave") != std::string::npos,
                    "the damaged backup's alert did not offer the autosave: '" + host.modalText() + "'");
        ctx.expect (host.clickModalButton (openalert::kOpenAutosave), "the damaged backup's alert did not offer Open Autosave");
    },
    [&host, twiceBroken] { return host.modalText().find (twiceBroken.u8string()) != std::string::npos; },
    "opening the damaged newest backup raised no alert naming it" });
    steps->push_back ({ 0, [&host, &ctx, twiceAutosave, twiceGood]
    {
        openalert::WontOpen failedAutosave;
        failedAutosave.file = twiceAutosave.u8string();
        failedAutosave.problem = openalert::Problem::Damaged;
        failedAutosave.backup = true;
        failedAutosave.backupTime = savedTimeOf (twiceGood);
        failedAutosave.backupIsOlder = true;
        failedAutosave.discardsAutosave = true;
        ctx.expect (host.modalText() == alertText (openalert::kWontOpenTitle, openalert::wontOpenMessage (failedAutosave)),
                    "the damaged autosave's alert read '" + host.modalText() + "'");
        ctx.expect (! host.clickModalButton (openalert::kOpenAutosave), "the damaged autosave's alert offered it again");
        ctx.expect (! host.clickModalButton (openalert::kOpenNewestBackup),
                    "the damaged autosave's alert offered the backup that had failed");
        ctx.expect (host.clickModalButton (openalert::kOpenOlderBackup),
                    "the damaged autosave's alert did not offer the older backup");
    },
    [&host, twiceAutosave] { return host.modalText().find (twiceAutosave.u8string()) != std::string::npos; },
    "opening the damaged autosave raised no alert naming it" });
    steps->push_back ({ 0, [&ctx, twice, twiceBroken]
    {
        ctx.expect (faderIs (twice / "session.json", -11.0f), "session.json does not hold the older backup");
        ctx.expect (fileBytes (twiceBroken) == "{ broken backup", "opening the older backup changed the damaged one");
    },
    [&host, &session, twice] { return host.modalStackEmpty() && currentSessionDirectory (session) == twice; },
    "the older backup did not open after the autosave failed" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar damagedSessionOpensBackup { Scenario {
    "gui.damaged_session_opens_backup", { "gui", "session" }, Needs::Engine | Needs::Gui,
    {}, {}, 20000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runDamagedSessionOpensBackup (host, ctx); }
} };

std::optional<ScenarioResult> runRecoveryChoicePreservesNewWork (GuiHost& host, ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    if (! engine.isAudioCallbackRegistered() || session.deviceCaptureChannels.load() <= 0)
        return ScenarioResult::skip ("requires a running audio device with an input to record from");
    if (auto early = beginBackupCase (host, ctx)) return early;
    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Recording);
    for (int index = 0; index < Session::kNumTracks; ++index)
    {
        const bool armed = session.track (index).recordArmed.load();
        ctx.cleanup ([&session, index, armed] { session.setTrackArmed (index, armed); });
        session.setTrackArmed (index, false);
    }
    ctx.cleanup ([&engine, &session]
    {
        session.pendingTransportAction.store ((int) PendingTransportAction::None, std::memory_order_release);
        engine.stop();
    });

    const auto original = ctx.tempDir() / "Original";
    const auto damaged = ctx.tempDir() / "Damaged";
    const auto newer = ctx.tempDir() / "Newer";
    const auto autosave = newer / "session.json.autosave";
    if (! saveFixture (original, original / "session.json", -6.0f)
        || ! writeText (damaged / "session.json", "{ broken")
        || ! saveFixture (damaged, damaged / "backups" / "20261101-090000Z_session.json", -9.0f)
        || ! saveFixture (newer, newer / "session.json", -8.0f)
        || ! saveFixture (newer, autosave, -7.0f))
        return ScenarioResult::fail ("could not write the recovery fixtures");
    reopenSavedSession (host, original / "session.json");
    transport.setPlayhead (0);
    session.track (0).inputSource.store (0);
    session.setTrackArmed (0, true);
    if (! session.track (0).recordArmed.load()) return ScenarioResult::fail ("track 1 would not arm");

    const auto savePrompt = [&host]
    { return host.modalText().find ("Save changes before opening another session?") != std::string::npos; };
    const auto recoverPrompt = [&host] { return host.modalText().rfind ("Recover from autosave?", 0) == 0; };
    const auto discard = [&host, &ctx]
    { ctx.expect (host.clickModalButton ("Don't Save"), "the save prompt did not offer Don't Save"); };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &session, damaged]
    {
        session.track (0).strip.faderDb.store (-3.0f);
        host.requestSessionSwitch (damaged);
    } });
    steps->push_back ({ 0, discard, savePrompt, "the first edit raised no save prompt" });
    steps->push_back ({ 0, [&session]
    {
        session.pendingTransportAction.store ((int) PendingTransportAction::Record, std::memory_order_release);
    }, [&host] { return host.modalText().rfind (openalert::kWontOpenTitle, 0) == 0; },
    "the damaged session raised no backup offer" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.clickModalButton (openalert::kOpenNewestBackup), "the backup could not be chosen");
    }, [&transport] { return transport.isRecording() && transport.getPlayhead() >= 4096; },
    "the control surface could not record under the backup offer" });
    steps->push_back ({ 0, [&host, &ctx, &transport, &session, original]
    {
        ctx.expect (transport.isStopped() && currentSessionDirectory (session) == original
                        && ! session.track (0).takes.empty(), "the outgoing take was not committed before asking");
        ctx.expect (host.clickModalButton ("Save"), "the take could not be saved");
    }, savePrompt, "opening the backup discarded a take recorded after Don't Save" });
    steps->push_back ({ 0, [&host, &ctx, original, newer]
    {
        auto saved = std::make_unique<Session>();
        applySessionDirectory (*saved, original);
        ctx.expect (SessionSerializer::load (*saved, original / "session.json")
                        && ! saved->track (0).takes.empty() && ! saved->track (0).regions.empty(),
                    "the saved session has no take or region");
        host.requestSessionSwitch (newer);
    }, [&host, &session, damaged] { return host.modalStackEmpty() && currentSessionDirectory (session) == damaged; },
    "Save did not continue opening the chosen backup" });
    steps->push_back ({ 0, [&host, &ctx, &session]
    {
        session.track (0).strip.faderDb.store (-2.0f);
        ctx.expect (host.answerRecovery (GuiHost::Recovery::LoadSaved), "the saved version could not be chosen");
    }, recoverPrompt, "the autosave was not offered" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.clickModalButton ("Cancel"), "the new edit could not be kept");
    }, savePrompt, "Load saved session discarded a new edit" });
    steps->push_back ({ 0, [&host, &ctx, &session, damaged, newer, autosave]
    {
        ctx.expect (currentSessionDirectory (session) == damaged && faderIs (autosave, -7.0f)
                        && std::abs (session.track (0).strip.faderDb.load() + 2.0f) < 1.0e-4f,
                    "Cancel lost the new edit or the offered autosave");
        host.requestSessionSwitch (newer);
    }, [&host] { return host.modalStackEmpty(); }, "Cancel left a prompt up" });
    steps->push_back ({ 0, discard, savePrompt, "the cancelled switch forgot the new edit" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.answerRecovery (GuiHost::Recovery::Recover), "the autosave could not be chosen");
    }, recoverPrompt, "the autosave was not offered again" });
    steps->push_back ({ 0, [&ctx, newer]
    { ctx.expect (faderIs (newer / "session.json", -7.0f), "the autosave was not recovered"); },
    [&host, &session, newer] { return host.modalStackEmpty() && currentSessionDirectory (session) == newer; },
    "the unchanged edit was not covered by Don't Save" });
    steps->push_back ({ 0, [&host, &ctx, newer, autosave]
    {
        ctx.expect (saveFixture (newer, autosave, -10.0f), "could not write a second recovery file");
        host.openSession (newer / "session.json");
    } });
    steps->push_back ({ 0, [&host, &ctx, &session, autosave]
    {
        session.track (0).strip.faderDb.store (-4.0f);
        host.autosaveTick();
        ctx.expect (faderIs (autosave, -10.0f), "an autosave overwrote the offered recovery file");
        ctx.expect (host.answerRecovery (GuiHost::Recovery::Recover), "could not choose the current folder's autosave");
    }, recoverPrompt, "the current folder's autosave was not offered" });
    steps->push_back ({ 0, [&host, &ctx, &session, autosave]
    {
        host.autosaveTick();
        ctx.expect (faderIs (autosave, -10.0f)
                        && std::abs (session.track (0).strip.faderDb.load() + 4.0f) < 1.0e-4f,
                    "a same-folder switch lost the edit or the chosen autosave");
    }, [&host] { return host.modalStackEmpty(); }, "same-folder recovery offered to overwrite the autosave" });
    auto alternate = ctx.tempDir() / "Alternate";
   #if defined (_WIN32)
    if (ctx.tempDir().native().size() < 220)
        alternate = ctx.tempDir() / std::string (229 - ctx.tempDir().native().size(), 'a');
   #endif
    pushSaveAsSteps (host, ctx, *steps, alternate);
    steps->push_back ({ 0, [&ctx, alternate, autosave]
    {
        ctx.expect (faderIs (alternate / "session.json", -4.0f) && faderIs (autosave, -10.0f),
                    "Save As did not keep the edits and the original recovery file separately");
    }, [&host, &session, alternate] { return host.modalStackEmpty() && currentSessionDirectory (session) == alternate; },
    "Save As after a same-folder recovery choice failed" });
    steps->push_back ({ 0, [&host, original] { reopenSavedSession (host, original / "session.json"); } });
    steps->push_back ({ 0, [&host, &ctx, original]
    {
        ctx.expect (writeText (original / "session.json", "{ broken"), "could not damage the current session");
        host.openSession (original / "session.json");
    }, [&host, &session, original] { return host.modalStackEmpty() && currentSessionDirectory (session) == original; },
    "could not reopen the original session" });
    steps->push_back ({ 0, [&host, &ctx, &session]
    {
        session.track (0).strip.faderDb.store (-8.0f);
        ctx.expect (host.clickModalButton (openalert::kOpenNewestBackup), "the current folder's backup was missing");
    }, [&host] { return host.modalText().rfind (openalert::kWontOpenTitle, 0) == 0; },
    "the damaged current session raised no offer" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.clickModalButton ("Cancel"), "could not keep the edit made under the backup offer");
    }, savePrompt, "a backup without an autosave did not ask about new work" });
    steps->push_back ({ 0, [&host, &ctx, original]
    {
        host.autosaveTick();
        ctx.expect (faderIs (original / "session.json.autosave", -8.0f), "a backup alone paused autosave");
    }, [&host] { return host.modalStackEmpty(); }, "the backup offer did not close" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar recoveryChoicePreservesNewWork { Scenario {
    "gui.recovery_choice_preserves_new_work", { "gui", "session", "autosave" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runRecoveryChoicePreservesNewWork (host, ctx); }
} };

std::optional<ScenarioResult> sessionBrowserEdits (GuiHost& host, ScenarioContext& ctx)
{
    if (auto early = beginBackupCase (host, ctx)) return early;
    auto& session = ctx.session();
    const auto original = ctx.tempDir() / "Current";
    const auto other = ctx.tempDir() / "Other" / "session.json";
    const auto fresh = ctx.tempDir() / "New";
    if (! saveFixture (original, original / "session.json", -6.0f)
        || ! saveFixture (other.parent_path(), other, -9.0f))
        return ScenarioResult::fail ("could not write the sessions");
    auto steps = std::make_shared<std::vector<Step>>();
    for (bool creating : { false, true })
    {
        steps->push_back ({ 0, [&host, original] { reopenSavedSession (host, original / "session.json"); } });
        pushFileMenuSteps (host, ctx, *steps, creating ? "New session..." : "Open...");
        steps->push_back ({ 0, [&host, &ctx, &session, creating, fresh, other]
        {
            session.track (0).strip.faderDb.store (-3.0f);
            if (! ctx.expect (host.focusFileName(), "the browser has no name field")) return;
            typeReplacing (host, (creating ? fresh : other).string());
            ctx.expect (host.clickModalButton (creating ? "Save" : "Open"), "the browser did not accept the name");
        }, [&host, creating]
        {
            return host.modalText().rfind (creating ? "Name your new session" : "Open session.json", 0) == 0
                && ! host.fileBrowserFolder().empty();
        }, "the session browser did not open" });
        steps->push_back ({ 0, [&host, &ctx, &session, original, fresh]
        {
            ctx.expect (currentSessionDirectory (session) == original
                            && std::abs (session.track (0).strip.faderDb.load() + 3.0f) < 1.0e-4f,
                        "the browser discarded the new fader move");
            ctx.expect (absent (fresh), "a session was created despite the new edit");
            ctx.expect (host.statusMessage() == "Session not switched: the current session changed. Save or try again.",
                        "the browser did not say why it stayed in the current session");
        }, [&host] { return host.modalStackEmpty(); }, "the browser did not close" });
    }
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar sessionBrowserEditsCase { Scenario {
    "gui.session_browser_preserves_new_work", { "gui", "session" }, Needs::Engine | Needs::Gui,
    {}, {}, 20000, sessionBrowserEdits
} };

// A session.json this process may not read says so. The alert still offers the
// backup, but promises to keep nothing in backups/, since a file that cannot be
// read cannot be copied there.
std::optional<ScenarioResult> runUnreadableSessionAlert (GuiHost& host, ScenarioContext& ctx)
{
   #if defined (_WIN32)
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("file permissions do not stop a read on Windows");
   #else
    if (auto early = beginBackupCase (host, ctx)) return early;
    auto& session = ctx.session();
    const auto before = currentSessionDirectory (session);
    const auto folder = ctx.tempDir() / "Unreadable";
    const auto sessionJson = folder / "session.json";
    const auto backup = folder / "backups" / "20261101-090000Z_session.json";
    if (! saveFixture (folder, sessionJson, -6.0f) || ! saveFixture (folder, backup, -9.0f))
        return ScenarioResult::fail ("could not write the session and its backup");
    const auto original = fileBytes (sessionJson);
    std::error_code error;
    fs::permissions (sessionJson, fs::perms::none, error);
    ctx.cleanup ([sessionJson]
    {
        std::error_code restored;
        fs::permissions (sessionJson, fs::perms::owner_read | fs::perms::owner_write, restored);
    });
    if (error || std::ifstream (sessionJson).is_open())
        return ScenarioResult::skip ("file permissions do not stop this process reading");
    const auto backupsBefore = backupsIn (folder);

    openalert::WontOpen report;
    report.file = sessionJson.u8string();
    report.problem = openalert::Problem::Unreadable;
    report.savesAtOnce = false;
    report.backup = true;
    report.backupTime = savedTimeOf (backup);
    ctx.expect (! host.openSession (sessionJson), "the unreadable session.json reported a load");
    ctx.expect (currentSessionDirectory (session) == before, "the unreadable session.json switched the session");
    const auto text = host.modalText();
    ctx.expect (text == alertText (openalert::kWontOpenTitle, openalert::wontOpenMessage (report)),
                "the alert read '" + text + "'");
    ctx.expect (text.find ("The file could not be read.") != std::string::npos,
                "the alert did not say the file could not be read");
    ctx.expect (text.find ("kept in backups/") == std::string::npos && text.find ("at once") == std::string::npos,
                "the alert promised to keep, or to replace, a file it cannot read");

    // Handed over from outside, as the command line and a second launch do, a
    // folder with no session's files in it is ignored, and one with them opens.
    const auto plain = ctx.tempDir() / "Plain folder";
    fs::create_directories (plain / "audio", error);
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 100, [] {}, [&host] { return host.clickModalButton ("Cancel"); },
                        "the alert did not offer Cancel", {}, kSettleBoundMs });
    steps->push_back ({ 300, [&host, &ctx, &session, before, folder, backupsBefore, plain]
    {
        ctx.expect (host.modalStackEmpty(), "Cancel left '" + host.modalText() + "' up");
        ctx.expect (currentSessionDirectory (session) == before, "Cancel switched the session");
        ctx.expect (backupsIn (folder) == backupsBefore, "the unreadable session's backups changed");
        host.requestSessionSwitch (plain);
    } });
    steps->push_back ({ 300, [&host, &ctx, &session, before, folder]
    {
        ctx.expect (host.modalStackEmpty(), "a folder holding no session raised '" + host.modalText() + "'");
        ctx.expect (currentSessionDirectory (session) == before, "a folder holding no session switched the session");
        host.requestSessionSwitch (folder);
    } });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickModalButton ("Cancel"), "the alert did not offer Cancel"); },
    [&host] { return host.modalText().rfind (openalert::kWontOpenTitle, 0) == 0; },
    "the unreadable session's folder, handed over, raised no alert" });
    // A folder holding only backups/ or only midi/ is a session whose
    // session.json has gone: handed over, it raises the alert, which offers
    // the backup when there is one.
    const auto backupsOnly = ctx.tempDir() / "Only backups";
    const auto onlyBackup = backupsOnly / "backups" / "20261101-090000Z_session.json";
    const auto midiOnly = ctx.tempDir() / "Only MIDI";
    if (! saveFixture (backupsOnly, onlyBackup, -12.0f)
        || ! writeText (midiOnly / "midi" / "tracks" / "20261101-090000Z_track01_Keys.mid", "MThd"))
        return ScenarioResult::fail ("could not write the folders with only backups or MIDI");
    steps->push_back ({ 300, [&host, &ctx, &session, before, backupsOnly]
    {
        ctx.expect (host.modalStackEmpty(), "Cancel left '" + host.modalText() + "' up");
        ctx.expect (currentSessionDirectory (session) == before, "Cancel switched the session");
        host.requestSessionSwitch (backupsOnly);
    } });
    steps->push_back ({ 0, [&host, &ctx, backupsOnly, onlyBackup]
    {
        openalert::WontOpen onlyBackups;
        onlyBackups.file = (backupsOnly / "session.json").u8string();
        onlyBackups.problem = openalert::Problem::Missing;
        onlyBackups.backup = true;
        onlyBackups.backupTime = savedTimeOf (onlyBackup);
        ctx.expect (host.modalText() == alertText (openalert::kWontOpenTitle, openalert::wontOpenMessage (onlyBackups)),
                    "the folder holding only backups raised '" + host.modalText() + "'");
        ctx.expect (host.clickModalButton (openalert::kOpenNewestBackup), "the alert did not offer the folder's backup");
    },
    [&host] { return host.modalText().rfind (openalert::kWontOpenTitle, 0) == 0; },
    "the folder holding only backups, handed over, raised no alert" });
    steps->push_back ({ 0, [&host, &ctx, backupsOnly, midiOnly]
    {
        ctx.expect (faderIs (backupsOnly / "session.json", -12.0f), "the folder's backup was not saved as session.json");
        host.requestSessionSwitch (midiOnly);
    },
    [&host, &session, backupsOnly]
    { return host.modalStackEmpty() && currentSessionDirectory (session) == backupsOnly; },
    "the backup of the folder holding only backups did not open" });
    steps->push_back ({ 0, [&host, &ctx, midiOnly]
    {
        openalert::WontOpen onlyMidi;
        onlyMidi.file = (midiOnly / "session.json").u8string();
        onlyMidi.problem = openalert::Problem::Missing;
        onlyMidi.midiFolder = (midiOnly / "midi").u8string();
        ctx.expect (host.modalText() == alertText (openalert::kWontOpenTitle, openalert::wontOpenMessage (onlyMidi)),
                    "the folder holding only MIDI raised '" + host.modalText() + "'");
        ctx.expect (host.clickModalButton ("OK"), "the alert with nothing to offer did not offer OK");
    },
    [&host] { return host.modalText().rfind (openalert::kWontOpenTitle, 0) == 0; },
    "the folder holding only MIDI, handed over, raised no alert" });
    steps->push_back ({ 300, [&host, &ctx, &session, backupsOnly, backup]
    {
        ctx.expect (host.modalStackEmpty(), "OK left '" + host.modalText() + "' up");
        ctx.expect (currentSessionDirectory (session) == backupsOnly, "OK switched the session");
        ctx.expect (host.openSession (backup), "the backup did not open directly");
    } });

    const auto expectUnsaved = [&host, &ctx, &session, folder, sessionJson, backupsBefore] (const std::string& bytes)
    {
        ctx.expect (host.modalText() == alertText (openalert::kNotSavedYetTitle,
                                                   openalert::notSavedYetMessage ((folder / "backups").u8string())),
                    "opening the backup raised '" + host.modalText() + "'");
        ctx.expect (host.clickModalButton ("OK"), "the failed recovery save has no OK");
        ctx.expect (host.sessionDirty() && std::abs (session.track (0).strip.faderDb.load() + 9.0f) < 1.0e-4f,
                    "the backup did not stay open and unsaved");
        std::error_code restored;
        fs::permissions (sessionJson, fs::perms::owner_read | fs::perms::owner_write, restored);
        ctx.expect (! restored && fileBytes (sessionJson) == bytes && backupsIn (folder) == backupsBefore,
                    "the recovery save changed the unreadable file or its backups");
    };
    const auto saveFailed = [&host] { return host.modalText().rfind ("Save failed\n", 0) == 0; };
    steps->push_back ({ 0, [expectUnsaved, original] { expectUnsaved (original); },
                        saveFailed, "directly opening the backup raised no Save failed alert" });

    const auto copy = ctx.tempDir() / "Recovered";
    pushSaveAsSteps (host, ctx, *steps, copy);
    const std::string damaged = "{ damaged";
    steps->push_back ({ 300, [&host, &ctx, sessionJson, original, copy, damaged]
    {
        ctx.expect (faderIs (copy / "session.json", -9.0f) && ! host.sessionDirty() && fileBytes (sessionJson) == original,
                    "Save As did not save the recovery separately");
        if (! ctx.expect (writeText (sessionJson, damaged) && ! host.openSession (sessionJson)
                             && host.modalText().find ("kept in backups/") != std::string::npos,
                          "opening the damaged file did not offer to keep it"))
            return;
        // Permission can change between the offer and the answer.
        std::error_code denied;
        fs::permissions (sessionJson, fs::perms::none, denied);
        ctx.expect (! denied && host.clickModalButton (openalert::kOpenNewestBackup),
                    "could not recover the backup after losing read access");
    } });
    steps->push_back ({ 0, [expectUnsaved, damaged] { expectUnsaved (damaged); },
                        saveFailed, "Open Newest Backup raised no Save failed alert" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar unreadableSessionAlert { Scenario {
    "gui.unreadable_session_alert", { "gui", "session" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runUnreadableSessionAlert (host, ctx); }
} };

// File > Open of a backup opens the session it belongs to, from its own
// folder, so its audio is found, and saves it as session.json at once.
std::optional<ScenarioResult> runOpenBackupFromFileMenu (GuiHost& host, ScenarioContext& ctx)
{
    if (auto early = beginBackupCase (host, ctx)) return early;
    auto& session = ctx.session();
    const auto folder = ctx.tempDir() / "Opened backup";
    const auto sessionJson = folder / "session.json";
    const auto audio = folder / "audio" / "Ramp.wav";
    const auto backup = folder / "backups" / "20261101-090000Z_session.json";
    std::error_code error;
    fs::create_directories (audio.parent_path(), error);
    if (! writeRampFixture (audio, 48000.0, 4800)) return ScenarioResult::fail ("could not write the ramp");
    const auto ramp = loadMonoFixtureRegion (ctx, audio, 4800);
    if (! ramp || ! saveFixture (folder, sessionJson, -4.0f, ramp)
        || ! saveFixture (folder, backup, -8.0f, ramp))
        return ScenarioResult::fail ("could not write the session and its backup");
    const auto replaced = fileBytes (sessionJson);

    auto steps = std::make_shared<std::vector<Step>>();
    pushFileMenuSteps (host, ctx, *steps, "Open...");
    steps->push_back ({ 0, [&host, &ctx, backup]
    {
        if (! ctx.expect (host.focusFileName(), "the Open browser has no name field")) return;
        typeReplacing (host, backup.string());
        ctx.expect (host.clickModalButton ("Open"), "the Open browser has no Open button");
    },
    [&host] { return host.modalText().rfind ("Open session.json", 0) == 0; },
    "File > Open... did not bring up the Open browser" });
    steps->push_back ({ 0, [&host, &ctx, &session, folder, sessionJson, audio, replaced]
    {
        ctx.expect (host.statusMessage() == "Saved: Opened backup",
                    "opening the backup reported '" + host.statusMessage() + "' rather than saving it");
        ctx.expect (faderIs (sessionJson, -8.0f), "session.json does not hold the backup that opened");
        const auto& regions = session.track (1).regions;
        ctx.expect (regions.size() == 1 && regions.front().filePath() == audio,
                    "the backup's audio did not resolve against the session folder");
        ctx.expect (session.missingAudioFilesAfterLoad.empty(), "the backup opened with its audio missing");
        ctx.expect (anyBackupHolds (folder, replaced), "the session.json the open replaced is not in backups/");
        const auto names = backupsIn (folder);
        ctx.expect (! names.empty() && fileBytes (folder / "backups" / names.back()) == fileBytes (sessionJson),
                    "the newest backup is not the session.json the open saved");
        for (const char* stray : { "session.json", "audio", "backups", "midi", "notepad.md" })
            ctx.expect (absent (folder / "backups" / stray),
                        std::string ("opening a backup made ") + stray + " in backups/");
    },
    [&host, &session, folder] { return host.modalStackEmpty() && currentSessionDirectory (session) == folder; },
    "the backup did not open in its session folder" });

    // Handed over from outside while the session has unsaved changes, a backup
    // the prompt's Save would retire as one too many is still there to open.
    const auto handedOver = std::make_shared<fs::path>();
    steps->push_back ({ 100, [&host, &ctx, &session, folder, handedOver]
    {
        const auto start = std::chrono::system_clock::now() - std::chrono::seconds (60);
        for (int i = 0; i < 25; ++i)
        {
            const auto file = folder / "backups" / sessionbackups::fileName (start + std::chrono::seconds (i));
            if (! ctx.expect (i == 0 ? saveFixture (folder, file, -13.0f) : writeText (file, "{}"),
                              "could not write the backups to retire"))
                return;
            if (i == 0) *handedOver = file;
        }
        session.track (0).strip.faderDb.store (-2.0f);
        host.requestSessionSwitch (*handedOver);
    } });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickModalButton ("Save"), "the unsaved-changes prompt did not offer Save"); },
    [&host] { return host.modalText().find ("Save changes before opening another session?") != std::string::npos; },
    "the backup handed over raised no unsaved-changes prompt" });
    steps->push_back ({ 0, [&host, &ctx, handedOver]
    {
        ctx.expect (host.statusMessage() == "Saved: Opened backup",
                    "opening the handed-over backup reported '" + host.statusMessage() + "'");
        ctx.expect (faderIs (*handedOver, -13.0f), "the handed-over backup changed or went");
    },
    [&host, folder] { return host.modalStackEmpty() && faderIs (folder / "session.json", -13.0f); },
    "the backup handed over did not open once the prompt's Save had run" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar openBackupFromFileMenu { Scenario {
    "gui.open_backup_from_file_menu", { "gui", "session" }, Needs::Engine | Needs::Gui,
    {}, {}, 25000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runOpenBackupFromFileMenu (host, ctx); }
} };

// A backup or an autosave that is opened is saved as session.json, but never over one
// that no backup holds. Here none can, as backups/ leads to another session's, which
// gets nothing and offers nothing.
std::optional<ScenarioResult> runRecoveryKeepsWhatItReplaces (GuiHost& host, ScenarioContext& ctx)
{
    if (auto early = beginBackupCase (host, ctx)) return early;
    auto& session = ctx.session();
    const auto folder = ctx.tempDir() / "Went back";
    const auto sessionJson = folder / "session.json";
    const auto backups = folder / "backups";
    const auto other = ctx.tempDir() / "Another session";
    const auto older = fs::path ("backups") / "20261101-090000Z_session.json";
    if (! saveFixture (folder, sessionJson, -4.0f) || ! saveFixture (other, other / "session.json", -6.0f)
        || ! saveFixture (other, other / older, -8.0f) || ! linkFolder (other / "backups", backups))
        return ScenarioResult::fail ("could not write the session with a link to another one's backups");
    const auto newerSave = fileBytes (sessionJson);
    const std::string damaged = "{ damaged";
    const auto autosave = folder / "session.json.autosave";
    const auto othersBackup = fileBytes (other / older);
    const auto expectSpared = [&host, &ctx, sessionJson, backups, other, older, othersBackup]
        (const std::string& what, const std::string& bytes)
    {
        ctx.expect (host.modalText() == alertText (openalert::kNotSavedYetTitle,
                                                   openalert::notSavedYetMessage (backups.u8string())),
                    what + " raised '" + host.modalText() + "'");
        ctx.expect (host.statusMessage() == "Save failed: Went back",
                    what + " reported '" + host.statusMessage() + "'");
        ctx.expect (fileBytes (sessionJson) == bytes, what + " replaced a session.json that no backup holds");
        ctx.expect (backupsIn (other) == std::vector<std::string> { older.filename().u8string() }
                        && fileBytes (other / older) == othersBackup && faderIs (other / "session.json", -6.0f),
                    what + " changed the other session");
        ctx.expect (host.clickModalButton ("OK"), "the alert " + what + " raised has no OK");
    };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 100, [&host, folder, older] { host.openSession (folder / older); } });
    steps->push_back ({ 0, [&ctx, &session, folder, expectSpared, newerSave]
    {
        expectSpared ("opening the backup", newerSave);
        ctx.expect (currentSessionDirectory (session) == folder, "the backup did not open in the session folder");
        ctx.expect (std::abs (session.track (0).strip.faderDb.load() + 8.0f) < 1.0e-4f, "the backup did not open");
    },
    [&host] { return ! host.modalStackEmpty(); }, "opening the backup raised no alert" });
    pushFileMenuSteps (host, ctx, *steps, "Save");
    steps->push_back ({ 0, [expectSpared, newerSave] { expectSpared ("File > Save", newerSave); },
                        [&host] { return host.modalText().rfind ("Save failed\n", 0) == 0; }, "File > Save raised no alert" });

    // With a folder of its own the newer save is kept there first.
    const auto ownBackups = [&ctx, backups]
    {
        std::error_code error;
        ctx.expect (fs::remove (backups, error) && fs::create_directory (backups, error),
                    "could not give the session a backups folder of its own");
    };
    steps->push_back ({ 300, ownBackups });
    pushFileMenuSteps (host, ctx, *steps, "Save");
    steps->push_back ({ 500, [&host, &ctx, folder, sessionJson, backups, other, autosave, newerSave, damaged]
    {
        ctx.expect (host.statusMessage() == "Saved: Went back", "Save reported '" + host.statusMessage() + "'");
        ctx.expect (faderIs (sessionJson, -8.0f), "session.json does not hold the backup that was opened");
        ctx.expect (anyBackupHolds (folder, newerSave), "the newer save is not in backups/");

        // Nothing there is this session's to go back to.
        std::error_code error;
        fs::remove_all (backups, error);
        if (! ctx.expect (linkFolder (other / "backups", backups) && writeText (sessionJson, damaged),
                          "could not damage the session"))
            return;
        openalert::WontOpen report;
        report.file = sessionJson.u8string();
        report.keepsFile = true;
        ctx.expect (! host.openSession (sessionJson), "the damaged session.json reported a load");
        ctx.expect (host.modalText() == alertText (openalert::kWontOpenTitle, openalert::wontOpenMessage (report)),
                    "the damaged session.json raised '" + host.modalText() + "'");
        ctx.expect (host.clickModalButton ("OK"), "the damaged session.json's alert has no OK");

        // The autosave is, and it takes the damaged file's place on the same terms.
        ctx.expect (saveFixture (folder, autosave, -2.0f), "could not write the autosave");
        ctx.expect (host.openSession (sessionJson) && host.answerRecovery (GuiHost::Recovery::LoadSaved),
                    "the autosave was not offered for recovery");
    } });
    steps->push_back ({ 0, [&host, &ctx]
    {
        const auto text = host.modalText();
        ctx.expect (text.find ("\n    The autosave, from ") != std::string::npos
                        && text.find ("\n\nOpening one does not save it yet, ") != std::string::npos
                        && text.find ("kept in backups/") == std::string::npos,
                    "the alert over a session.json that cannot be kept read '" + text + "'");
        ctx.expect (host.clickModalButton ("Cancel"), "the alert that offers the autosave has no Cancel");
    },
    [&host] { return host.modalText().rfind (openalert::kWontOpenTitle, 0) == 0; },
    "Load saved session on the damaged session.json raised no alert" });
    steps->push_back ({ 0, [&host, &ctx, sessionJson]
    {
        ctx.expect (host.openSession (sessionJson) && host.answerRecovery (GuiHost::Recovery::Recover),
                    "the autosave was not offered again after Cancel");
    }, [&host] { return host.modalStackEmpty(); }, "Cancel left the alert up" });
    steps->push_back ({ 0, [&ctx, &session, autosave, expectSpared, damaged]
    {
        expectSpared ("Recover autosave", damaged);
        ctx.expect (std::abs (session.track (0).strip.faderDb.load() + 2.0f) < 1.0e-4f, "the autosave did not open");
        ctx.expect (faderIs (autosave, -2.0f), "the autosave is gone before it was saved");
    },
    [&host] { return host.modalText().rfind ("Save failed\n", 0) == 0; }, "Recover autosave raised no alert" });
    steps->push_back ({ 300, ownBackups });
    pushFileMenuSteps (host, ctx, *steps, "Save");
    steps->push_back ({ 500, [&host, &ctx, folder, sessionJson, autosave, damaged]
    {
        ctx.expect (host.statusMessage() == "Saved: Went back", "Save reported '" + host.statusMessage() + "'");
        ctx.expect (faderIs (sessionJson, -2.0f) && absent (autosave), "session.json did not take the autosave's place");
        ctx.expect (anyBackupHolds (folder, damaged), "the damaged session.json is not in backups/");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar recoveryKeepsWhatItReplaces { Scenario {
    "gui.recovery_keeps_what_it_replaces", { "gui", "session", "autosave" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runRecoveryKeepsWhatItReplaces (host, ctx); }
} };

#if DUSKSTUDIO_HAS_NATIVE_LV2
constexpr int kLv2BackupTrack = 2;
constexpr int kLv2BackupLane = 1;

std::array<lv2::NativeLv2Slot*, 2> lv2BackupSlots (AudioEngine& engine)
{
    return { &engine.getChannelStrip (kLv2BackupTrack).getNativeLv2Slot(),
             &engine.getAuxLaneStrip (kLv2BackupLane).getNativeLv2Slot (0) };
}

const lv2::Lv2Instance::ParamInfo* gainOf (const lv2::NativeLv2Slot& slot)
{
    for (int i = 0; i < slot.paramCount(); ++i)
        if (const auto* param = slot.paramInfo (i); param != nullptr && param->name == "Gain") return param;
    return nullptr;
}

bool lv2GainsAre (AudioEngine& engine, double gain)
{
    for (const auto* slot : lv2BackupSlots (engine))
    {
        double now = -1.0;
        const auto* param = gainOf (*slot);
        if (param == nullptr || ! slot->getParamValue (param->id, now) || std::abs (now - gain) > 1.0e-6)
            return false;
    }
    return true;
}
#endif

// A backup from several saves ago opens with its LV2 plug-ins as they were then,
// files too, also in the folder a Save As made. Once those files are gone an
// alert names them, and the one about missing audio waits for its turn.
std::optional<ScenarioResult> runLv2BackupsOpen (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_LV2
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("built without the native LV2 host");
   #else
    if (auto early = beginBackupCase (host, ctx)) return early;
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    const auto folder = ctx.tempDir() / "LV2 backups";
    const auto copy = ctx.tempDir() / "LV2 backups copy";
    const auto audio = folder / "audio" / "Ramp.wav";
    std::error_code error;
    fs::create_directories (audio.parent_path(), error);
    if (! writeRampFixture (audio, 48000.0, 4800)) return ScenarioResult::fail ("could not write the ramp");
    const auto ramp = loadMonoFixtureRegion (ctx, audio, 4800);
    if (! ramp || ! saveFixture (folder, folder / "session.json", -4.0f, ramp))
        return ScenarioResult::fail ("could not write the session");
    reopenSavedSession (host, folder / "session.json");
    if (currentSessionDirectory (session) != folder) return ScenarioResult::fail ("could not open the session");

    static constexpr const char* plugin = "urn:duskstudio:test:file-state";
    static constexpr const char* payload = "dusk-lv2-file-state-v1";
    const auto fixture = *ctx.fixture ("file_state.lv2");
    std::string loadError;
    engine.suspendProcessing();
    const bool loaded = engine.getChannelStrip (kLv2BackupTrack).loadNativeLv2 (fixture, loadError, plugin)
                     && engine.getAuxLaneStrip (kLv2BackupLane).loadNativeLv2 (0, fixture, loadError, plugin);
    engine.resumeProcessing();
    engine.getChannelStrip (kLv2BackupTrack).insertMode.store (ChannelStrip::kInsertPlugin);
    engine.getAuxLaneStrip (kLv2BackupLane).insertMode[0].store (AuxLaneStrip::kInsertPlugin);
    if (! ctx.expect (loaded, "could not load the file-state LV2: " + loadError)) return ctx.verdict();

    const auto oldest = std::make_shared<std::string>();
    auto steps = std::make_shared<std::vector<Step>>();
    for (const double gain : { 0.25, 0.50, 0.75, 1.0 })
    {
        steps->push_back ({ 100, [&engine, gain]
        {
            for (auto* slot : lv2BackupSlots (engine))
                if (const auto* param = gainOf (*slot)) slot->setParamValue (param->id, gain);
        } });
        pushFileMenuSteps (host, ctx, *steps, "Save");
        steps->push_back ({ 500, [&host, &ctx, folder, oldest]
        {
            ctx.expect (host.statusMessage() == "Saved: LV2 backups", "Save reported '" + host.statusMessage() + "'");
            const auto names = backupsIn (folder);
            if (oldest->empty() && ctx.expect (! names.empty(), "Save kept no backup")) *oldest = names.back();
        } });
    }
    pushSaveAsSteps (host, ctx, *steps, copy);
    steps->push_back ({ 500, [&host, &ctx, &session, folder, copy, oldest]
    {
        std::error_code removeError;
        if (! ctx.expect (currentSessionDirectory (session) == copy, "Save As did not move the session")) return;
        ctx.expect (fs::remove_all (folder, removeError) > 0 && ! removeError, "could not remove the old folder");
        ctx.expect (host.openSession (copy / "backups" / *oldest), "the oldest backup did not open");
    } });
    steps->push_back ({ 500, [&host, &ctx, &engine, copy]
    {
        ctx.expect (host.modalStackEmpty(), "opening the oldest backup raised '" + host.modalText() + "'");
        ctx.expect (lv2GainsAre (engine, 0.25), "the oldest backup did not bring back Gain 0.25 on both plug-ins");
        for (const char* slot : { "track03", "aux2_slot1" })
            ctx.expect (fileBytes (copy / "state" / "lv2" / slot / "cur" / "payload.txt") == payload,
                        std::string ("the plug-in's file did not come back for ") + slot);
    } });

    steps->push_back ({ 0, [&host, &ctx, copy, oldest]
    {
        std::error_code removeError;
        fs::remove_all (copy / "state", removeError);
        fs::remove (copy / "audio" / "Ramp.wav", removeError);
        ctx.expect (host.openSession (copy / "backups" / *oldest), "the backup did not open without its files");
    } });
    steps->push_back ({ 0, [&host, &ctx, &engine]
    {
        ctx.expect (host.modalText() == "Missing plug-in files\n"
                                        "These plug-ins loaded with their saved settings, but without every file "
                                        "they use:\n\n"
                                        "    Track 3 - file-state-fixture [LV2]: payload.txt not found\n"
                                        "    Aux 2 slot 1 - file-state-fixture [LV2]: payload.txt not found\n"
                                        "\nPut a file shown with its folder back there and open the session again. "
                                        "Load any other file again in the plug-in.",
                    "the first alert read '" + host.modalText() + "'");
        ctx.expect (lv2GainsAre (engine, 0.25), "the plug-ins did not load with the backup's settings");
        ctx.expect (host.clickModalButton ("OK"), "the first alert did not offer OK");
    },
    [&host] { return ! host.modalStackEmpty(); }, "a backup whose files are gone raised no alert" });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickModalButton ("OK"), "the second alert did not offer OK"); },
    [&host] { return host.modalText().rfind ("Missing audio files\n", 0) == 0; },
    "the alert about missing audio did not follow the one about plug-in files" });
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.modalStackEmpty(), "the last OK left '" + host.modalText() + "' up"); } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar lv2BackupsOpen { Scenario {
    "gui.lv2_backups_open_with_their_files", { "gui", "session", "lv2" }, Needs::Engine | Needs::Gui,
    { "file_state.lv2" }, {}, 45000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runLv2BackupsOpen (host, ctx); }
} };

// A session from a newer Dusk Studio says so and offers nothing: a backup or
// the autosave would roll it back, and the next save would replace it. An
// autosave this version can read does not bring up Recover from autosave? first,
// and neither that nor a backup opens when picked itself.
std::optional<ScenarioResult> runNewerSessionAlert (GuiHost& host, ScenarioContext& ctx, bool withAutosave)
{
    if (auto early = beginBackupCase (host, ctx)) return early;
    auto& session = ctx.session();
    const auto before = currentSessionDirectory (session);
    const auto folder = ctx.tempDir() / "Future";
    const auto sessionJson = folder / "session.json";
    const auto backupFile = folder / "backups" / "20261101-090000Z_session.json";
    const auto autosaveFile = folder / "session.json.autosave";
    const auto future = std::string (R"({"version":9999,"tracks":[{"name":"From the future"}]})");
    if (! writeText (sessionJson, future)
        || ! saveFixture (folder, backupFile, -5.0f)
        || (withAutosave && ! saveFixture (folder, autosaveFile, -7.0f)))
        return ScenarioResult::fail ("could not write the session");
    const auto autosave = fileBytes (autosaveFile);
    const auto backup = fileBytes (backupFile);
    Session probe;
    SessionLoadError expected;
    SessionSerializer::load (probe, sessionJson, &expected);
    if (expected.failure != SessionLoadFailure::NewerVersion)
        return ScenarioResult::fail ("the fixture does not read as a newer format");
    const auto backupsBefore = backupsIn (folder);

    const auto alert = alertText (openalert::kNewerVersionTitle,
                                  openalert::newerVersionMessage (sessionJson.u8string(), 9999, expected.supportedVersion));
    std::vector<fs::path> opened { sessionJson, backupFile };
    if (withAutosave) opened.push_back (autosaveFile);

    auto steps = std::make_shared<std::vector<Step>>();
    for (const auto& file : opened)
    {
        const auto label = "opening " + file.filename().u8string() + ": ";
        steps->push_back ({ 0, [&host, &ctx, label, file, alert]
        {
            ctx.expect (! host.openSession (file), label + "it reported a load");
            ctx.expect (host.modalText() == alert, label + "the alert read '" + host.modalText() + "'");
            ctx.expect (! host.clickModalButton (openalert::kOpenNewestBackup), label + "the alert offered a backup");
            ctx.expect (! host.clickModalButton (openalert::kOpenAutosave), label + "the alert offered the autosave");
        } });
        steps->push_back ({ 100, [] {}, [&host] { return host.clickModalButton ("OK"); },
                            label + "the alert did not offer OK", {}, kSettleBoundMs });
        steps->push_back ({ 300, [&host, &ctx, &session, label, before, folder, sessionJson, future, backupsBefore,
                                  autosaveFile, autosave, backupFile, backup]
        {
            ctx.expect (host.modalStackEmpty(), label + "OK left a modal open");
            ctx.expect (currentSessionDirectory (session) == before, label + "it switched the session");
            ctx.expect (fileBytes (sessionJson) == future, label + "session.json changed");
            ctx.expect (fileBytes (autosaveFile) == autosave, label + "the autosave changed");
            ctx.expect (fileBytes (backupFile) == backup && backupsIn (folder) == backupsBefore, label + "the backups changed");
            ctx.expect (host.statusMessage().rfind ("Session format 9999 is newer than supported format", 0) == 0,
                        label + "the status read '" + host.statusMessage() + "'");
        } });
    }
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar newerSessionAlert { Scenario {
    "gui.newer_session_alert", { "gui", "session" }, Needs::Engine | Needs::Gui,
    {}, {}, 10000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNewerSessionAlert (host, ctx, false); }
} };
const ScenarioRegistrar newerSessionWithAutosave { Scenario {
    "gui.newer_session_with_autosave", { "gui", "session" }, Needs::Engine | Needs::Gui,
    {}, {}, 10000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNewerSessionAlert (host, ctx, true); }
} };

// A recent session whose session.json has gone offers its newest backup, and
// the startup dialog stays away once that opens.
std::optional<ScenarioResult> runStartupRecentOpensBackup (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (host.startupDialogOpen()) return ScenarioResult::skip ("requires no startup dialog");
    if (auto early = beginBackupCase (host, ctx)) return early;
    auto& session = ctx.session();
    const auto folder = ctx.tempDir() / "Lost session";
    const auto backup = folder / "backups" / "20261101-090000Z_session.json";
    if (! saveFixture (folder, backup, -5.0f)) return ScenarioResult::fail ("could not write the backup");

    openalert::WontOpen report;
    report.file = (folder / "session.json").u8string();
    report.problem = openalert::Problem::Missing;
    report.backup = true;
    report.backupTime = savedTimeOf (backup);
    if (! ctx.expect (host.openStartupDialog ({ folder }, true), "the startup dialog did not open")) return ctx.verdict();

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 400, [] {}, [&host] { return host.doubleClickStartupControl ("row:0"); },
                        "the startup dialog did not show the lost session", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&host, &ctx, report]
    {
        ctx.expect (! host.startupDialogOpen(), "the startup dialog stayed up with the alert");
        ctx.expect (host.modalText() == alertText (openalert::kWontOpenTitle, openalert::wontOpenMessage (report)),
                    "the alert read '" + host.modalText() + "'");
        ctx.expect (host.clickModalButton (openalert::kOpenNewestBackup), "the alert did not offer the backup");
    },
    [&host] { return host.modalText().rfind (openalert::kWontOpenTitle, 0) == 0; },
    "the recent session with no session.json raised no alert" });
    steps->push_back ({ 300, [&host, &ctx, &session, folder, backup]
    {
        ctx.expect (! host.startupDialogOpen(), "the startup dialog came back after the backup opened");
        ctx.expect (faderIs (folder / "session.json", -5.0f), "the backup was not saved as session.json");
        ctx.expect (faderIs (backup, -5.0f), "opening the backup changed it");
        const auto names = backupsIn (folder);
        ctx.expect (! names.empty() && fileBytes (folder / "backups" / names.back()) == fileBytes (folder / "session.json"),
                    "the newest backup is not the session.json the open saved");
        ctx.expect (host.statusMessage() == "Saved: Lost session", "the open reported '" + host.statusMessage() + "'");
    },
    [&host, &session, folder] { return host.modalStackEmpty() && currentSessionDirectory (session) == folder; },
    "the backup did not open" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar startupRecentOpensBackup { Scenario {
    "gui.startup_recent_opens_backup", { "gui", "startup", "session" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runStartupRecentOpensBackup (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
