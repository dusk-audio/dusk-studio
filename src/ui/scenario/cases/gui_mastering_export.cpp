#include "../GuiScenarioSupport.h"
#include "../../../engine/BounceEngine.h"
#include "../../../engine/audiofile/FileWriter.h"
#include "../../../engine/audiofile/FileReader.h"
#include "../../../session/SessionSerializer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
// Descriptors this process still holds on `file` after it was deleted, which
// Linux lists under the old path; 0 elsewhere.
int deletedHandlesInProcess (const std::filesystem::path& file)
{
    int handles = 0;
   #if defined (__linux__)
    std::error_code ec;
    const auto target = std::filesystem::weakly_canonical (file, ec).string() + " (deleted)";
    if (ec) return 0;
    for (const auto& entry : std::filesystem::directory_iterator ("/proc/self/fd", ec))
    {
        std::error_code linkEc;
        if (std::filesystem::read_symlink (entry.path(), linkEc).string() == target && ! linkEc)
            ++handles;
    }
   #else
    (void) file;
   #endif
    return handles;
}

// The temporary folders of renders that did not finish, or have not yet.
int unfinishedRendersIn (const std::filesystem::path& folder)
{
    int renders = 0;
    std::error_code ignored;
    for (const auto& entry : std::filesystem::directory_iterator (folder, ignored))
        if (entry.path().filename().u8string().rfind (".dusk-render-", 0) == 0) ++renders;
    return renders;
}

bool writeSilence (const std::filesystem::path& file, int frames)
{
    dusk::audio::WriteSpec spec;
    spec.sampleRate = 48000;
    spec.numChannels = 2;
    auto writer = dusk::audio::FileWriter::create (file, spec);
    const std::vector<float> silence ((std::size_t) frames);
    const float* channels[] = { silence.data(), silence.data() };
    return writer && writer->write (channels, 2, frames) && writer->flush();
}

std::optional<ScenarioResult> runMasteringExportWorkflow (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& player = engine.getMasteringPlayer();
    if (! engine.getTransport().isStopped() || player.isPlaying() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    const auto originalDir = currentSessionDirectory (session);
    const auto originalStage = engine.getStage();
    const auto originalFile = player.getLoadedFile();
    const auto originalPosition = player.getPlayhead();
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save session");
    ctx.cleanup ([&host, &engine, &session, &player, originalDir, originalStage, originalFile, originalPosition, restore]
    {
        engine.observeAudioRegistrationForScenario ({});
        drainModals (host);
        engine.setRenderOversamplingOverride (0);
        engine.reattachAudioCallback();
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
        player.loadFile (originalFile);
        player.setPlayhead (originalPosition);
        host.refreshMasteringSource();
        host.switchToStage (guiStage (originalStage));
    });
    const auto source = ctx.tempDir() / "mixdown.wav";
    const auto output = ctx.tempDir() / "Finished master.wav";
    dusk::audio::WriteSpec spec;
    spec.sampleRate = 48000;
    spec.numChannels = 2;
    auto writer = dusk::audio::FileWriter::create (source, spec);
    std::vector<float> signal (4800);
    for (size_t i = 0; i < signal.size(); ++i)
        signal[i] = 0.1f * (float) std::sin (6.283185307179586 * 440.0 * (double) i / 48000.0);
    const float* channels[] = { signal.data(), signal.data() };
    if (! writer || ! writer->write (channels, 2, 4800) || ! writer->flush())
        return ScenarioResult::fail ("could not write mixdown");
    writer.reset();
    applySessionDirectory (session, ctx.tempDir());
    host.switchToStage (GuiHost::Stage::Mastering);
    auto registration = std::make_shared<std::vector<bool>>();
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 400, [] {}, [&host] { return host.clickMasteringButton ("Load latest mixdown"); },
                        "latest mixdown button unavailable", {}, kSettleBoundMs });
    steps->push_back ({ 600, [&host, &ctx, &engine, &player, source, registration]
    {
        ctx.expect (player.isLoaded() && player.getLoadedFile() == source,
                    "latest mixdown did not load the session mix");
        ctx.expect (engine.isAudioCallbackRegistered(), "audio callback was not registered before export");
        engine.observeAudioRegistrationForScenario ([registration] (bool attached) { registration->push_back (attached); });
        ctx.expect (host.clickMasteringButton ("Export master..."), "export button unavailable");
    } });
    steps->push_back ({ 200, [] {},
        [&host] { return host.clickContextMenuItem ("WAV 24-bit \xe2\x80\x94 session rate"); }, "archive preset unavailable" });
    steps->push_back ({ 200, [&host, &ctx, output]
    {
        ctx.expect (host.focusFileName(), "export file browser unavailable");
       #if defined (__APPLE__)
        host.pressPeerKey ("command + A", 'a');
       #else
        host.pressPeerKey ("ctrl + A", 'a');
       #endif
        for (const char ch : output.string())
            host.pressPeerKey (ch == ' ' ? "Space" : std::string (1, ch), ch);
    } });
    steps->push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Save"); },
                        "export destination was not accepted", {}, kSettleBoundMs });
    steps->push_back ({ 150, [] {}, [&host]
    {
        return host.panelFrames ("render").value_or (0) > 0 && host.panelFrames ("mastering-comp").value_or (0) > 0;
    }, "the modules did not open again under the export's progress", {}, kSettleBoundMs });
    steps->push_back ({ 150, [&host, &ctx]
    { ctx.expect (topmostOrUnknown (host, "render"), "a module covers the export's progress"); } });

    // Export again onto that file, named without its extension: the file it
    // would really write is asked about, Cancel keeps it and Replace exports
    // over it, over nothing else that has taken its name by then, and not from
    // another session.
    const auto exportOverExisting = [&host, &ctx, source, output]
    {
        std::ofstream (output, std::ios::binary | std::ios::trunc) << "not a master";
        const auto before = fileBytes (output);
        const auto song = output.parent_path() / "song.json";
        const auto exportAs = [&host, &ctx, output, song] (std::vector<Step>& into, bool switchSession = false)
        {
            into.push_back ({ 300, [] {}, [&host] { return host.clickMasteringButton ("Export master..."); },
                              "export button unavailable", {}, kSettleBoundMs });
            into.push_back ({ 200, [] {},
                [&host] { return host.clickContextMenuItem ("WAV 24-bit \xe2\x80\x94 session rate"); }, "archive preset unavailable" });
            into.push_back ({ 200, [&host, &ctx, output, song, switchSession]
            {
                ctx.expect (host.focusFileName(), "export file browser unavailable");
                typeReplacing (host, (output.parent_path() / output.stem()).string());
                if (switchSession)
                    ctx.expect (host.openSession (song), "no session opened while naming the export");
            } });
            into.push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Save"); },
                              "export destination was not accepted", {}, kSettleBoundMs });
        };
        const auto answer = [&host, &ctx] (const std::string& button)
        {
            ctx.expect (host.confirmationText() == std::vector<std::string> {
                            "Replace file?",
                            "This file already exists and will be replaced:\n\nFinished master.wav\n\nContinue?" },
                        "Export master onto an existing file did not ask first; top modal '" + host.modalText() + "'");
            ctx.expect (host.clickModalButton (button), "the replace prompt has no " + button + " button");
        };
        auto again = std::make_shared<std::vector<Step>>();
        exportAs (*again);
        again->push_back ({ 400, [answer] { answer ("Cancel"); } });
        again->push_back ({ 400, [&host, &ctx, output, before]
        {
            ctx.expect (host.modalStackEmpty(), "Cancel in the replace prompt left '" + host.modalText() + "' up");
            ctx.expect (fileBytes (output) == before, "Cancel in the replace prompt still exported");
        } });
        exportAs (*again);
        again->push_back ({ 400, [&host, &ctx, answer, song]
        {
            ctx.expect (SessionSerializer::save (ctx.session(), song) && host.openSession (song),
                        "no session opened while the replace prompt was up");
            answer ("Replace");
        } });
        again->push_back ({ 400, [&host, &ctx, output, before]
        {
            ctx.expect (host.modalStackEmpty() && host.hostedRenderCount() == 0,
                        "Replace, answered after another session opened, raised '" + host.modalText() + "'");
            ctx.expect (fileBytes (output) == before, "Replace, answered after another session opened, exported");
        } });
        exportAs (*again, true);
        again->push_back ({ 400, [&host, &ctx, output, before]
        {
            if (! ctx.expect (host.modalStackEmpty() && host.hostedRenderCount() == 0,
                              "the previous session's export browser asked to replace a file"))
                host.clickModalButton ("Cancel");
            ctx.expect (fileBytes (output) == before, "the previous session's browser exported");
        } });
        again->push_back ({ 300, [] {}, [&host] { return host.clickMasteringButton ("Load mix..."); },
                            "Load mix unavailable", {}, kSettleBoundMs });
        again->push_back ({ 200, [&host, &ctx, song]
        {
            const auto other = song.parent_path() / "other.wav";
            ctx.expect (writeSilence (other, 4800), "could not write another mix");
            ctx.expect (host.focusFileName(), "Load mix browser unavailable");
            typeReplacing (host, other.string());
            ctx.expect (host.openSession (song), "no session opened while choosing a mix");
        } });
        again->push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Open"); },
                            "Load mix browser did not accept the file", {}, kSettleBoundMs });
        again->push_back ({ 400, [&ctx, source]
        {
            ctx.expect (ctx.engine().getMasteringPlayer().getLoadedFile() == source,
                        "the previous session's browser loaded a different mix");
        } });
        // Something else takes the name while the question is up: a link to the
        // loaded mix, or another file where this account can make no link.
        const auto aside = output.parent_path() / "asked-about.wav";
        const auto mix = fileBytes (source);
        const auto taken = std::make_shared<std::string>();
        exportAs (*again);
        again->push_back ({ 400, [answer, source, output, aside, taken]
        {
            std::error_code error;
            std::filesystem::rename (output, aside, error);
            std::filesystem::create_symlink (source, output, error);
            if (error) std::ofstream (output, std::ios::binary) << "another program's file";
            *taken = fileBytes (output);
            answer ("Replace");
        } });
        again->push_back ({ 300, [] {}, [&host] { return host.clickModalButton ("Close"); },
                            "the export over a file that was not asked about did not end", {}, 20000 });
        again->push_back ({ 300, [&host, &ctx, source, output, aside, before, mix, taken]
        {
            ctx.expect (host.modalStackEmpty(), "Close left '" + host.modalText() + "' up");
            ctx.expect (! mix.empty() && fileBytes (source) == mix, "Replace exported over the loaded mix");
            ctx.expect (fileBytes (output) == *taken, "Replace exported over a file it had not asked about");
            ctx.expect (fileBytes (aside) == before, "the file the question was about has changed");
            std::error_code error;
            std::filesystem::remove (output, error);
            std::filesystem::rename (aside, output, error);
        } });
        exportAs (*again);
        again->push_back ({ 400, [answer] { answer ("Replace"); } });
        again->push_back ({ 300, [] {}, [&host] { return host.clickModalButton ("Close"); },
                            "the export after Replace did not finish", {}, 20000 });
        again->push_back ({ 300, [&ctx, output]
        {
            auto reader = dusk::audio::FileReader::open (output);
            ctx.expect (reader != nullptr && reader->info().numFrames > 0, "Replace did not export over the file");
        }, [&host] { return host.modalStackEmpty() && host.hostedRenderCount() == 0; },
           "Close left the export dialog or its render registered", {}, 3000 });
        exportAs (*again);
        again->push_back ({ 400, [answer] { answer ("Replace"); } });
        runSteps (ctx, again, [&host, &ctx, song]
        {
            ctx.waitUntil ([&host] { return ! host.modalButtonPoint ("Close").empty(); }, 20000, [&host, &ctx, song]
            {
                ctx.expect (host.openSession (song), "no session opened over the finished export");
                host.switchToStage (GuiHost::Stage::Mixing);
                ctx.expect (host.stageViewMatches (GuiHost::Stage::Mixing), "the previous export blocked a stage switch");
                ctx.waitUntil ([&host] { return host.modalStackEmpty() && host.hostedRenderCount() == 0; },
                               3000, [&ctx] { ctx.complete (ctx.verdict()); },
                               "the session switch left the export dialog or its render registered");
            }, "the export after Replace did not finish");
        });
    };
    runSteps (ctx, steps, [&host, &ctx, &engine, &session, output, registration, exportOverExisting]
    {
        ctx.waitUntil ([&host] { return host.clickModalButton ("Close"); }, 20000,
            [&ctx, &engine, &session, output, registration, exportOverExisting]
            {
                ctx.expect (*registration == std::vector<bool> { false, true },
                            "export did not deregister and restore the live audio callback");
                ctx.expect (engine.isAudioCallbackRegistered(), "audio callback was not registered after export");
                engine.observeAudioRegistrationForScenario ({});
                auto reader = dusk::audio::FileReader::open (output);
                if (ctx.expect (reader != nullptr, "master export did not create a readable WAV"))
                {
                    const auto& info = reader->info();
                    ctx.expect (info.numChannels == 2 && info.bitsPerSample == 24, "export format is not stereo 24-bit WAV");
                    ctx.expect (std::abs (info.sampleRate - engine.getCurrentSampleRate()) < 0.01,
                                "archive export did not use session rate");
                    ctx.expect (info.numFrames == (std::int64_t) std::llround (info.sampleRate * 5.1),
                                "export length does not include source and tail");
                    std::vector<float> left (4096), right (4096);
                    float* channelsOut[] = { left.data(), right.data() };
                    ctx.expect (reader->read (channelsOut, 2, 0, 4096) == 4096, "could not read exported audio");
                    const auto peak = *std::max_element (left.begin(), left.end());
                    ctx.expect (peak > 0.001f && peak <= 1.0f, "export did not carry the loaded mix signal");
                }
                reader.reset();
                // The live re-prepare after the render must not clear what the
                // meter measured of the master it wrote. The page shows what the
                // live callbacks publish, so read it once a few have run.
                auto settled = std::make_shared<std::vector<Step>>();
                settled->push_back ({ 400, [&ctx, &engine, &session]
                {
                    const float integrated = session.mastering().meterIntegratedLufs.load();
                    const float truePeak   = session.mastering().meterTruePeakDb.load();
                    ctx.expect (integrated > -70.0f && truePeak > -70.0f,
                                "the finished export left the loudness readings at " + std::to_string (integrated)
                                    + " LUFS, " + std::to_string (truePeak) + " dBTP");
                    engine.refreshMidiInputs();
                    ctx.expect (engine.isAudioCallbackRegistered(), "MIDI refresh detached the live audio callback");
                } });
                settled->push_back ({ 400, [&ctx, &session]
                {
                    ctx.expect (session.mastering().meterIntegratedLufs.load() > -70.0f
                                    && session.mastering().meterTruePeakDb.load() > -70.0f,
                                "MIDI refresh cleared the finished export's loudness readings");
                } });
                runSteps (ctx, settled, exportOverExisting);
            }, "master export did not finish");
    });
    return std::nullopt;
}

const ScenarioRegistrar masteringExportWorkflow { Scenario {
    "gui.mastering_export_workflow", { "gui", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringExportWorkflow (host, ctx); }
} };

// Export master reads the loaded mix while it writes the master, so a target
// that reaches the mix - by its name, without its extension, through a link,
// or in another case where the filesystem ignores case - is refused before the
// replace prompt and before any render starts. The mix keeps every byte and
// still plays.
std::optional<ScenarioResult> runMasterExportOntoMixRefused (GuiHost& host, ScenarioContext& ctx)
{
    namespace fs = std::filesystem;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& player = engine.getMasteringPlayer();
    if (! engine.getTransport().isStopped() || player.isPlaying() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and mastering player and no modal");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    keepStage (host, ctx);
    ctx.cleanup ([&host, &session, &engine, &player, originalDir, restore]
    {
        engine.observeAudioRegistrationForScenario ({});
        drainModals (host);
        player.stop();
        engine.reattachAudioCallback();
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
        host.refreshMasteringSource();
    });

    const auto folder = ctx.tempDir() / "Mix session";
    const auto mix = folder / "mixdown.wav";
    fs::create_directories (folder);
    {
        auto writer = dusk::audio::FileWriter::create (mix, { 48000.0, 2, 24 });
        std::vector<float> tone (48000);
        for (size_t i = 0; i < tone.size(); ++i)
            tone[i] = 0.1f * (float) std::sin (6.283185307179586 * 440.0 * (double) i / 48000.0);
        const float* channels[] = { tone.data(), tone.data() };
        if (! writer || ! writer->write (channels, 2, (std::int64_t) tone.size()) || ! writer->flush())
            return ScenarioResult::fail ("could not write the mix");
    }
    std::error_code ec;
    const auto mixBytes = fileBytes (mix);
    const auto mixStamp = fs::last_write_time (mix, ec);

    struct Attempt { std::string typed, shownName; };
    std::vector<Attempt> attempts { { mix.string(), "mixdown.wav" },
                                    { (folder / "mixdown").string(), "mixdown.wav" } };
    const auto link = ctx.tempDir() / "link.wav";
    fs::create_symlink (mix, link, ec);
    if (! ec) attempts.push_back ({ link.string(), "link.wav" });
    if (fs::exists (folder / "MIXDOWN.wav", ec))
        attempts.push_back ({ (folder / "MIXDOWN.wav").string(), "MIXDOWN.wav" });

    applySessionDirectory (session, folder);
    host.switchToStage (GuiHost::Stage::Mastering);
    const auto onMix = [&player, mix]
    { return player.isLoaded() && player.getLoadedFile() == mix; };
    auto registration = std::make_shared<std::vector<bool>>();

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 400, [] {}, [&host] { return host.clickMasteringButton ("Load latest mixdown"); },
                        "latest mixdown button unavailable", {}, kSettleBoundMs });
    steps->push_back ({ 600, [&ctx, &engine, onMix, registration]
    {
        ctx.expect (onMix(), "latest mixdown did not load the session mix");
        ctx.expect (engine.isAudioCallbackRegistered(), "audio callback was not registered before the export");
        engine.observeAudioRegistrationForScenario ([registration] (bool attached) { registration->push_back (attached); });
    } });
    for (const auto& attempt : attempts)
    {
        steps->push_back ({ 300, [] {}, [&host] { return host.clickMasteringButton ("Export master..."); },
                            "export button unavailable", {}, kSettleBoundMs });
        steps->push_back ({ 200, [] {},
            [&host] { return host.clickContextMenuItem ("WAV 24-bit \xe2\x80\x94 session rate"); }, "archive preset unavailable" });
        steps->push_back ({ 200, [&host, &ctx, typed = attempt.typed]
        {
            ctx.expect (host.focusFileName(), "export file browser unavailable");
            typeReplacing (host, typed);
        } });
        steps->push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Save"); },
                            "export destination was not accepted", {}, kSettleBoundMs });
        steps->push_back ({ 300, [&host, &ctx, onMix, registration, mix, mixBytes, attempt]
        {
            const auto what = "Export master onto '" + attempt.typed + "'";
            const auto expected = "File is the loaded mix\nThis file is the mix the master is rendered from:\n\n    "
                                + attempt.shownName + "\n\nExporting over it would destroy the mix, so nothing was "
                                  "exported and nothing was changed. Choose another name for the master.";
            ctx.expect (host.modalText() == expected, what + " was not refused; top modal '" + host.modalText() + "'");
            ctx.expect (host.confirmationText().empty(), what + " asked to replace the mix");
            ctx.expect (! host.renderRunning() && registration->empty(), what + " started a render");
            ctx.expect (fileBytes (mix) == mixBytes, what + " changed the mix");
            ctx.expect (onMix(), what + " moved the mastering player off the mix");
            ctx.expect (host.clickModalButton (host.confirmationText().empty() ? "OK" : "Cancel"),
                        what + ": the top modal has no way out");
        } });
        steps->push_back ({ 150, [&host, &ctx, attempt]
        { ctx.expect (host.modalStackEmpty(), "OK after refusing '" + attempt.typed + "' left '" + host.modalText() + "' up"); } });
    }
    steps->push_back ({ 100, [&host, &ctx, mix, mixStamp]
    {
        std::error_code error;
        ctx.expect (fs::last_write_time (mix, error) == mixStamp, "the refused exports touched the mix");
        ctx.expect (host.clickMasteringButton ("Play"), "Play is unavailable");
    } });
    steps->push_back ({ 200, [&host, &ctx, &player, onMix]
    {
        ctx.expect (onMix() && player.isPlaying() && player.getPlayhead() > 0, "the mix does not play after the refusals");
        ctx.expect (host.clickMasteringButton ("Stop"), "Stop is unavailable");
    } });
    runSteps (ctx, steps, [&ctx, &player, registration]
    {
        ctx.expect (! player.isPlaying(), "Stop did not stop the mix");
        ctx.expect (registration->empty(), "a refused export detached the audio callback");
        ctx.complete (ctx.verdict());
    });
    return std::nullopt;
}

const ScenarioRegistrar masterExportOntoMixRefused { Scenario {
    "gui.master_export_onto_mix_refused", { "gui", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasterExportOntoMixRefused (host, ctx); }
} };

// Opens a saved session whose track 1 holds a ten-minute MIDI region, so it
// reads clean and a mixdown of it is still rendering when a quit comes.
bool openLongSession (GuiHost& host, ScenarioContext& ctx, const std::filesystem::path& sessionJson)
{
    auto& session = ctx.session();
    MidiRegion region;
    region.lengthInSamples = static_cast<std::int64_t> (ctx.engine().getCurrentSampleRate() * 600.0);
    region.lengthInTicks = 576000;
    session.track (0).mode.store ((int) Track::Mode::Midi);
    session.track (0).midiRegions.publish (
        std::make_unique<std::vector<MidiRegion>> (std::vector<MidiRegion> { region }));
    std::filesystem::create_directories (sessionJson.parent_path());
    return SessionSerializer::save (session, sessionJson) && host.openSession (sessionJson)
        && currentSessionDirectory (session) == sessionJson.parent_path();
}

// A quit while a mixdown renders cancels the render the way its Cancel does,
// and asks about the unsaved changes only once the worker has stopped: every
// step of a quit stops the transport or detaches audio, which the worker owns
// until then.
std::optional<ScenarioResult> runQuitCancelsMixdown (GuiHost& host, ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    if (! transport.isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and no modal");
    if (engine.getCurrentSampleRate() <= 0.0)
        return ScenarioResult::skip ("requires a positive engine sample rate");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    keepStage (host, ctx);
    ctx.cleanup ([&host, &session, &engine, originalDir, restore]
    {
        engine.stop();
        drainModals (host);
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
    });
    const auto mix = ctx.tempDir() / "Mix" / "session.json";
    if (! openLongSession (host, ctx, mix))
        return ScenarioResult::fail ("could not open the session to mix down");
    const auto mixdown = mix.parent_path() / "mixdown.wav";
    const std::string earlierMix = "an earlier mix, kept byte for byte";
    if (! dusk::fs::writeStringToFile (mixdown, earlierMix))
        return ScenarioResult::fail ("could not lay out the earlier mix");
    auto& fader = session.track (0).strip.faderDb;
    fader.store (fader.load() - 3.0f);
    const auto isQuitPrompt = [&host] { return host.modalText().rfind ("Save changes before quitting?", 0) == 0; };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 200, [&host, &ctx]
    {
        host.startMixdown();
        ctx.expect (host.mixdownRunning(), "the mixdown did not start");
    } });
    // The offline render rolls the transport from its worker thread, so the
    // quit waits for it to start rolling; a mixdown that ends first fails the
    // check below.
    steps->push_back ({ 0, [&host, &ctx, &transport, isQuitPrompt]
    {
        if (! ctx.expect (host.mixdownRunning() && transport.isPlaying(),
                          "the mixdown was not rolling the transport when the quit came")
            || ! ctx.expect (host.requestQuit(), "quitting the edited session during a mixdown did not go ahead"))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        ctx.expect (! isQuitPrompt(), "the quit asked while the mixdown was still rendering");
    },
    [&host, &transport] { return ! host.mixdownRunning() || transport.isPlaying(); },
    "the mixdown never rolled the transport" });
    steps->push_back ({ 0, [&host, &ctx, &engine, mixdown, earlierMix]
    {
        ctx.expect (! host.mixdownRunning(), "the quit asked before the mixdown had stopped");
        ctx.expect (engine.isAudioCallbackRegistered() && ! host.engineDetached(),
                    "the cancelled mixdown did not hand the audio callback back");
        ctx.expect (fileBytes (mixdown) == earlierMix, "the cancelled mixdown changed the earlier mixdown.wav");
        ctx.expect (unfinishedRendersIn (mixdown.parent_path()) == 0, "the cancelled mixdown left its render behind");
        ctx.expect (host.clickModalButton ("Cancel"), "the quit prompt did not offer Cancel");
    },
    isQuitPrompt, "the quit never asked after cancelling the mixdown" });
    // The prompt's Cancel acts a message-loop turn after the press, so a
    // second press could run it twice; the step only waits.
    steps->push_back ({ 0, [] {}, [isQuitPrompt] { return ! isQuitPrompt(); },
                       "Cancel did not close the quit prompt" });
    pushCancelledMixdownCloseSteps (host, *steps, false);
    steps->push_back ({ 0, [] {}, [&host] { return host.autosaveRunning(); },
                       "cancelling the quit left autosave stopped" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar quitCancelsMixdown { Scenario {
    "gui.quit_cancels_running_mixdown", { "gui", "session", "bounce" }, Needs::Engine | Needs::Gui,
    {}, {}, 90000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runQuitCancelsMixdown (host, ctx); }
} };

// For the bb-quit-during-mixdown leg only: Cmd+Q on a saved session while a
// mixdown renders, which ends the process, so it never reports and the leg
// reads the shutdown markers and the exit status instead. It registers no
// cleanup, because the scenario leaves its shutdown state for the quit path.
std::optional<ScenarioResult> runQuitDuringMixdown (GuiHost& host, ScenarioContext& ctx)
{
    auto& transport = ctx.engine().getTransport();
    if (ctx.engine().getCurrentSampleRate() <= 0.0)
        return ScenarioResult::skip ("requires a positive engine sample rate");
    if (! openLongSession (host, ctx, ctx.tempDir() / "Mix" / "session.json"))
        return ScenarioResult::fail ("could not open the session to mix down");

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 200, [&host, &ctx]
    {
        host.startMixdown();
        ctx.expect (host.mixdownRunning(), "the mixdown did not start");
    } });
    steps->push_back ({ 300, [&host, &ctx, &transport]
    {
        if (! ctx.expect (host.mixdownRunning() && transport.isPlaying(),
                          "the mixdown was not rolling the transport when the quit came"))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        ctx.expect (host.pressPeerKey (commandChord ('q'), 'q'), "the window did not handle Cmd+Q");
    } });
    runSteps (ctx, steps, [] {});
    return std::nullopt;
}

const ScenarioRegistrar quitDuringMixdown { Scenario {
    "gui.quit_during_mixdown", { "helper" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runQuitDuringMixdown (host, ctx); }
} };

// Mixdown replaces mixdown.wav only when it finishes. The Mastering player
// holding the session's mix lets go of it while the render runs. A cancelled
// one leaves the file byte for byte, and the player, the waveform and the page
// have it back once it is closed. A Bounce... that replaces the mix lets go of
// it the same way and loads the new render, with nothing holding the old one. One
// that replaces another name of the mix's file leaves the mix, and loads that again.
std::optional<ScenarioResult> runMixdownCancelReleasesMix (GuiHost& host, ScenarioContext& ctx)
{
    namespace fs = std::filesystem;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& player = engine.getMasteringPlayer();
    if (! engine.getTransport().isStopped() || player.isPlaying() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and mastering player and no modal");
    if (engine.getCurrentSampleRate() <= 0.0)
        return ScenarioResult::skip ("requires a positive engine sample rate");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    keepStage (host, ctx);
    ctx.cleanup ([&host, &session, &engine, originalDir, restore]
    {
        engine.stop();
        drainModals (host);
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
        host.refreshMasteringSource();
    });

    const auto folder = ctx.tempDir() / "Mix session";
    const auto mix = folder / "mixdown.wav";
    fs::create_directories (folder);
    static constexpr int kMixFrames = 48000;
    if (! writeSilence (mix, kMixFrames)) return ScenarioResult::fail ("could not write the mix");
    const auto mixBytes = fileBytes (mix);
    session.mastering().sourceFile = juce::File (mix.u8string().c_str());
    session.uiStage.store ((int) AudioEngine::Stage::Mastering);
    if (! openLongSession (host, ctx, folder / "session.json"))
        return ScenarioResult::fail ("could not open the session to mix down");

    const auto same = [] (const fs::path& a, const fs::path& b)
    {
        std::error_code ignored;
        return ! a.empty() && fs::weakly_canonical (a, ignored) == fs::weakly_canonical (b, ignored);
    };
    const auto held = [&player] { return player.getLoadedFile(); };
    if (! same (held(), mix)) return ScenarioResult::fail ("the session did not open with its mix loaded");

    // One second of session, so the bounce finishes on its own.
    const auto bounceOver = [&host, &ctx, &engine, &session, &player, same, held, mix]
                            (const std::string& name, std::function<bool (std::int64_t)> isItsLength, std::function<void()> then)
    {
        MidiRegion region;
        region.lengthInSamples = static_cast<std::int64_t> (engine.getCurrentSampleRate());
        region.lengthInTicks = 960;
        session.track (0).midiRegions.publish (
            std::make_unique<std::vector<MidiRegion>> (std::vector<MidiRegion> { region }));
        auto bounce = std::make_shared<std::vector<Step>>();
        bounce->push_back ({ 200, [&host, &ctx]
        { ctx.expect (host.pressPeerKey (commandChord ('b'), 'b'), "the window did not handle Cmd+B"); } });
        bounce->push_back ({ 700, [&host, &ctx, name]
        {
            if (! ctx.expect (host.focusFileName(), "Cmd+B showed '" + host.modalText() + "', not the bounce browser"))
                return;
            typeReplacing (host, name);
            ctx.expect (host.clickModalButton ("Save"), "the bounce browser has no Save button");
        } });
        bounce->push_back ({ 500, [] {}, [&host] { return host.clickModalButton ("Replace"); },
                             "a bounce over " + name + ".wav did not ask to replace it", {}, kSettleBoundMs });
        bounce->push_back ({ 100, [&ctx, &player, name]
        { ctx.expect (! player.isLoaded(), "the bounce over " + name + " started with the mastering player still holding the mix"); } });
        runSteps (ctx, bounce, [&host, &ctx, &player, same, held, mix, name, isItsLength, then]
        {
            ctx.waitUntil ([&host] { return host.clickModalButton ("Close"); }, 20000,
                           [&host, &ctx, &player, same, held, mix, name, isItsLength, then]
            {
                ctx.later (300, [&host, &ctx, &player, same, held, mix, name, isItsLength, then]
                {
                    ctx.expect (player.isLoaded() && same (held(), mix),
                                "the bounce over " + name + " left the mastering player holding '" + held().string() + "'");
                    ctx.expect (isItsLength (player.getLengthSamples()),
                                "after the bounce over " + name + " the mastering player holds a mix of "
                                    + std::to_string (player.getLengthSamples()) + " samples");
                    ctx.expect (deletedHandlesInProcess (mix) == 0, "the mix the bounce replaced is still open");
                    const auto line = mix.filename().string() + "  (" + mix.parent_path().filename().string() + "/)";
                    ctx.expect (host.masteringSourceText() == line,
                                "after the bounce the page reads '" + host.masteringSourceText() + "', not '" + line + "'");
                    ctx.expect (same (host.masteringWaveformFile(), mix),
                                "after the bounce the waveform shows '" + host.masteringWaveformFile().string() + "'");
                    then();
                });
            }, "the bounce over " + name + ".wav did not finish with a Close button");
        });
    };
    const auto bounceOverMix = [&ctx, bounceOver]
    {
        bounceOver ("mixdown", [] (std::int64_t length) { return length > kMixFrames; }, [&ctx] { ctx.complete (ctx.verdict()); });
    };
    const auto bounceOverItsOtherName = [&ctx, bounceOver, bounceOverMix, mix, mixBytes]
    {
        std::error_code error;
        fs::create_hard_link (mix, mix.parent_path() / "linked.wav", error);
        if (! ctx.expect (! error, "could not give the mix another name: " + error.message()))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        bounceOver ("linked", [] (std::int64_t length) { return length == kMixFrames; }, [&ctx, bounceOverMix, mix, mixBytes]
        {
            ctx.expect (fileBytes (mix) == mixBytes, "a bounce over another name of the mix changed the mix");
            ctx.expect (fileBytes (mix.parent_path() / "linked.wav") != mixBytes, "the bounce over linked.wav did not replace it");
            bounceOverMix();
        });
    };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 200, [&host, &ctx, &player, mix]
    {
        host.switchToStage (GuiHost::Stage::Mixing);
        host.startMixdown();
        ctx.expect (host.mixdownRunning(), "the mixdown did not start");
        ctx.expect (! player.isLoaded(), "the mixdown started with the mastering player still holding mixdown.wav");
    } });
    steps->push_back ({ 300, [&host, &ctx]
    {
        ctx.expect (host.mixdownRunning(), "the mixdown stopped before it was cancelled");
        ctx.expect (host.clickModalButton ("Cancel"), "the mixdown did not offer Cancel");
    } });
    runSteps (ctx, steps, [&host, &ctx, &session, &player, same, held, mix, mixBytes, bounceOverItsOtherName]
    {
        ctx.waitUntil ([&host] { return ! host.mixdownRunning(); }, 5000,
                       [&host, &ctx, &session, &player, same, held, mix, mixBytes, bounceOverItsOtherName]
        {
            ctx.later (200, [&host, &ctx, &session, &player, same, held, mix, mixBytes, bounceOverItsOtherName]
            {
                ctx.expect (host.clickModalButton ("Close"), "the cancelled mixdown did not offer Close");
                ctx.later (300, [&host, &ctx, &session, &player, same, held, mix, mixBytes, bounceOverItsOtherName]
                {
                    ctx.expect (host.modalStackEmpty(), "the cancelled mixdown left '" + host.modalText() + "' up");
                    ctx.expect (fileBytes (mix) == mixBytes, "the cancelled mixdown changed mixdown.wav");
                    ctx.expect (unfinishedRendersIn (mix.parent_path()) == 0, "the cancelled mixdown left its render behind");
                    ctx.expect (player.isLoaded() && same (held(), mix) && player.getLengthSamples() == kMixFrames,
                                "after the cancelled mixdown the mastering player holds '" + held().string() + "'");
                    const auto named = fs::u8path (session.mastering().sourceFile.getFullPathName().toStdString());
                    ctx.expect (same (named, mix), "the session no longer names its mix: '" + named.string() + "'");
                    const auto line = mix.filename().string() + "  (" + mix.parent_path().filename().string() + "/)";
                    ctx.expect (host.masteringSourceText() == line,
                                "the page reads '" + host.masteringSourceText() + "', not '" + line + "'");
                    ctx.expect (same (host.masteringWaveformFile(), mix),
                                "the waveform shows '" + host.masteringWaveformFile().string() + "'");
                    bounceOverItsOtherName();
                });
            });
        }, "the mixdown did not cancel");
    });
    return std::nullopt;
}

const ScenarioRegistrar mixdownCancelReleasesMix { Scenario {
    "gui.mixdown_cancel_releases_mastering_mix", { "gui", "bounce", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 40000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMixdownCancelReleasesMix (host, ctx); }
} };

// A stem loaded as the mix is one of the files Bounce stems... writes over. The
// player lets go of it while the render runs and has it back when the bounce is
// closed: the same bytes after a cancel, the new stem after a finished one.
std::optional<ScenarioResult> runBounceStemsReleasesMix (GuiHost& host, ScenarioContext& ctx)
{
    namespace fs = std::filesystem;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& player = engine.getMasteringPlayer();
    if (! engine.getTransport().isStopped() || player.isPlaying() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and mastering player and no modal");
    if (engine.getCurrentSampleRate() <= 0.0)
        return ScenarioResult::skip ("requires a positive engine sample rate");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    keepStage (host, ctx);
    ctx.cleanup ([&host, &session, &engine, originalDir, restore]
    {
        engine.stop();
        drainModals (host);
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
        host.refreshMasteringSource();
    });

    const auto folder = ctx.tempDir() / "Stems session";
    const auto base = folder / "stems" / "stems.wav";
    const auto stem = folder / "stems" / "stems_01_Kick.wav";
    fs::create_directories (stem.parent_path());
    static constexpr int kStemFrames = 48000;
    if (! writeSilence (stem, kStemFrames)) return ScenarioResult::fail ("could not write the stem");
    const auto stemBytes = fileBytes (stem);
    session.track (0).name = "Kick";
    session.mastering().sourceFile = juce::File (stem.u8string().c_str());
    session.uiStage.store ((int) AudioEngine::Stage::Mastering);
    if (! openLongSession (host, ctx, folder / "session.json"))
        return ScenarioResult::fail ("could not open the session to bounce");

    const auto same = [] (const fs::path& a, const fs::path& b)
    {
        std::error_code ignored;
        return ! a.empty() && fs::weakly_canonical (a, ignored) == fs::weakly_canonical (b, ignored);
    };
    const auto held = [&player] { return player.getLoadedFile(); };
    if (! same (held(), stem)) return ScenarioResult::fail ("the session did not open with the stem loaded");

    // The first bounce has ten minutes to render and is still going when it is
    // checked. The second has one second plus the tail, which a fast machine
    // renders before any check can catch it running, so that one is judged by
    // the file it leaves for the player instead.
    const auto openStemsPrompt = [&host, &ctx, base, folder] (std::vector<Step>& into, bool switchSession = false)
    {
        into.push_back ({ 200, [&host, &ctx]
        {
            host.switchToStage (GuiHost::Stage::Mixing);
            ctx.expect (host.clickFileMenu(), "the File menu is unavailable");
        } });
        into.push_back ({ 150, [] {}, [&host] { return host.clickContextMenuItem ("Bounce stems..."); },
                          "the File menu has no Bounce stems...", {}, kSettleBoundMs });
        into.push_back ({ 700, [&host, &ctx, base, folder, switchSession]
        {
            if (! ctx.expect (host.focusFileName(), "Bounce stems... showed '" + host.modalText() + "', not its browser"))
                return;
            typeReplacing (host, base.string());
            if (switchSession)
                ctx.expect (host.openSession (folder / "session.json"), "no session opened while naming the stems");
            ctx.expect (host.clickModalButton ("Save"), "the stems browser has no Save button");
        } });
    };
    const auto bounceStems = [&host, &ctx, &player, openStemsPrompt] (std::vector<Step>& into, bool longRender)
    {
        openStemsPrompt (into);
        into.push_back ({ 500, [] {}, [&host] { return host.clickModalButton ("Overwrite"); },
                          "a stems bounce over the loaded stem did not ask to overwrite it", {}, kSettleBoundMs });
        into.push_back ({ 100, [&host, &ctx, &player, longRender]
        {
            if (longRender)
                ctx.expect (host.renderRunning(), "the stems bounce did not start");
            ctx.expect (! player.isLoaded(), "the stems bounce started with the mastering player still holding the stem");
        } });
    };

    const auto bounceOverStem = [&host, &ctx, &engine, &session, &player, same, held, stem, bounceStems]
    {
        MidiRegion region;
        region.lengthInSamples = static_cast<std::int64_t> (engine.getCurrentSampleRate());
        region.lengthInTicks = 960;
        session.track (0).midiRegions.publish (
            std::make_unique<std::vector<MidiRegion>> (std::vector<MidiRegion> { region }));
        auto bounce = std::make_shared<std::vector<Step>>();
        bounceStems (*bounce, false);
        runSteps (ctx, bounce, [&host, &ctx, &player, same, held, stem]
        {
            ctx.waitUntil ([&host] { return host.clickModalButton ("Close"); }, 20000, [&host, &ctx, &player, same, held, stem]
            {
                ctx.later (300, [&host, &ctx, &player, same, held, stem]
                {
                    ctx.expect (player.isLoaded() && same (held(), stem),
                                "the finished stems bounce left the mastering player holding '" + held().string() + "'");
                    ctx.expect (player.getLengthSamples() > kStemFrames,
                                "the mastering player holds the old stem, not the bounce");
                    ctx.expect (deletedHandlesInProcess (stem) == 0, "the stem the bounce replaced is still open");
                    const auto line = stem.filename().string() + "  (" + stem.parent_path().filename().string() + "/)";
                    ctx.expect (host.masteringSourceText() == line,
                                "after the stems bounce the page reads '" + host.masteringSourceText() + "', not '" + line + "'");
                    ctx.complete (ctx.verdict());
                });
            }, "the stems bounce over the loaded stem did not finish with a Close button");
        });
    };

    // Arming a track from a control surface while the question is up adds its
    // stem to the bounce. That file was not in the list, so it is asked about. So
    // is one that another program changes after it was listed.
    auto steps = std::make_shared<std::vector<Step>>();
    const auto unlisted = folder / "stems" / "stems_02_Bass.wav";
    if (! writeSilence (unlisted, kStemFrames / 2)) return ScenarioResult::fail ("could not write the second stem");
    const auto asksAbout = [&host] (const fs::path& file)
    {
        const auto text = host.confirmationText();
        return std::any_of (text.begin(), text.end(), [&file] (const std::string& line)
        { return line.find (file.filename().string()) != std::string::npos; });
    };
    openStemsPrompt (*steps, true);
    steps->push_back ({ 500, [&host, &ctx, stem, stemBytes]
    {
        if (! ctx.expect (host.modalStackEmpty(), "the previous session's browser started a stem bounce"))
            host.clickModalButton ("Cancel");
        ctx.expect (fileBytes (stem) == stemBytes, "the previous session's browser wrote a stem");
    } });
    openStemsPrompt (*steps);
    steps->push_back ({ 500, [&host, &ctx, &session, asksAbout, stem, unlisted]
    {
        ctx.expect (asksAbout (stem) && ! asksAbout (unlisted),
                    "the first question is '" + host.modalText() + "', not about the loaded stem alone");
        session.track (1).name = "Bass";
        session.track (1).recordArmed.store (true);
        ctx.expect (host.clickModalButton ("Overwrite"), "the first question has no Overwrite button");
    } });
    steps->push_back ({ 300, [&host, &ctx, asksAbout, stem, unlisted]
    {
        ctx.expect (! host.renderRunning(), "a stem that was never listed went into the bounce unasked");
        ctx.expect (asksAbout (stem) && asksAbout (unlisted),
                    "the second question is '" + host.modalText() + "', not about both stems");
        std::error_code failed;
        fs::copy_file (stem, unlisted, fs::copy_options::overwrite_existing, failed);
        ctx.expect (! failed, "could not change the second stem: " + failed.message());
        ctx.expect (host.clickModalButton ("Overwrite"), "the second question has no Overwrite button");
    } });
    steps->push_back ({ 300, [&host, &ctx, &session, &player, asksAbout, stem, stemBytes, unlisted]
    {
        ctx.expect (! host.renderRunning(), "a stem that changed after it was agreed to went into the bounce");
        ctx.expect (asksAbout (stem) && asksAbout (unlisted),
                    "the third question is '" + host.modalText() + "', not about both stems");
        ctx.expect (host.clickModalButton ("Cancel"), "the third question has no Cancel button");
        ctx.expect (fileBytes (unlisted) == stemBytes && fileBytes (stem) == stemBytes,
                    "a stem was written before both were agreed to");
        ctx.expect (player.isLoaded(), "the mastering player let go of its mix for a bounce that never started");
        session.track (1).recordArmed.store (false);
        std::error_code ignored;
        fs::remove (unlisted, ignored);
    } });
    bounceStems (*steps, true);
    steps->push_back ({ 300, [&host, &ctx]
    {
        ctx.expect (host.renderRunning(), "the stems bounce stopped before it was cancelled");
        ctx.expect (host.clickModalButton ("Cancel"), "the stems bounce did not offer Cancel");
    } });
    runSteps (ctx, steps, [&host, &ctx, &session, &player, same, held, stem, stemBytes, bounceOverStem]
    {
        ctx.waitUntil ([&host] { return ! host.renderRunning(); }, 5000,
                       [&host, &ctx, &session, &player, same, held, stem, stemBytes, bounceOverStem]
        {
            ctx.later (200, [&host, &ctx, &session, &player, same, held, stem, stemBytes, bounceOverStem]
            {
                ctx.expect (host.clickModalButton ("Close"), "the cancelled stems bounce did not offer Close");
                ctx.later (300, [&host, &ctx, &session, &player, same, held, stem, stemBytes, bounceOverStem]
                {
                    ctx.expect (host.modalStackEmpty(), "the cancelled stems bounce left '" + host.modalText() + "' up");
                    ctx.expect (fileBytes (stem) == stemBytes, "the cancelled stems bounce changed the stem");
                    ctx.expect (unfinishedRendersIn (stem.parent_path()) == 0,
                                "the cancelled stems bounce left its render behind");
                    ctx.expect (player.isLoaded() && same (held(), stem) && player.getLengthSamples() == kStemFrames,
                                "after the cancelled stems bounce the mastering player holds '" + held().string() + "'");
                    const auto named = fs::u8path (session.mastering().sourceFile.getFullPathName().toStdString());
                    ctx.expect (same (named, stem), "the session no longer names its mix: '" + named.string() + "'");
                    const auto line = stem.filename().string() + "  (" + stem.parent_path().filename().string() + "/)";
                    ctx.expect (host.masteringSourceText() == line,
                                "the page reads '" + host.masteringSourceText() + "', not '" + line + "'");
                    bounceOverStem();
                });
            });
        }, "the stems bounce did not cancel");
    });
    return std::nullopt;
}

const ScenarioRegistrar bounceStemsReleasesMix { Scenario {
    "gui.bounce_stems_releases_mastering_mix", { "gui", "bounce", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 45000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runBounceStemsReleasesMix (host, ctx); }
} };

// A realtime Mixdown refuses to start while the transport rolls. The render
// never opens mixdown.wav, so the Mastering player keeps the mix it holds, and
// where it stood in it, through the refusal and its Close.
std::optional<ScenarioResult> runRefusedMixdownKeepsMix (GuiHost& host, ScenarioContext& ctx)
{
    namespace fs = std::filesystem;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& player = engine.getMasteringPlayer();
    if (! engine.getTransport().isStopped() || player.isPlaying() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and mastering player and no modal");
    if (engine.getCurrentSampleRate() <= 0.0)
        return ScenarioResult::skip ("requires a positive engine sample rate");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    keepStage (host, ctx);
    ctx.cleanup ([&host, &session, &engine, originalDir, restore]
    {
        engine.stop();
        session.auxLane (0).hardwareInserts[0].enabled.store (false);
        drainModals (host);
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
        host.refreshMasteringSource();
    });

    const auto folder = ctx.tempDir() / "Rolling session";
    const auto mix = folder / "mixdown.wav";
    fs::create_directories (folder);
    {
        dusk::audio::WriteSpec spec;
        spec.sampleRate = 48000;
        spec.numChannels = 2;
        auto writer = dusk::audio::FileWriter::create (mix, spec);
        std::vector<float> silence (480000);
        const float* channels[] = { silence.data(), silence.data() };
        if (! writer || ! writer->write (channels, 2, 480000) || ! writer->flush())
            return ScenarioResult::fail ("could not write the mix");
    }
    session.mastering().sourceFile = juce::File (mix.u8string().c_str());
    session.uiStage.store ((int) AudioEngine::Stage::Mastering);
    if (! openLongSession (host, ctx, folder / "session.json"))
        return ScenarioResult::fail ("could not open the session to mix down");
    auto& track = session.track (1);
    auto& strip = engine.getChannelStrip (1);
    auto& lane = engine.getAuxLaneStrip (0);
    auto& auxInsert = session.auxLane (0).hardwareInserts[0];
    std::string error;
    engine.suspendProcessing();
    const bool loaded = strip.loadBuiltin ("dusk.builtin.utility", error)
                     && lane.loadBuiltin (0, "dusk.builtin.utility", error);
    engine.resumeProcessing();
    if (! loaded) return ScenarioResult::fail ("could not load Utility: " + error);

    track.recordArmed.store (true);
    track.hardwareInsert.enabled.store (true);
    strip.insertMode.store (ChannelStrip::kInsertHardware);
    ctx.expect (BounceEngine::anyHardwareInsertActive (engine),
                "an active track hardware insert did not warn");
    strip.insertMode.store (ChannelStrip::kInsertPlugin);
    ctx.expect (! BounceEngine::anyHardwareInsertActive (engine),
                "switching the track back to Utility still warned about hardware");
    track.hardwareInsert.enabled.store (false);
    track.recordArmed.store (false);
    auxInsert.enabled.store (true);
    lane.insertMode[0].store (AuxLaneStrip::kInsertHardware);
    ctx.expect (BounceEngine::anyHardwareInsertActive (engine),
                "an active aux hardware insert did not warn");
    lane.insertMode[0].store (AuxLaneStrip::kInsertPlugin);
    ctx.expect (! BounceEngine::anyHardwareInsertActive (engine),
                "switching the aux back to Utility still warned about hardware");
    lane.insertMode[0].store (AuxLaneStrip::kInsertHardware);

    const auto held = [&player] { return player.getLoadedFile(); };
    const auto holdsMix = [held, mix]
    {
        std::error_code ignored;
        return fs::weakly_canonical (held(), ignored) == fs::weakly_canonical (mix, ignored);
    };
    if (! holdsMix()) return ScenarioResult::fail ("the session did not open with its mix loaded");
    static constexpr std::int64_t kStart = 96000;

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 200, [&host, &engine, &player]
    {
        player.setPlayhead (kStart);
        host.switchToStage (GuiHost::Stage::Mixing);
        engine.play();
    } });
    steps->push_back ({ 300, [&host, &ctx, &engine]
    {
        ctx.expect (engine.getTransport().isPlaying(), "the transport did not start");
        host.startMixdown();
    } });
    steps->push_back ({ 300, [] {}, [&host] { return host.clickModalButton ("Realtime"); },
                        "Mixdown with a hardware insert did not offer Realtime", {}, kSettleBoundMs });
    steps->push_back ({ 300, [&host, &ctx, &engine, &player, held, holdsMix]
    {
        ctx.expect (! host.renderRunning(), "the realtime mixdown started with the transport rolling");
        ctx.expect (engine.getTransport().isPlaying(), "the refused mixdown stopped the transport");
        ctx.expect (player.isLoaded() && holdsMix(), "the refused mixdown let go of the mix: the player holds '"
                                                         + held().string() + "'");
        ctx.expect (host.clickModalButton ("Close"), "the refused mixdown did not offer Close");
    } });
    steps->push_back ({ 300, [&host, &ctx, &engine, &player, held, holdsMix]
    {
        engine.stop();
        ctx.expect (host.modalStackEmpty(), "closing the refused mixdown left '" + host.modalText() + "' up");
        ctx.expect (player.isLoaded() && holdsMix(), "after the refused mixdown the player holds '" + held().string() + "'");
        ctx.expect (player.getPlayhead() == kStart,
                    "the refused mixdown moved the mix's playhead to " + std::to_string (player.getPlayhead()));
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar refusedMixdownKeepsMix { Scenario {
    "gui.refused_mixdown_keeps_mastering_mix", { "gui", "bounce", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 20000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runRefusedMixdownKeepsMix (host, ctx); }
} };

// A master export reads the Mastering player and owns the audio callback until
// it stops, and its modal covers only the Mastering page, so the menus stay
// live under it. Save, Save as... and a session switch are each refused with
// a status line, leaving the session file, the folder and the mix as they were.
std::optional<ScenarioResult> runSaveRefusedDuringExport (GuiHost& host, ScenarioContext& ctx)
{
    namespace fs = std::filesystem;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& player = engine.getMasteringPlayer();
    if (! engine.getTransport().isStopped() || player.isPlaying() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and mastering player and no modal");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    keepStage (host, ctx);
    ctx.cleanup ([&host, &session, &engine, originalDir, restore]
    {
        drainModals (host);
        engine.setRenderOversamplingOverride (0);
        engine.reattachAudioCallback();
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
        host.refreshMasteringSource();
    });

    // An hour, so the export is still rendering through every refusal on the
    // fastest host; mono at 4 kHz keeps the file near 29 MB.
    static constexpr int kRate = 4000;
    static constexpr std::int64_t kFrames = (std::int64_t) kRate * 3600;
    const auto folder = ctx.tempDir() / "Export session";
    const auto mix = folder / "mixdown.wav";
    const auto other = ctx.tempDir() / "Other session" / "session.json";
    fs::create_directories (folder);
    fs::create_directories (other.parent_path());
    {
        auto writer = dusk::audio::FileWriter::create (mix, { (double) kRate, 1, 16 });
        std::vector<float> silence (kRate);
        const float* channels[] = { silence.data() };
        bool written = writer != nullptr;
        for (std::int64_t frame = 0; written && frame < kFrames; frame += kRate)
            written = writer->write (channels, 1, kRate);
        if (! written || ! writer->flush())
            return ScenarioResult::fail ("could not write the mix");
    }
    {
        auto saved = std::make_unique<Session>();
        applySessionDirectory (*saved, folder);
        saved->uiStage.store ((int) AudioEngine::Stage::Mastering);
        saved->mastering().sourceFile = juce::File (mix.u8string().c_str());
        if (! SessionSerializer::save (*saved, folder / "session.json"))
            return ScenarioResult::fail ("could not write the session");
        saved->mastering().sourceFile = juce::File();
        applySessionDirectory (*saved, other.parent_path());
        if (! SessionSerializer::save (*saved, other))
            return ScenarioResult::fail ("could not write the other session");
    }
    reopenSavedSession (host, folder / "session.json");
    if (currentSessionDirectory (session) != folder || ! player.isLoaded())
        return ScenarioResult::fail ("could not open the session with its mix");
    auto& fader = session.track (0).strip.faderDb;
    fader.store (fader.load() - 3.0f);
    const auto savedJson = fileBytes (folder / "session.json");
    const auto output = ctx.tempDir() / "Master.wav";
    const auto held = [&player] { return player.getLoadedFile().u8string(); };
    const auto heldAtStart = held();

    const auto refused = [&host, &ctx, &session, &player, held, heldAtStart, folder, savedJson]
                         (const std::string& status, const std::string& what)
    {
        ctx.expect (host.statusMessage() == status,
                    what + " during the export read '" + host.statusMessage() + "', not '" + status + "'");
        ctx.expect (host.renderRunning(), what + " stopped the export");
        ctx.expect (currentSessionDirectory (session) == folder,
                    what + " moved the session to '" + currentSessionDirectory (session).string() + "'");
        ctx.expect (fileBytes (folder / "session.json") == savedJson, what + " during the export wrote session.json");
        ctx.expect (player.isLoaded() && held() == heldAtStart,
                    what + " during the export moved the mastering player to '" + held() + "'");
    };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 300, [] {}, [&host] { return host.clickMasteringButton ("Export master..."); },
                        "export button unavailable", {}, kSettleBoundMs });
    steps->push_back ({ 200, [] {},
        [&host] { return host.clickContextMenuItem ("WAV 24-bit \xe2\x80\x94 session rate"); }, "archive preset unavailable" });
    steps->push_back ({ 200, [&host, &ctx, output]
    {
        ctx.expect (host.focusFileName(), "export file browser unavailable");
        typeReplacing (host, output.string());
    } });
    steps->push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Save"); },
                        "export destination was not accepted", {}, kSettleBoundMs });
    steps->push_back ({ 150, [&host, &ctx]
    {
        ctx.expect (host.renderRunning(), "the export did not start");
        ctx.expect (host.clickStage (GuiHost::Stage::Mixing), "the MIXING tab was unavailable");
    } });
    steps->push_back ({ 100, [&host, &ctx]
    {
        ctx.expect (host.stageViewMatches (GuiHost::Stage::Mastering), "a blocked stage change moved the selected tab");
        ctx.expect (host.renderRunning(), "the stage click interrupted the export");
        ctx.expect (host.clickFileMenu(), "the File menu is unavailable during the export");
    } });
    steps->push_back ({ 150, [] {}, [&host] { return host.clickContextMenuItem ("Save"); },
                        "the File menu has no Save", {}, kSettleBoundMs });
    steps->push_back ({ 100, [refused]
    { refused ("Session not saved: finish or cancel the render first", "File > Save"); } });
    steps->push_back ({ 50, [&host, other] { host.requestSessionSwitch (other); } });
    steps->push_back ({ 100, [&host, &ctx, refused]
    {
        refused ("Session not switched: finish or cancel the master export first", "A session switch");
        ctx.expect (host.clickFileMenu(), "the File menu is unavailable during the export");
    } });
    steps->push_back ({ 150, [] {}, [&host] { return host.clickContextMenuItem ("Save as..."); },
                        "the File menu has no Save as...", {}, kSettleBoundMs });
    steps->push_back ({ 100, [&host, &ctx, refused]
    {
        refused ("Session not saved: finish or cancel the render first", "File > Save as...");
        ctx.expect (host.clickFileMenu(), "the File menu is unavailable during the export");
    } });
    steps->push_back ({ 150, [] {}, [&host] { return host.clickContextMenuItem ("Clean out unreferenced files..."); },
                        "the File menu has no Clean out", {}, kSettleBoundMs });
    steps->push_back ({ 100, [refused]
    { refused ("Nothing cleaned out: finish or cancel the render first", "File > Clean out unreferenced files..."); } });
    // A second render would close the mix this one reads and move the engine
    // from under it.
    for (const auto& [item, refusal] : { std::pair { "Mixdown", "Mixdown not started" },
                                         std::pair { "Bounce...", "Bounce not started" },
                                         std::pair { "Bounce stems...", "Stem bounce not started" } })
    {
        steps->push_back ({ 50, [&host, &ctx]
        { ctx.expect (host.clickFileMenu(), "the File menu is unavailable during the export"); } });
        steps->push_back ({ 150, [] {}, [&host, item = std::string (item)] { return host.clickContextMenuItem (item); },
                            std::string ("the File menu has no ") + item, {}, kSettleBoundMs });
        steps->push_back ({ 100, [&host, &ctx, refused, item = std::string (item), refusal = std::string (refusal)]
        {
            refused (refusal + ": finish or cancel the render first", "File > " + item);
            ctx.expect (host.hostedRenderCount() == 1, "File > " + item + " put a second render beside the export");
        } });
    }
    steps->push_back ({ 50, [&host] { host.pressPeerKey (commandChord ('Z'), 'z'); } });
    steps->push_back ({ 100, [refused] { refused ("Nothing undone: finish or cancel the render first", "Undo"); } });
    // The export plays the mastering player: no transport key may stop or move it.
    for (const auto& [name, key, text] : { std::tuple { "Space", "spacebar", ' ' }, std::tuple { "Home", "home", '\0' },
                                           std::tuple { "Period", ".", '.' }, std::tuple { "R", "R", 'r' } })
        for (const bool atPeer : { true, false })
        {
            auto from = std::make_shared<std::int64_t>();
            steps->push_back ({ 50, [&host, &player, from, atPeer, key = std::string (key), text = text]
            {
                *from = player.getPlayhead();
                if (atPeer) host.pressPeerKey (key, text);
                else        host.pressKey (key, text);
            } });
            steps->push_back ({ 100, [&host, &ctx, &engine, &player, from, name = std::string (name)]
            {
                ctx.expect (player.isPlaying() && player.getPlayhead() > *from && host.renderRunning(),
                            name + " stopped or moved what the export plays");
                ctx.expect (engine.getTransport().isStopped(), name + " rolled the transport during the export");
            } });
        }
    steps->push_back ({ 50, [&host, &ctx]
    { ctx.expect (host.clickModalButton ("Cancel"), "the export did not offer Cancel"); } });
    runSteps (ctx, steps, [&host, &ctx, &engine]
    {
        ctx.waitUntil ([&host] { return ! host.renderRunning(); }, 5000, [&host, &ctx, &engine]
        {
            ctx.later (200, [&host, &ctx, &engine]
            {
                ctx.expect (host.clickModalButton ("Close"), "the cancelled export did not offer Close");
                ctx.expect (engine.isAudioCallbackRegistered(), "the cancelled export did not hand the audio callback back");
                ctx.waitUntil ([&host] { return host.modalStackEmpty() && host.hostedRenderCount() == 0; },
                               3000, [&ctx] { ctx.complete (ctx.verdict()); },
                               "Close left the export dialog or its render registered");
            });
        }, "the export did not cancel");
    });
    return std::nullopt;
}

const ScenarioRegistrar saveRefusedDuringExport { Scenario {
    "gui.save_refused_during_master_export", { "gui", "mastering", "session" }, Needs::Engine | Needs::Gui,
    {}, {}, 20000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runSaveRefusedDuringExport (host, ctx); }
} };

// A session switch while a render runs is refused and the status bar names the
// render. Bounce..., Bounce stems... and a track's FREEZE each run and are
// cancelled in turn; every refusal leaves the session and the render running.
std::optional<ScenarioResult> runSwitchRefusedNamesRender (GuiHost& host, ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and no modal");
    if (engine.getCurrentSampleRate() <= 0.0)
        return ScenarioResult::skip ("requires a positive engine sample rate");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    keepStage (host, ctx);
    ctx.cleanup ([&host, &session, &engine, originalDir, restore]
    {
        engine.stop();
        drainModals (host);
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
        host.refreshMasteringSource();
    });

    const auto folder = ctx.tempDir() / "Render session";
    const auto other = ctx.tempDir() / "Other session" / "session.json";
    std::filesystem::create_directories (other.parent_path());
    {
        auto blank = std::make_unique<Session>();
        applySessionDirectory (*blank, other.parent_path());
        if (! SessionSerializer::save (*blank, other))
            return ScenarioResult::fail ("could not write the other session");
    }
    if (! openLongSession (host, ctx, folder / "session.json"))
        return ScenarioResult::fail ("could not open the session to render");

    struct Leg
    {
        std::string render;
        std::function<void (std::vector<Step>&)> start;
    };
    auto legs = std::make_shared<std::vector<Leg>>();
    legs->push_back ({ "bounce", [&host, &ctx] (std::vector<Step>& into)
    {
        into.push_back ({ 300, [&host, &ctx]
        {
            host.switchToStage (GuiHost::Stage::Mixing);
            ctx.expect (host.pressPeerKey (commandChord ('b'), 'b'), "the window did not handle Cmd+B");
        } });
        into.push_back ({ 700, [&host, &ctx]
        {
            ctx.expect (host.modalText().rfind ("Bounce master mix", 0) == 0,
                        "Cmd+B showed '" + host.modalText() + "' rather than the bounce browser");
            ctx.expect (host.clickModalButton ("Save"), "the bounce browser has no Save button");
        } });
    } });
    legs->push_back ({ "stem bounce", [&host, &ctx, folder] (std::vector<Step>& into)
    {
        into.push_back ({ 300, [&host, &ctx]
        {
            host.switchToStage (GuiHost::Stage::Mixing);
            ctx.expect (host.clickFileMenu(), "the File menu is unavailable");
        } });
        into.push_back ({ 150, [] {}, [&host] { return host.clickContextMenuItem ("Bounce stems..."); },
                          "the File menu has no Bounce stems...", {}, kSettleBoundMs });
        into.push_back ({ 700, [&host, &ctx, folder]
        {
            if (! ctx.expect (host.focusFileName(), "Bounce stems... showed '" + host.modalText() + "', not its browser"))
                return;
            typeReplacing (host, (folder / "stems" / "stems.wav").string());
            ctx.expect (host.clickModalButton ("Save"), "the stems browser has no Save button");
        } });
    } });
    legs->push_back ({ "freeze", [&host, &ctx] (std::vector<Step>& into)
    {
        into.push_back ({ 300, [&host] { host.switchToStage (GuiHost::Stage::Recording); } });
        into.push_back ({ 300, [] {},
                          [&host]
                          { return host.clickStripControl (GuiHost::StripKind::Channel, 0, "print", 1, false); },
                          "track 1 has no FREEZE button to click", {}, kSettleBoundMs });
    } });

    auto runLeg = std::make_shared<std::function<void (std::size_t)>>();
    std::weak_ptr<std::function<void (std::size_t)>> weakRun = runLeg;
    *runLeg = [&host, &ctx, &session, legs, folder, other, weakRun] (std::size_t index)
    {
        if (index >= legs->size())
        {
            ctx.complete (ctx.verdict());
            return;
        }
        const auto render = (*legs)[index].render;
        auto steps = std::make_shared<std::vector<Step>>();
        steps->push_back ({ 0, [&session]
        {
            auto& fader = session.track (0).strip.faderDb;
            fader.store (fader.load() - 1.0f);
        } });
        (*legs)[index].start (*steps);
        // The fader move above dirties the session, and the autosave timer may
        // write it before the render starts, which is allowed. Clear that file
        // in the step that starts the render, where no timer tick can come in
        // between, so the check below sees only what was written during it.
        auto& startsRender = steps->back();
        startsRender.run = [run = std::move (startsRender.run), folder]
        {
            std::error_code ignored;
            std::filesystem::remove (folder / "session.json.autosave", ignored);
            run();
        };
        steps->push_back ({ 300, [&host, &ctx, folder, render]
        {
            ctx.expect (host.renderRunning(), "the " + render + " did not start");
            host.autosaveTick();
            ctx.expect (! std::filesystem::exists (folder / "session.json.autosave"),
                        "autosave captured the " + render + " worker's temporary session state");
        } });
        steps->push_back ({ 50, [&host, other] { host.requestSessionSwitch (other); } });
        steps->push_back ({ 100, [&host, &ctx, &session, folder, render]
        {
            const auto want = "Session not switched: finish or cancel the " + render + " first";
            ctx.expect (host.statusMessage() == want,
                        "a session switch during the " + render + " read '" + host.statusMessage() + "', not '" + want + "'");
            ctx.expect (currentSessionDirectory (session) == folder, "the session switched during the " + render);
            ctx.expect (host.renderRunning(), "the refused session switch stopped the " + render);
            ctx.expect (render == "freeze" ? host.panelClick ("freeze", "cancel") : host.clickModalButton ("Cancel"),
                        "the " + render + " did not offer Cancel");
        } });
        auto self = weakRun.lock();
        runSteps (ctx, steps, [&host, &ctx, render, index, self]
        {
            ctx.waitUntil ([&host] { return ! host.renderRunning(); }, 5000, [&host, &ctx, render, index, self]
            {
                ctx.later (200, [&host, &ctx, render, index, self]
                {
                    ctx.expect (render == "freeze" ? host.panelClick ("freeze", "close") : host.clickModalButton ("Close"),
                                "the cancelled " + render + " did not offer Close");
                    ctx.later (300, [&host, &ctx, render, index, self]
                    {
                        ctx.expect (host.modalStackEmpty(), "the cancelled " + render + " left '" + host.modalText() + "' up");
                        (*self) (index + 1);
                    });
                });
            }, "the " + render + " did not cancel");
        });
    };
    (*runLeg) (0);
    return std::nullopt;
}

const ScenarioRegistrar switchRefusedNamesRender { Scenario {
    "gui.session_switch_names_the_render", { "gui", "session", "bounce" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runSwitchRefusedNamesRender (host, ctx); }
} };


std::optional<ScenarioResult> runMixdownHandoff (GuiHost& host, ScenarioContext& ctx)
{
    auto& player = ctx.engine().getMasteringPlayer();
    auto& track = ctx.session().track (0);
    if (! ctx.expect (! player.isLoaded(), "the fixture already has a mastering source")) return ctx.verdict();
    const auto& scratch = ctx.tempDir();
    if (scratch.empty()) return ScenarioResult::fail ("could not make the scratch folder");
    const auto folder = scratch / "session";
    std::error_code error;
    if (! std::filesystem::create_directory (folder, error)) return ScenarioResult::fail ("could not make the mixdown folder");
    const auto originalDir = currentSessionDirectory (ctx.session());
    ctx.keep (track.mode);
    keepStage (host, ctx);
    ctx.cleanup ([&host, &ctx, &track, &player, originalDir, regions = track.regions,
                  source = ctx.session().mastering().sourceFile]
    {
        player.stop();
        player.unloadFile();
        ctx.session().mastering().sourceFile = source;
        track.regions = regions;
        applySessionDirectory (ctx.session(), originalDir);
        host.refreshMasteringSource();
    });
    ctx.cleanupOnceSettled ([&host] { return ! host.mixdownRunning(); }, 5000, "the mixdown was still stopping");
    ctx.cleanup ([&host] { drainModals (host); });
    applySessionDirectory (ctx.session(), folder);
    if (! std::filesystem::equivalent (currentSessionDirectory (ctx.session()), folder, error))
        return ScenarioResult::fail ("Mixdown would write outside the fixture");
    const auto input = folder / "bounce-source.wav";
    auto writer = dusk::audio::FileWriter::create (input, { 48000.0, 1, 24 });
    if (! ctx.expect (writer != nullptr, "could not create the bounce fixture")) return ctx.verdict();
    std::vector<float> silence (4800, 0.0f);
    const float* channels[] { silence.data() };
    if (! ctx.expect (writer->write (channels, 1, 4800), "could not write the bounce fixture")) return ctx.verdict();
    writer.reset();
    AudioRegion region;
    region.file = juce::File (input.u8string().c_str());
    region.lengthInSamples = 4800;
    track.regions = { region };
    track.mode.store ((int) Track::Mode::Mono);
    // The last Mixdown's file, which the next one replaces without a question.
    const auto earlier = folder / "mixdown.wav";
    if (! dusk::fs::writeStringToFile (earlier, "the last mixdown"))
        return ScenarioResult::fail ("could not write an earlier mixdown.wav");
    host.switchToStage (GuiHost::Stage::Mixing);
    host.startMixdown();
    ctx.waitUntil ([&host] { return host.clickModalButton ("Close"); }, 30000,
        [&host, &ctx, &player, folder]
        {
            ctx.waitUntil ([&host, &player]
            { return host.stageViewMatches (GuiHost::Stage::Mastering) && player.isLoaded(); }, 5000,
                [&host, &ctx, &player, folder]
                {
                    std::error_code unknown;
                    if (! ctx.expect (std::filesystem::equivalent (currentSessionDirectory (ctx.session()), folder, unknown),
                                      "the session moved out of the fixture during Mixdown"))
                    {
                        ctx.complete (ctx.verdict());
                        return;
                    }
                    const auto expected = ctx.session().getSessionDirectory().getChildFile ("mixdown.wav");
                    ctx.expect (player.getLoadedFile() == std::filesystem::u8path (expected.getFullPathName().toStdString()),
                                "Mastering loaded a different file than mixdown.wav");
                    ctx.expect (ctx.session().mastering().sourceFile == expected, "the session did not retain the mixdown source");
                    auto reader = dusk::audio::FileReader::open (expected.getFullPathName().toStdString());
                    if (ctx.expect (reader != nullptr, "Mixdown did not write a readable WAV in the session folder"))
                    {
                        ctx.expect (reader->info().numChannels == 2 && reader->info().bitsPerSample == 24,
                                    "Mixdown did not write stereo 24-bit audio");
                        ctx.expect (reader->info().numFrames >= 4800, "Mixdown truncated the session");
                    }
                    const auto fallback = expected.getSiblingFile ("bounce.wav");
                    if (! ctx.expect (! fallback.existsAsFile(), "the fixture already has a fallback bounce"))
                    {
                        ctx.complete (ctx.verdict());
                        return;
                    }
                    auto steps = std::make_shared<std::vector<Step>>();
                    steps->push_back ({ 100, [&host, &ctx, &player, expected, fallback]
                    {
                        player.unloadFile();
                        ctx.expect (expected.moveFileTo (fallback), "could not prepare the fallback-only fixture");
                        ctx.expect (host.clickMasteringButton ("Load latest mixdown"), "Load latest mixdown is unavailable");
                    } });
                    steps->push_back ({ 200, [&ctx, &player, fallback]
                    {
                        ctx.expect (player.isLoaded() && player.getLoadedFile() == std::filesystem::u8path (fallback.getFullPathName().toStdString()),
                                    "Load latest mixdown did not fall back to bounce.wav");
                        ctx.expect (ctx.session().mastering().sourceFile == fallback,
                                    "the session did not retain the fallback source");
                    } });
                    steps->push_back ({ 100, [&host, &ctx, &player, expected, fallback]
                    {
                        player.unloadFile();
                        ctx.expect (fallback.copyFileTo (expected), "could not prepare both mix candidates");
                        ctx.expect (host.clickMasteringButton ("Load latest mixdown"), "Load latest mixdown is unavailable");
                    } });
                    steps->push_back ({ 200, [&ctx, &player, expected]
                    {
                        ctx.expect (player.isLoaded() && player.getLoadedFile() == std::filesystem::u8path (expected.getFullPathName().toStdString()),
                                    "Load latest mixdown did not prefer mixdown.wav over bounce.wav");
                        ctx.expect (ctx.session().mastering().sourceFile == expected,
                                    "the session did not retain the preferred source");
                    } });
                    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
                }, "closing the completed Mixdown did not load Mastering");
        }, "Mixdown did not expose its completion Close button");
    return std::nullopt;
}

const ScenarioRegistrar mixdownHandoff { Scenario {
    "gui.mixdown_handoff", { "gui", "bounce" }, Needs::Engine | Needs::Gui,
    {}, {}, 40000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMixdownHandoff (host, ctx); }
} };

// Cmd+B opens the bounce browser in the session folder. Its default name
// renders a stereo 24-bit WAV there at the session rate; a name ending in .mp3
// renders an MP3.
std::optional<ScenarioResult> runBounceKeyFormats (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and no modal");
    const auto rate = engine.getCurrentSampleRate();
    if (rate <= 0.0) return ScenarioResult::skip ("requires a positive engine sample rate");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save session");
    ctx.cleanup ([&host, &engine, &session, originalDir, restore]
    {
        drainModals (host);
        engine.setRenderOversamplingOverride (0);
        engine.reattachAudioCallback();
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
    });
    // An empty session, so each render is the tail alone.
    const auto folder = ctx.tempDir() / "Bounce session";
    std::filesystem::create_directories (folder);
    if (! SessionSerializer::save (*std::make_unique<Session>(), folder / "session.json"))
        return ScenarioResult::fail ("could not write the empty session");
    reopenSavedSession (host, folder / "session.json");
    if (currentSessionDirectory (session) != folder)
        return ScenarioResult::fail ("could not open the empty session");

    const auto wav = folder / "bounce.wav";
   #if DUSKSTUDIO_HAS_LAME
    const auto mp3 = folder / "Mix.mp3";
   #else
    // Without the encoder a typed .mp3 falls back to WAV.
    const auto mp3 = folder / "Mix.wav";
   #endif
    const auto shortcut = [&host, &ctx]
    { ctx.expect (host.pressPeerKey (commandChord ('b'), 'b'), "the window did not handle Cmd+B"); };
    // An empty name keeps the one the browser offers.
    const auto name = [&host, &ctx] (const std::string& typed)
    {
        if (! ctx.expect (host.modalText().rfind ("Bounce master mix", 0) == 0,
                          "Cmd+B showed '" + host.modalText() + "' rather than the bounce browser"))
            return;
        if (! typed.empty())
        {
            if (! ctx.expect (host.focusFileName(), "the bounce browser has no name field")) return;
            typeReplacing (host, typed);
        }
        ctx.expect (host.clickModalButton ("Save"), "the bounce browser has no Save button");
    };
    const auto rendered = [&host, &ctx] (std::function<void()> then)
    {
        ctx.waitUntil ([&host] { return host.clickModalButton ("Close"); }, 20000, std::move (then),
                       "the bounce did not finish with a Close button");
    };

    auto first = std::make_shared<std::vector<Step>>();
    first->push_back ({ 300, shortcut });
    first->push_back ({ 700, [name] { name (""); } });
    runSteps (ctx, first, [&ctx, shortcut, name, rendered, wav, mp3, rate]
    {
        rendered ([&ctx, shortcut, name, rendered, wav, mp3, rate]
        {
            auto reader = dusk::audio::FileReader::open (wav);
            if (ctx.expect (reader != nullptr, "the default bounce left no readable bounce.wav in the session folder"))
            {
                const auto& info = reader->info();
                ctx.expect (info.numChannels == 2 && info.bitsPerSample == 24
                                && std::abs (info.sampleRate - rate) < 0.5 && info.numFrames > 0,
                            "bounce.wav is " + std::to_string (info.numChannels) + " channels of "
                                + std::to_string (info.bitsPerSample) + "-bit at " + std::to_string (info.sampleRate)
                                + " Hz, not stereo 24-bit at " + std::to_string (rate));
            }
            auto second = std::make_shared<std::vector<Step>>();
            second->push_back ({ 400, shortcut });
            second->push_back ({ 700, [name] { name ("Mix.mp3"); } });
            runSteps (ctx, second, [&ctx, rendered, mp3]
            {
                rendered ([&ctx, mp3]
                {
                   #if DUSKSTUDIO_HAS_LAME
                    std::ifstream in (mp3, std::ios::binary);
                    unsigned char head[3] {};
                    in.read (reinterpret_cast<char*> (head), 3);
                    const bool id3 = in.gcount() == 3 && head[0] == 'I' && head[1] == 'D' && head[2] == '3';
                    const bool frameSync = in.gcount() >= 2 && head[0] == 0xFF && (head[1] & 0xE0) == 0xE0;
                    ctx.expect (id3 || frameSync, "Mix.mp3 is missing from the session folder or is not an MP3 stream");
                    ctx.expect (! std::filesystem::exists (mp3.parent_path() / "Mix.wav"),
                                "naming the bounce .mp3 also wrote a WAV");
                   #else
                    auto reader = dusk::audio::FileReader::open (mp3);
                    ctx.expect (reader != nullptr && reader->info().bitsPerSample == 24,
                                "a .mp3 name without the encoder did not fall back to a 24-bit Mix.wav");
                   #endif
                    ctx.complete (ctx.verdict());
                });
            });
        });
    });
    return std::nullopt;
}

const ScenarioRegistrar bounceKeyFormats { Scenario {
    "gui.bounce_key_format_by_extension", { "gui", "bounce", "keyboard" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runBounceKeyFormats (host, ctx); }
} };

// The bounce browser never saves under a folder's name. Save on the name of a
// folder opens it, Save with the name box empty does nothing, and a name typed
// in that folder bounces into it.
std::optional<ScenarioResult> runBounceFolderName (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and no modal");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save session");
    ctx.cleanup ([&host, &engine, &session, originalDir, restore]
    {
        drainModals (host);
        engine.setRenderOversamplingOverride (0);
        engine.reattachAudioCallback();
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
    });
    const auto folder = ctx.tempDir() / "Bounce session";
    const auto mixes = folder / "Mixes";
    std::filesystem::create_directories (mixes);
    if (! SessionSerializer::save (*std::make_unique<Session>(), folder / "session.json"))
        return ScenarioResult::fail ("could not write the empty session");
    reopenSavedSession (host, folder / "session.json");
    if (currentSessionDirectory (session) != folder)
        return ScenarioResult::fail ("could not open the empty session");

    const auto browserUp = [&host, &ctx] (const std::string& after)
    {
        return ctx.expect (host.modalText().rfind ("Bounce master mix", 0) == 0,
                           after + " left '" + host.modalText() + "' up rather than the bounce browser");
    };
    const auto noFolderNamedFile = [&ctx, folder, mixes] (const std::string& after)
    {
        for (const auto& wrong : { folder / "Mixes.wav", mixes / "Mixes.wav", ctx.tempDir() / "Bounce session.wav" })
            ctx.expect (! std::filesystem::exists (wrong), after + " wrote " + wrong.string());
    };
    const auto save = [&host, &ctx] (const std::string& typed)
    {
        if (! ctx.expect (host.focusFileName(), "the bounce browser has no name field")) return;
        typeReplacing (host, typed);
        if (typed.empty()) host.pressPeerKey ("backspace", '\b');
        ctx.expect (host.clickModalButton ("Save"), "the bounce browser has no Save button");
    };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.pressPeerKey (commandChord ('b'), 'b'), "the window did not handle Cmd+B"); } });
    steps->push_back ({ 700, [browserUp, save] { if (browserUp ("Cmd+B")) save ("Mixes"); } });
    steps->push_back ({ 500, [browserUp, noFolderNamedFile, save]
    {
        noFolderNamedFile ("Save on a folder's name");
        if (browserUp ("Save on a folder's name")) save ("");
    } });
    steps->push_back ({ 500, [browserUp, noFolderNamedFile, save]
    {
        noFolderNamedFile ("Save with an empty name");
        if (browserUp ("Save with an empty name")) save ("Inner");
    } });
    runSteps (ctx, steps, [&host, &ctx, mixes, noFolderNamedFile]
    {
        ctx.waitUntil ([&host] { return host.clickModalButton ("Close"); }, 20000, [&ctx, mixes, noFolderNamedFile]
        {
            ctx.expect (std::filesystem::exists (mixes / "Inner.wav"),
                        "a name typed after Save opened Mixes did not bounce into Mixes");
            noFolderNamedFile ("the bounce");
            ctx.complete (ctx.verdict());
        }, "the bounce did not finish with a Close button");
    });
    return std::nullopt;
}

const ScenarioRegistrar bounceFolderName { Scenario {
    "gui.bounce_folder_name_opens_folder", { "gui", "bounce" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runBounceFolderName (host, ctx); }
} };

// A bounce onto a file that is already there asks first, about the name the
// bounce really writes rather than the one typed: Cancel leaves the file as it
// was, and Replace bounces over it.
std::optional<ScenarioResult> runBounceReplaceConfirm (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and no modal");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save session");
    ctx.cleanup ([&host, &engine, &session, originalDir, restore]
    {
        drainModals (host);
        engine.setRenderOversamplingOverride (0);
        engine.reattachAudioCallback();
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
    });
    const auto folder = ctx.tempDir() / "Bounce session";
    std::filesystem::create_directories (folder);
    if (! SessionSerializer::save (*std::make_unique<Session>(), folder / "session.json"))
        return ScenarioResult::fail ("could not write the empty session");
    reopenSavedSession (host, folder / "session.json");
    if (currentSessionDirectory (session) != folder)
        return ScenarioResult::fail ("could not open the empty session");

    const auto existing = folder / "Mix.wav";
    std::ofstream (existing, std::ios::binary) << "not a bounce";
    const auto before = fileBytes (existing);
    std::error_code error;
    const auto stamped = std::filesystem::last_write_time (existing, error);
    if (error || before.empty()) return ScenarioResult::fail ("could not write the file to replace");

    const auto bounceAsMix = [&host, &ctx]
    { ctx.expect (host.pressPeerKey (commandChord ('b'), 'b'), "the window did not handle Cmd+B"); };
    const auto name = [&host, &ctx, folder] (const std::string& how, bool switchSession = false)
    {
        if (! ctx.expect (host.modalText().rfind ("Bounce master mix", 0) == 0,
                          how + ": Cmd+B showed '" + host.modalText() + "' rather than the bounce browser")
            || ! ctx.expect (host.focusFileName(), how + ": the bounce browser has no name field"))
            return;
        typeReplacing (host, "Mix");
        if (switchSession)
            ctx.expect (host.openSession (folder / "session.json"), "no session opened while naming the bounce");
        ctx.expect (host.clickModalButton ("Save"), how + ": the bounce browser has no Save button");
    };
    const auto answer = [&host, &ctx] (const std::string& how, const std::string& button)
    {
        ctx.expect (host.confirmationText() == std::vector<std::string> {
                        "Replace file?", "This file already exists and will be replaced:\n\nMix.wav\n\nContinue?" },
                    how + ": a bounce named Mix over Mix.wav did not ask first; top modal '" + host.modalText() + "'");
        ctx.expect (host.clickModalButton (button), how + ": the replace prompt has no " + button + " button");
    };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 300, bounceAsMix });
    steps->push_back ({ 700, [name] { name ("Session switch", true); } });
    steps->push_back ({ 500, [&host, &ctx, existing, before]
    {
        if (! ctx.expect (host.modalStackEmpty(), "the previous session's browser started a bounce"))
            host.clickModalButton ("Cancel");
        ctx.expect (fileBytes (existing) == before, "the previous session's browser wrote Mix.wav");
    } });
    steps->push_back ({ 300, bounceAsMix });
    steps->push_back ({ 700, [name] { name ("Cancel"); } });
    steps->push_back ({ 500, [answer] { answer ("Cancel", "Cancel"); } });
    steps->push_back ({ 500, [&host, &ctx, existing, before, stamped, bounceAsMix]
    {
        ctx.expect (host.modalStackEmpty(), "Cancel in the replace prompt left '" + host.modalText() + "' up");
        std::error_code ignored;
        ctx.expect (fileBytes (existing) == before && std::filesystem::last_write_time (existing, ignored) == stamped,
                    "Cancel in the replace prompt still wrote Mix.wav");
        bounceAsMix();
    } });
    steps->push_back ({ 700, [name] { name ("Replace"); } });
    steps->push_back ({ 500, [answer] { answer ("Replace", "Replace"); } });
    runSteps (ctx, steps, [&host, &ctx, existing]
    {
        ctx.waitUntil ([&host] { return host.clickModalButton ("Close"); }, 20000, [&ctx, existing]
        {
            auto reader = dusk::audio::FileReader::open (existing);
            ctx.expect (reader != nullptr && reader->info().numChannels == 2 && reader->info().numFrames > 0,
                        "Replace did not bounce over Mix.wav");
            ctx.complete (ctx.verdict());
        }, "the bounce after Replace did not finish with a Close button");
    });
    return std::nullopt;
}

const ScenarioRegistrar bounceReplaceConfirm { Scenario {
    "gui.bounce_replace_confirm", { "gui", "bounce", "messages" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runBounceReplaceConfirm (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
