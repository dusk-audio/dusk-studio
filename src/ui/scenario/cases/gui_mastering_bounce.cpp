#include "../GuiScenarioSupport.h"
#include "../../../engine/audiofile/FileWriter.h"
#include "../../../engine/audiofile/FileReader.h"
#include "../../../session/SessionSerializer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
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

// Windows refuses to rename a file this process still has open.
bool renameSucceeds (const std::filesystem::path& from, const std::filesystem::path& to)
{
    std::error_code ec;
    std::filesystem::rename (from, to, ec);
    return ! ec;
}

bool widenMasteringWindow (GuiHost& host, ScenarioContext& ctx)
{
    const auto size = host.mainWindowSize();
    if (size.size() < 2) return false;
    ctx.cleanup ([&host, size] { host.resizeMainWindow (size[0], size[1]); });
    return host.resizeMainWindow (std::max (1440, size[0]), std::max (900, size[1]));
}

std::optional<ScenarioResult> runMasteringTargets (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& meters = ctx.session().mastering();
    if (! engine.getTransport().isStopped() || engine.getMasteringPlayer().isPlaying())
        return ScenarioResult::skip ("requires stopped transport and mastering player");
    const auto originalStage = engine.getStage();
    const auto originalTarget = meters.targetPresetIndex.load();
    const auto originalIntegrated = meters.meterIntegratedLufs.load();
    const auto originalPeak = meters.meterTruePeakDb.load();
    host.switchToStage (GuiHost::Stage::Mastering);
    engine.suspendProcessing();
    const auto originalScale = static_cast<float> (host.uiScale());
    ctx.cleanup ([&host, &engine, &meters, originalStage, originalTarget, originalIntegrated, originalPeak, originalScale]
    {
        drainModals (host);
        host.restoreUiScale (originalScale);
        host.restoreMasteringTarget (originalTarget);
        meters.targetPresetIndex.store (originalTarget);
        meters.meterIntegratedLufs.store (originalIntegrated);
        meters.meterTruePeakDb.store (originalPeak);
        engine.resumeProcessing();
        host.switchToStage (guiStage (originalStage));
    });
    const std::array<const char*, 4> names { "Off", "Spotify / YouTube / Tidal", "Apple Music", "Broadcast (EBU R128)" };
    const std::array<float, 4> targets { 0.0f, -14.0f, -16.0f, -23.0f };
    // The picker opens a message-loop turn after the click, the choice reaches
    // the session through the combo's asynchronous change notification, and the
    // readings are recoloured on the view's timer, so each check waits for the
    // state it reads rather than for a fixed time.
    auto steps = std::make_shared<std::vector<Step>>();
    // The page rounds the picker's place at the UI scale, and the view watches that
    // place to move an open list along.
    auto opened = std::make_shared<int> (0);
    for (const float scale : { 0.8f, 1.2f })
    {
        steps->push_back ({ 0, [&host, scale] { host.restoreUiScale (scale); } });
        steps->push_back ({ 200, [&host, &ctx, opened]
        {
            *opened = host.contextMenusOpened();
            ctx.expect (host.clickMasteringTarget(), "the mastering target picker is not on screen");
        }, [&host] { return host.modalStackEmpty(); }, "the previous target picker never closed" });
        steps->push_back ({ 0, [] {}, [&host] { return ! host.modalStackEmpty(); },
                            "the mastering target picker did not open", [&host] { host.clickMasteringTarget(); } });
        steps->push_back ({ 150, [&host, &ctx, opened, scale]
        {
            ctx.expect (host.contextMenusOpened() == *opened + 1,
                        "one click opened the target picker " + std::to_string (host.contextMenusOpened() - *opened)
                            + " times at a UI scale of " + std::to_string (scale));
            drainModals (host);
        } });
    }
    steps->push_back ({ 0, [&host, originalScale] { host.restoreUiScale (originalScale); } });
    for (int index = 0; index < (int) names.size(); ++index)
    {
        const float listHeight = 8.0f + 26.0f * static_cast<float> (names.size());
        const auto rowClick = [&host, index, listHeight]
        { return host.clickModalAt (0.5f, (4.0f + 26.0f * (static_cast<float> (index) + 0.5f)) / listHeight); };
        const std::string name = names[(std::size_t) index];
        steps->push_back ({ 100, [&host, &ctx]
        { ctx.expect (host.clickMasteringTarget(), "the mastering target picker is not on screen"); },
        [&host] { return host.modalStackEmpty(); }, "the previous target picker never closed" });
        // While the picker is still to open, the combo ignores a second click.
        steps->push_back ({ 0, [&ctx, rowClick]
        { ctx.expect (rowClick(), "mastering target row did not receive a click"); },
        [&host] { return ! host.modalStackEmpty(); }, "the mastering target picker did not open",
        [&host] { host.clickMasteringTarget(); } });
        // A picked row closes the picker at once, so one still up missed the
        // click and takes the same row again.
        steps->push_back ({ 0, [&host, &ctx, &meters, name, index]
        {
            ctx.expect (meters.targetPresetIndex.load() == index, "target picker expected " + std::to_string (index) + " but selected " + std::to_string (meters.targetPresetIndex.load()));
            ctx.expect (host.masteringTargetText().find (name) == 0,
                        "target picker label differs from selected platform: " + host.masteringTargetText());
        },
        [&host, &meters, name, index]
        {
            return host.modalStackEmpty() && meters.targetPresetIndex.load() == index
                && host.masteringTargetText().find (name) == 0;
        },
        "the target picker did not select " + name,
        [&host, rowClick] { if (! host.modalStackEmpty()) rowClick(); } });
        for (int band = 0; band < 4; ++band)
        {
            const std::array<float, 4> offsets { 0.5f, 2.0f, 2.1f, -100.0f };
            const float lufs = band == 3 ? -100.0f : targets[(std::size_t) index] + offsets[(std::size_t) band];
            const float truePeak = band == 3 ? -100.0f : band == 0 ? -1.0f : -0.9f;
            steps->push_back ({ 0, [&meters, lufs, truePeak]
            {
                meters.meterIntegratedLufs.store (lufs);
                meters.meterTruePeakDb.store (truePeak);
            } });
            // The view shows and colours a reading on the same tick, so the
            // cells are compared once they show this one; every step's
            // integrated reading differs from the one before it.
            char integratedText[32], peakText[32];
            std::snprintf (integratedText, sizeof (integratedText), "I %6.1f LUFS", lufs);
            std::snprintf (peakText, sizeof (peakText), "TP %5.1f dBTP", truePeak);
            const std::string shownIntegrated = band == 3 ? "I   - LUFS" : integratedText;
            const std::string shownPeak = band == 3 ? "TP - dBTP" : peakText;
            const bool neutral = index == 0 || band == 3;
            const std::array<std::uint32_t, 3> colours { 0xff1a3a1a, 0xff3a3a1a, 0xff3a1a1a };
            const std::uint32_t integrated = neutral ? 0xff1a2228 : colours[(std::size_t) band];
            const std::uint32_t peak = neutral ? 0xff121214 : band == 0 ? 0xff1a3a1a : 0xff3a1a1a;
            const std::string reading = name + " reading band " + std::to_string (band);
            steps->push_back ({ 0, [&host, &ctx, integrated, peak, reading]
            {
                ctx.expect (host.masteringLoudnessColour (false) == integrated,
                            "the integrated loudness colour differs from the target band for " + reading);
                ctx.expect (host.masteringLoudnessColour (true) == peak,
                            "the true-peak colour differs from the platform ceiling for " + reading);
            },
            [&host, shownIntegrated, shownPeak]
            {
                return host.masteringLoudnessText (false) == shownIntegrated
                    && host.masteringLoudnessText (true) == shownPeak;
            },
            "the loudness cells never showed " + reading + " ('" + shownIntegrated + "', '" + shownPeak + "')" });
        }
    }
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar masteringTargets { Scenario {
    "gui.mastering_targets", { "gui", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringTargets (host, ctx); }
} };

std::optional<ScenarioResult> runMasteringComboKeepsPanels (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    if (! engine.getTransport().isStopped() || engine.getMasteringPlayer().isPlaying())
        return ScenarioResult::skip ("requires stopped transport and mastering player");
    if (! host.canEmbedPluginEditors())
        return ScenarioResult::skip ("requires a window the native mastering panels can embed into");
    if (! widenMasteringWindow (host, ctx))
        return ScenarioResult::fail ("could not widen the mastering workspace");
    const auto originalStage = engine.getStage();
    host.switchToStage (GuiHost::Stage::Mastering);
    ctx.cleanup ([&host, originalStage]
    {
        drainModals (host);
        host.switchToStage (guiStage (originalStage));
    });

    // The stage opens its framework children from its own message-loop sync,
    // so the case starts once they are up.
    ctx.waitUntil ([&host]
                   {
                       const int open = host.masteringPanelsOpen();
                       return open < 0 || open == host.masteringPanelsExpected();
                   }, 15000,
                   [&host, &ctx]
    {
        if (host.masteringPanelsOpen() < 0)
        {
            ctx.complete (ScenarioResult::skip ("this build has no native mastering panels"));
            return;
        }
        // The preset list opens inside the compressor's own panel: nothing on the
        // page steps aside for it, Escape closes it, and it opens again.
        auto steps = std::make_shared<std::vector<Step>>();
        const auto click = [&host, &ctx, steps] (const char* what)
        {
            steps->push_back ({ 100, [&host, &ctx, what]
            { ctx.expect (host.masteringPanelPointer ("mastering-comp", "comp_preset", 0.5f, true), std::string ("no preset picker to ") + what); } });
            steps->push_back ({ 60, [&host, &ctx, what]
            { ctx.expect (host.masteringPanelPointer ("mastering-comp", "comp_preset", 0.5f, false), std::string ("no preset picker to ") + what); } });
        };
        const auto listOpen = [&host] { return host.masteringCompCapturesKeyboard(); };
        // The panel reports its picker once it can take a click (see
        // DuskPanelWindow's control hooks); the press waits for that.
        steps->push_back ({ 0, [] {}, [&host]
        { return host.masteringControl ("mastering-comp", "comp_preset").has_value(); },
           "the multiband panel never drew its preset picker" });
        click ("open");
        steps->push_back ({ 200, [&host, &ctx]
        {
            ctx.expect (host.masteringPanelsOpen() == host.masteringPanelsExpected() && host.panelFrames ("mastering-comp").has_value(),
                        "the open preset list took a native mastering panel down");
            ctx.expect (host.pressPeerKey ("escape"), "the preset list did not handle Escape");
        }, listOpen, "the preset picker did not open its list" });
        steps->push_back ({ 0, [] {}, [listOpen] { return ! listOpen(); }, "Escape left the preset list open" });
        click ("reopen");
        steps->push_back ({ 200, [&host, &ctx]
        {
            ctx.expect (host.masteringPanelsOpen() == host.masteringPanelsExpected(), "reopening the preset list took a native panel down");
            ctx.expect (host.pressPeerKey ("escape"), "the reopened preset list did not handle Escape");
        }, [&host, listOpen] { return listOpen() && host.masteringPanelsOpen() == host.masteringPanelsExpected(); },
           "the preset list did not reopen" });
        steps->push_back ({ 100, [&host, &ctx]
        { ctx.expect (host.masteringPanelsOpen() == host.masteringPanelsExpected(), "closing the preset list took a native panel down"); },
            [listOpen] { return ! listOpen(); }, "Escape left the reopened preset list open" });
        runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    },
    "the native mastering panels never opened");
    return std::nullopt;
}

const ScenarioRegistrar masteringComboKeepsPanels { Scenario {
    "gui.mastering_combo_keeps_panels", { "gui", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 25000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringComboKeepsPanels (host, ctx); }
} };

std::optional<ScenarioResult> runMasteringPhasePanel (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& player = engine.getMasteringPlayer();
    auto& params = ctx.session().mastering();
    if (! engine.getTransport().isStopped() || player.isPlaying() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (! host.canEmbedPluginEditors() || host.engineDetached() || ! engine.isAudioCallbackRegistered()
        || engine.getCurrentSampleRate() <= 0.0)
        return ScenarioResult::skip ("requires native panels and a running audio callback");
    if (! widenMasteringWindow (host, ctx))
        return ScenarioResult::fail ("could not widen the mastering workspace");
    const auto originalStage = engine.getStage();
    const auto originalFile = player.getLoadedFile();
    const auto originalSource = params.sourceFile;
    const auto originalPosition = player.getPlayhead();
    const bool originalMono = engine.getMasteringMonoMonitor();
    ctx.cleanup ([&host, &engine, &player, &params, originalStage, originalFile, originalSource, originalPosition, originalMono]
    {
        player.stop();
        host.resetMasteringPhasePanel();
        drainModals (host);
        player.loadFile (originalFile);
        player.setPlayhead (originalPosition);
        params.sourceFile = originalSource;
        engine.setMasteringMonoMonitor (originalMono);
        host.refreshMasteringSource();
        host.switchToStage (guiStage (originalStage));
    });
    ctx.keep (params.phase.bands);
    ctx.keep (params.phase.q);
    ctx.keep (params.phase.averagingMs);
    ctx.keep (params.phase.enabled);
    ctx.keep (params.eqEnabled);
    ctx.keep (params.compEnabled);
    ctx.keep (params.limiterEnabled);
    params.phase.bands.store (4);
    params.phase.q.store (0.25f);
    params.phase.averagingMs.store (50.0f);
    params.phase.enabled.store (true);
    params.eqEnabled.store (false);
    params.compEnabled.store (false);
    params.limiterEnabled.store (false);
    engine.setMasteringMonoMonitor (false);
    const auto source = ctx.tempDir() / "inverted-stereo.wav";
    std::vector<float> left (480000), right (left.size());
    std::uint32_t noise = 0x12345u;
    for (size_t i = 0; i < left.size(); ++i)
    {
        noise = noise * 1664525u + 1013904223u;
        left[i] = ((float) (noise >> 8) / 8388608.0f - 1.0f) * 0.1f;
        right[i] = -left[i];
    }
    dusk::audio::WriteSpec spec;
    spec.sampleRate = 48000.0;
    spec.bitsPerSample = 32;
    auto writer = dusk::audio::FileWriter::create (source, spec);
    const float* channels[] = { left.data(), right.data() };
    if (writer == nullptr || ! writer->write (channels, 2, (std::int64_t) left.size()) || ! writer->flush())
        return ScenarioResult::fail ("could not write the inverted stereo mix");
    writer.reset();
    host.switchToStage (GuiHost::Stage::Mastering);
    if (! host.loadMasteringFile (source)) return ScenarioResult::fail ("could not load the inverted stereo mix");
    ctx.waitUntil ([&host]
    {
        if (host.masteringPanelsOpen() < 0) return true;
        const auto* report = host.masteringPhaseReport();
        return host.masteringPanelsOpen() == host.masteringPanelsExpected() && report != nullptr && report->settings.bands == 4
            && std::abs (report->settings.q - 0.25f) < 1.0e-5f
            && std::abs (report->settings.averagingMs - 50.0f) < 1.0e-3f
            && ! report->broadband.minimumValid && ! report->broadband.flagged;
    }, 15000,
                  [&host, &ctx, &player]
    {
        if (host.masteringPanelsOpen() < 0)
        {
            ctx.complete (ScenarioResult::skip ("this build has no native mastering panels"));
            return;
        }
        if (! ctx.expect (host.clickMasteringButton ("Play"), "Play was unavailable"))
        {
            ctx.complete (ctx.verdict());
            return;
        }
        ctx.waitUntil ([&host]
        {
            const auto* report = host.masteringPhaseReport();
            return report != nullptr && report->frames > 0 && report->broadband.correlationValid
                && report->broadband.correlation < -0.99 && report->broadband.minimumValid
                && report->broadband.flagged;
        }, 15000, [&host, &ctx, &player]
        {
            player.stop();
            auto steps = std::make_shared<std::vector<Step>>();
            steps->push_back ({ 300, [&host] { host.switchToStage (GuiHost::Stage::Mixing); } });
            steps->push_back ({ 200, [&host] { host.switchToStage (GuiHost::Stage::Mastering); },
                               [&host] { return host.masteringPanelsOpen() == 0; }, "mastering children stayed open" });
            steps->push_back ({ 200, [&host, &ctx]
            {
                const auto* report = host.masteringPhaseReport();
                ctx.expect (report != nullptr && report->broadband.minimumValid && report->broadband.flagged
                            && report->broadband.minimumCorrelation < -0.99,
                            "native child recreation lost held phase evidence");
            }, [&host] { return host.masteringPanelsOpen() == host.masteringPanelsExpected(); }, "mastering children did not reopen" });
            const auto click = [&] (std::string control, float position = 0.5f, int modifiers = 0)
            {
                steps->push_back ({ 100, [&host, &ctx, control, position, modifiers]
                { ctx.expect (host.masteringPhasePointer (control, position, true, modifiers), "phase press unavailable: " + control); },
                [&host, control, position] { return host.masteringControl ("mastering-phase", control, position).has_value(); },
                "the Phase panel never showed " + control + " ready for a press" });
                steps->push_back ({ 100, [&host, &ctx, control, position, modifiers]
                { ctx.expect (host.masteringPhasePointer (control, position, false, modifiers), "phase release unavailable: " + control); } });
            };
            click ("mode");
            steps->push_back ({ 100, [&host, &ctx]
            { ctx.expect (host.pressPeerKey ("escape"), "Phase menu did not keep Escape"); },
                               [&host]
            {
               #if defined (__APPLE__)
                if (! host.masteringPhaseHasKeyboard()) return false;
               #endif
                return host.masteringPhaseCapturesKeyboard();
            }, "Phase menu never captured the keyboard" });
            steps->push_back ({ 100, [] {}, [&host] { return ! host.masteringPhaseCapturesKeyboard(); },
                               "Escape left the Phase menu active" });
            click ("mono");
            steps->push_back ({ 100, [&ctx]
            { ctx.expect (ctx.engine().getMasteringMonoMonitor(), "Mono control did not change the live monitor"); } });
            // The header's light switches the module: off, nothing is analysed and
            // the Mono fold lets go and cannot be ticked; held results stay. On
            // again, a fresh analysis starts and Mono stays off.
            auto analysed = std::make_shared<std::uint64_t> (0);
            click ("header");
            steps->push_back ({ 100, [&host, &ctx, analysed]
            {
                ctx.expect (! ctx.session().mastering().phase.enabled.load(), "the PHASE light did not switch the module off");
                ctx.expect (! ctx.engine().getMasteringMonoMonitor(), "switching PHASE off left the Mono fold on");
                const auto* report = host.masteringPhaseReport();
                ctx.expect (report != nullptr && report->broadband.minimumValid && report->broadband.flagged,
                            "switching PHASE off dropped the held phase evidence");
                *analysed = report != nullptr ? (std::uint64_t) report->frames : 0;
            } });
            steps->push_back ({ 600, [&host, &ctx, analysed]
            {
                const auto* report = host.masteringPhaseReport();
                ctx.expect (report != nullptr && (std::uint64_t) report->frames == *analysed,
                            "the analysis went on with PHASE switched off");
            } });
            click ("mono");
            steps->push_back ({ 100, [&ctx]
            { ctx.expect (! ctx.engine().getMasteringMonoMonitor(), "Mono folded the monitor with PHASE off"); } });
            click ("header");
            steps->push_back ({ 100, [&ctx]
            {
                ctx.expect (ctx.session().mastering().phase.enabled.load(), "the PHASE light did not switch the module back on");
                ctx.expect (! ctx.engine().getMasteringMonoMonitor(), "switching PHASE on folded the monitor");
            }, [&host, analysed]
            {
                const auto* report = host.masteringPhaseReport();
                return report != nullptr && (std::uint64_t) report->frames > *analysed;
            }, "the analysis did not start again with PHASE switched on" });
            click ("reset");
            steps->push_back ({ 100, [&host, &ctx]
            {
                const auto* report = host.masteringPhaseReport();
                ctx.expect (report != nullptr && ! report->broadband.minimumValid && ! report->broadband.flagged,
                            "Reset left held phase evidence");
            } });
            const auto enterValue = [&] (const char* control, std::string value)
            {
                click (control, 0.5f, 2);
                steps->push_back ({ 100, [&host, &ctx, value]
                { ctx.expect (host.typeInMasteringPhase (value), "Phase value entry did not accept text"); },
                                   [&host] { return host.masteringPhaseCapturesKeyboard(); },
                                   "Phase value entry never captured the keyboard" });
                steps->push_back ({ 100, [&host, &ctx]
                { ctx.expect (host.pressPeerKey ("return"), "Phase value entry did not keep Return"); } });
            };
            enterValue ("bands", "64");
            enterValue ("q", "8");
            enterValue ("averaging", "5000");
            steps->push_back ({ 200, [&host, &ctx]
            {
                const auto& settings = ctx.session().mastering().phase;
                ctx.expect (settings.bands.load() == 64 && std::abs (settings.q.load() - 8.0f) < 1.0e-5f
                            && std::abs (settings.averagingMs.load() - 5000.0f) < 1.0e-3f,
                            "native Phase controls did not reach their documented upper bounds");
                ctx.expect (host.masteringPanelsOpen() == host.masteringPanelsExpected(), "Phase interaction closed a native module");
            }, [&host]
            {
                const auto* report = host.masteringPhaseReport();
                return report != nullptr && report->settings.bands == 64
                    && std::abs (report->settings.q - 8.0f) < 1.0e-5f
                    && std::abs (report->settings.averagingMs - 5000.0f) < 1.0e-3f;
            }, "the host analyzer did not follow the native settings" });
            click ("q", 0.5f, 2);
            steps->push_back ({ 100, [&host, &ctx]
            {
                // Clear the field's initial selection so Select All must reach it.
                ctx.expect (host.pressPeerKey ("cursor right"), "Q entry did not keep Right");
            }, [&host]
            {
               #if defined (__APPLE__)
                if (! host.masteringPhaseHasKeyboard()) return false;
               #endif
                return host.masteringPhaseCapturesKeyboard();
            }, "Q text entry never captured the keyboard" });
            steps->push_back ({ 100, [&host, &ctx]
            { ctx.expect (host.pressPeerKey (commandChord ('A')), "Q entry did not keep Select All"); } });
            steps->push_back ({ 100, [&host, &ctx]
            { ctx.expect (host.typeInMasteringPhase ("3.5"), "Q entry did not accept text"); } });
            steps->push_back ({ 100, [&host, &ctx]
            { ctx.expect (host.pressPeerKey ("return"), "Q entry did not keep Return"); } });
            steps->push_back ({ 200, [&host, &ctx]
            {
                ctx.expect (std::abs (ctx.session().mastering().phase.q.load() - 3.5f) < 1.0e-5f,
                            "parent-routed Select All and Return did not commit Q text");
                ctx.expect (host.masteringPanelsOpen() == host.masteringPanelsExpected(), "Q entry closed a native module");
            }, [&host] { return ! host.masteringPhaseCapturesKeyboard(); }, "Q entry kept the keyboard after Return" });
            runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
        }, "live mastering never produced a valid negative correlation and sticky warning");
    }, "the native mastering panels never opened");
    return std::nullopt;
}

std::optional<ScenarioResult> runMasteringCompactCover (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    if (! engine.getTransport().isStopped() || engine.getMasteringPlayer().isPlaying() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (! host.canEmbedPluginEditors()) return ScenarioResult::skip ("requires native panel embedding");
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("window limits are unavailable");
    const auto originalStage = engine.getStage();
    host.switchToStage (GuiHost::Stage::Mastering);
    const int originalModule = host.masteringModuleIndex();
    const int originalTarget = ctx.session().mastering().targetPresetIndex.load();
    ctx.cleanup ([&host, size, originalStage, originalModule, originalTarget]
    {
        drainModals (host);
        host.restoreMasteringTarget (originalTarget);
        host.restoreMasteringModule (originalModule);
        host.setMainWindowMinimumWidth (size[2]);
        host.resizeMainWindow (size[0], size[1]);
        host.switchToStage (guiStage (originalStage));
    });
    if (host.masteringPanelsOpen() < 0) return ScenarioResult::skip ("this build has no native mastering panels");
    host.restoreMasteringModule (3);
    if (! host.setMainWindowMinimumWidth (900) || ! host.resizeMainWindow (1040, std::max (900, size[1])))
        return ScenarioResult::fail ("could not request the compact workspace");
    const int wide = std::max (1440, size[0]), height = std::max (900, size[1]);
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 100, [] {}, [&host]
    {
        return host.masteringModuleIndex() == 3 && host.masteringModulePickerShown()
            && host.masteringPanelsOpen() == 1 && host.masteringPhasePointer ("mode", 0.5f, true);
    }, "compact Phase mode control never became ready" });
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.masteringPhasePointer ("mode", 0.5f, false), "Phase mode release is unavailable"); } });
    steps->push_back ({ 100, [] {}, [&host] { return host.masteringPhaseCapturesKeyboard(); },
                       "Phase mode press did not open its menu" });
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.pressPeerKey ("escape"), "Phase menu did not accept Escape"); },
                       [&host] { return host.masteringPhaseCapturesKeyboard() && host.masteringPhaseHasKeyboard(); },
                       "Phase menu never received native keyboard focus" });
    steps->push_back ({ 100, [] {},
                       [&host] { return ! host.masteringPhaseCapturesKeyboard() && host.masteringPhaseHasKeyboard(); },
                       "Escape did not leave keyboard focus on the Phase child" });
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.clickMasteringModulePicker(), "compact module picker is unavailable"); },
                       [&host] { return host.masteringModulePickerShown(); }, "workspace never became compact" });
    // One key a step: a key's release reaches the menu a frame after its press. The
    // first Down highlights the first module, the second the compressor.
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.contextMenuKey ("cursor down"), "compact module Down was unavailable"); },
                       [&host] { return host.contextMenuNative() && host.masteringPanelsOpen() == 1; },
                       "compact module choices never opened with the shown module still drawn" });
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.contextMenuKey ("cursor down"), "compact compressor choice was unavailable"); } });
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.contextMenuKey ("return"), "compact module Return was unavailable"); } });
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.clickMasteringButton ("Load mix..."), "Load mix was unavailable"); },
                       [&host] { return host.masteringModuleIndex() == 1 && host.masteringPanelsOpen() == 1; },
                       "the compact compressor selection did not open its panel alone" });
    steps->push_back ({ 100, [&host, &ctx, wide, height]
    { ctx.expect (host.resizeMainWindow (wide, height), "could not widen beneath the file browser"); },
                       [&host] { return ! host.modalStackEmpty(); }, "the file browser never opened" });
    steps->push_back ({ 400, [&host, &ctx]
    {
        ctx.expect (! host.modalStackEmpty(), "wide resize dismissed the file browser");
        ctx.expect (host.masteringPanelsOpen() == 0, "resizing with zero hide tokens opened native children above the browser");
        ctx.expect (host.pressPeerKey ("escape"), "the file browser did not accept Escape");
    }, [&host]
    {
        return ! host.modalStackEmpty() && ! host.masteringModulePickerShown() && host.masteringPanelsOpen() == 0;
    }, "wide layout did not settle beneath the file browser" });
    steps->push_back ({ 200, [&host, &ctx]
    { ctx.expect (host.clickMasteringButton ("Load mix..."), "second Load mix was unavailable"); },
                       [&host] { return host.modalStackEmpty() && host.masteringPanelsOpen() == host.masteringPanelsExpected(); },
                       "native children did not appear after the cover closed" });
    steps->push_back ({ 100, [&host, &ctx, height]
    { ctx.expect (host.resizeMainWindow (1040, height), "could not narrow beneath the file browser"); },
                       [&host] { return ! host.modalStackEmpty(); }, "the second file browser never opened" });
    steps->push_back ({ 400, [&host, &ctx]
    {
        ctx.expect (! host.modalStackEmpty(), "compact resize dismissed the file browser");
        ctx.expect (host.masteringModulePickerShown() && host.masteringPanelsOpen() == 0,
                    "compact resize reopened a covered child");
        ctx.expect (host.pressPeerKey ("escape"), "the second file browser did not accept Escape");
    }, [&host]
    {
        return ! host.modalStackEmpty() && host.masteringModulePickerShown() && host.masteringPanelsOpen() == 0;
    }, "compact layout did not settle beneath the file browser" });
    steps->push_back ({ 400, [&host, &ctx]
    {
        ctx.expect (host.masteringModuleIndex() == 1 && host.masteringPanelsOpen() == 1,
                    "closing the cover re-showed unselected compact modules");
        ctx.expect (host.clickMasteringModulePicker(), "module picker did not return");
    }, [&host]
    {
        return host.modalStackEmpty() && host.masteringModulePickerShown() && host.masteringPanelsOpen() == 1;
    }, "the second cover never closed in the compact layout" });
    // Up from no highlight wraps to the last module, Phase.
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.contextMenuKey ("cursor up"), "compact Phase choice was unavailable"); },
                       [&host] { return host.contextMenuNative() && host.masteringPanelsOpen() == 1; },
                       "compact module choices never reopened with the shown module still drawn" });
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.contextMenuKey ("return"), "compact Phase Return was unavailable"); } });
    steps->push_back ({ 200, [&host, &ctx]
    { ctx.expect (host.masteringModuleIndex() == 3, "Phase was not selected"); },
                       [&host] { return host.masteringPanelsOpen() == 1; }, "compact Phase child did not open" });
    steps->push_back ({ 100, [&host, &ctx, wide, height]
    { ctx.expect (host.resizeMainWindow (wide, height), "could not restore the wide workspace"); } });
    steps->push_back ({ 200, [&host, &ctx]
    { ctx.expect (host.clickMasteringTarget(), "wide loudness target picker is unavailable"); },
                       [&host]
    {
        return host.modalStackEmpty() && host.masteringPanelsOpen() == host.masteringPanelsExpected()
            && host.masteringPagePoint ("compact-picker").empty() && ! host.masteringPagePoint ("target").empty();
    }, "the wide page and its modules did not return" });
    steps->push_back ({ 300, [&host, &ctx]
    {
        ctx.expect (host.masteringPanelsOpen() == host.masteringPanelsExpected(), "opening the target popup closed a panel");
        ctx.expect (host.contextMenuKey ("cursor up"), "could not highlight the last loudness target");
    }, [&host] { return host.contextMenuNative(); }, "the loudness target popup never opened" });
    steps->push_back ({ 150, [&host, &ctx, height]
    {
        ctx.expect (host.resizeMainWindow (1040, height), "could not narrow beneath the target popup");
    } });
    // Both menu windows have the same tag until the old child finishes closing.
    steps->push_back ({ 400, [&host, &ctx]
    {
        const int topmost = host.panelTopmostAtCentre ("context-menu");
        ctx.expect (topmost == 1 || topmost == -2, "the resized Target list was not topmost ("
                    + std::to_string (topmost) + ")");
        ctx.expect (host.contextMenuKey ("return"), "the resized target popup did not accept Return");
    }, [&host]
    {
        const auto menu = host.modalLayout();
        return host.masteringModulePickerShown() && host.masteringPanelsOpen() == 1
            && host.panelCoverDim ("mastering-phase") > 0.0f && host.contextMenuNative()
            && menu.size() >= 6 && menu[0] >= 0 && menu[1] >= 0 && menu[2] > 0 && menu[3] > 0
            && menu[0] + menu[2] <= menu[4] && menu[1] + menu[3] <= menu[5]
            && host.nativePanelsClosing().empty() && host.panelFrames ("context-menu").value_or (0) > 0;
    }, "the Target list did not settle inside the narrowed window above the dimmed Phase module",
       {}, kSettleBoundMs });
    steps->push_back ({ 200, [&host, &ctx]
    {
        ctx.expect (host.clickMasteringTarget(), "the compact Target list did not reopen");
    }, [&host, &ctx]
    {
        return host.modalStackEmpty() && ctx.session().mastering().targetPresetIndex.load() == 3;
    }, "the Target list lost its keyboard selection during resize" });
    steps->push_back ({ 150, [&host, &ctx]
    {
        ctx.expect (host.contextMenuKey ("escape"), "the target popup did not accept Escape");
    }, [&host] { return host.contextMenuNative(); }, "the compact Target list did not open" });
    steps->push_back ({ 200, [&host, &ctx]
    { ctx.expect (host.masteringModuleIndex() == 3, "the target popup changed the compact selection"); },
                       [&host] { return host.modalStackEmpty() && host.masteringPanelsOpen() == 1; },
                       "the compact Phase child did not return after closing the target popup" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar masteringPhasePanel { Scenario {
    "gui.mastering_phase_panel", { "gui", "mastering", "phase" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000, [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringPhasePanel (host, ctx); }
} };
const ScenarioRegistrar masteringCompactCover { Scenario {
    "gui.mastering_compact_cover", { "gui", "mastering", "phase" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000, [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringCompactCover (host, ctx); }
} };

std::optional<ScenarioResult> runMasteringLoad (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& player = engine.getMasteringPlayer();
    if (! engine.getTransport().isStopped() || player.isPlaying())
        return ScenarioResult::skip ("requires stopped transport and mastering player");
    const auto originalDir = currentSessionDirectory (session);
    const auto originalStage = engine.getStage();
    const auto originalFile = player.getLoadedFile();
    const auto originalPosition = player.getPlayhead();
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    ctx.cleanup ([&host, &session, &player, originalDir, originalStage, originalFile, originalPosition, restore]
    {
        drainModals (host);
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
        player.loadFile (originalFile);
        player.setPlayhead (originalPosition);
        host.refreshMasteringSource();
        host.switchToStage (guiStage (originalStage));
    });
    const auto write = [] (const std::filesystem::path& path, int frames)
    {
        dusk::audio::WriteSpec spec;
        spec.sampleRate = 48000;
        spec.numChannels = 2;
        auto writer = dusk::audio::FileWriter::create (path, spec);
        std::vector<float> silence (static_cast<std::size_t> (frames));
        const float* channels[] = { silence.data(), silence.data() };
        return writer && writer->write (channels, 2, frames) && writer->flush();
    };
    const auto chosen = ctx.tempDir() / "Chosen mix.wav";
    const auto bounce = ctx.tempDir() / "bounce.wav";
    const auto mixdown = ctx.tempDir() / "mixdown.wav";
    if (! write (chosen, 4800) || ! write (bounce, 9600))
        return ScenarioResult::fail ("could not write the mastering load fixtures");
    applySessionDirectory (session, ctx.tempDir());
    host.switchToStage (GuiHost::Stage::Mastering);
    const auto check = [&ctx, &session, &player] (const std::filesystem::path& path, int frames)
    {
        ctx.expect (player.isLoaded(), "mastering player is not loaded");
        ctx.expect (player.getLoadedFile() == path,
                    "mastering player loaded the wrong file");
        ctx.expect (session.mastering().sourceFile.getFullPathName().toStdString() == path.string(),
                    "session did not retain the loaded source path");
        ctx.expect (player.getLengthSamples() == frames, "mastering source length differs from fixture");
        ctx.expect (std::abs (player.getSourceSampleRate() - 48000.0) < 0.01,
                    "mastering source rate differs from fixture");
    };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 200, [] {}, [&host] { return host.clickMasteringButton ("Load mix..."); },
                        "Load mix button is unavailable", {}, kSettleBoundMs });
    steps->push_back ({ 200, [&host, &ctx, chosen]
    {
        ctx.expect (host.focusFileName(), "mastering file browser did not open");
       #if defined (__APPLE__)
        host.pressPeerKey ("command + A", 'a');
       #else
        host.pressPeerKey ("ctrl + A", 'a');
       #endif
        for (const char ch : chosen.string())
            host.pressPeerKey (ch == ' ' ? "Space" : std::string (1, ch), ch);
    } });
    steps->push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Open"); },
                        "Open did not accept the mix path", {}, kSettleBoundMs });
    steps->push_back ({ 600, [&host, &ctx, check, chosen]
    {
        check (chosen, 4800);
        ctx.expect (host.clickMasteringButton ("Load latest mixdown"), "Load latest mixdown button is unavailable");
    } });
    steps->push_back ({ 600, [&host, &ctx, check, write, bounce, mixdown]
    {
        check (bounce, 9600);
        ctx.expect (write (mixdown, 14400), "could not write the preferred mixdown");
        ctx.expect (host.clickMasteringButton ("Load latest mixdown"), "second latest-mixdown click failed");
    } });
    // A pick that won't load turns up as a failed load while the working mix
    // stays where it was and the session keeps naming it, so nothing is left
    // to save. The fixture is too short to play through the pick, so the kept
    // position is what shows it was never reloaded.
    const auto broken = ctx.tempDir() / "broken-mix.wav";
    std::ofstream (broken) << "not audio";
    const auto sessionJson = std::make_shared<std::string>();
    steps->push_back ({ 600, [&host, &ctx, &session, &player, check, mixdown, sessionJson]
    {
        check (mixdown, 14400);
        player.setPlayhead (7200);
        *sessionJson = SessionSerializer::serialize (session).toStdString();
        ctx.expect (host.clickMasteringButton ("Load mix..."), "Load mix button is unavailable");
    } });
    steps->push_back ({ 200, [&host, &ctx, broken]
    {
        ctx.expect (host.focusFileName(), "mastering file browser did not open");
        typeReplacing (host, broken.string());
    } });
    steps->push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Open"); },
                        "Open did not accept the broken mix path", {}, kSettleBoundMs });
    steps->push_back ({ 600, [&host, &ctx, &session, &player, check, broken, mixdown, sessionJson]
    {
        check (mixdown, 14400);
        ctx.expect (player.getPlayhead() == 7200, "a mix that would not load reloaded the working one");
        ctx.expect (SessionSerializer::serialize (session).toStdString() == *sessionJson,
                    "a mix that would not load changed the session");
        const auto line = "Failed to load: " + broken.string();
        ctx.expect (host.masteringSourceText() == line,
                    "a mix that would not load reads '" + host.masteringSourceText() + "', not '" + line + "'");
        ctx.expect (host.masteringWaveformFile() == mixdown,
                    "a mix that would not load took the waveform to '" + host.masteringWaveformFile().string() + "'");
    } });
    steps->push_back ({ 100, [&ctx, &player, chosen, bounce, mixdown]
    {
        // The player and the waveform each open the source; neither may keep a
        // replaced or unloaded one open, or Windows can't rename or delete it.
        ctx.expect (openHandlesInProcess (chosen) + openHandlesInProcess (bounce) == 0,
                    "a replaced mastering source is still open");
        player.unloadFile();
        ctx.expect (openHandlesInProcess (mixdown) == 0, "the unloaded mastering source is still open");
        for (const auto& file : { chosen, bounce, mixdown })
        {
            auto moved = file;
            moved += ".moved";
            ctx.expect (renameSucceeds (file, moved), "a released mastering source could not be renamed");
        }
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar masteringLoad { Scenario {
    "gui.mastering_load", { "gui", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringLoad (host, ctx); }
} };

// Load mix... opens its browser in the session folder while the session names no
// mix, and in the named mix's folder once it does. With nothing loaded, Export
// master... and, in a session folder holding neither mixdown.wav nor bounce.wav,
// Load latest mixdown each say why on the source line and open nothing.
std::optional<ScenarioResult> runMasteringLoadPrompts (GuiHost& host, ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& mastering = session.mastering();
    auto& player = ctx.engine().getMasteringPlayer();
    if (! ctx.engine().getTransport().isStopped() || player.isPlaying())
        return ScenarioResult::skip ("requires stopped transport and mastering player");
    const auto originalDir = currentSessionDirectory (session);
    const juce::File originalSource = mastering.sourceFile;
    const auto originalMix = player.getLoadedFile();
    const auto originalPosition = player.getPlayhead();
    const auto restore = ctx.tempDir() / "restore.json";
    mastering.sourceFile = juce::File();
    const bool restoreSaved = SessionSerializer::save (session, restore);
    mastering.sourceFile = originalSource;
    if (! restoreSaved) return ScenarioResult::fail ("could not save the session");
    keepStage (host, ctx);
    ctx.cleanup ([&host, &session, &mastering, &player, originalDir, originalSource, originalMix, originalPosition,
                  restore]
    {
        drainModals (host);
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
        mastering.sourceFile = originalSource;
        player.loadFile (originalMix);
        player.setPlayhead (originalPosition);
        host.refreshMasteringSource();
    });

    const auto sessionDir = ctx.tempDir() / "session";
    const auto mixDir = ctx.tempDir() / "mixes";
    const auto mix = mixDir / "Named mix.wav";
    std::error_code error;
    std::filesystem::create_directories (sessionDir, error);
    std::filesystem::create_directories (mixDir, error);
    {
        dusk::audio::WriteSpec spec;
        spec.sampleRate = 48000;
        spec.numChannels = 2;
        auto writer = dusk::audio::FileWriter::create (mix, spec);
        std::vector<float> silence (4800);
        const float* channels[] = { silence.data(), silence.data() };
        if (! writer || ! writer->write (channels, 2, 4800) || ! writer->flush())
            return ScenarioResult::fail ("could not write the mix");
    }
    applySessionDirectory (session, sessionDir);
    mastering.sourceFile = juce::File();
    player.unloadFile();
    host.refreshMasteringSource();
    host.switchToStage (GuiHost::Stage::Mastering);

    const auto sameFolder = [] (const std::filesystem::path& a, const std::filesystem::path& b)
    {
        std::error_code ignored;
        return ! a.empty() && std::filesystem::equivalent (a, b, ignored);
    };
    // A closed browser's dim fades out over the page, which takes no press until it has.
    const auto pageClear = [&host]
    {
        const float dim = host.panelCoverDim ("mastering-page");
        return host.modalStackEmpty() && dim >= 0.0f && dim < 1.0e-6f;
    };
    auto steps = std::make_shared<std::vector<Step>>();
    const auto browseFrom = [&host, &ctx, steps, sameFolder, pageClear] (const std::filesystem::path& folder,
                                                                        const std::string& when)
    {
        steps->push_back ({ 200, [&host, &ctx]
        { ctx.expect (host.clickMasteringButton ("Load mix..."), "Load mix... is unavailable"); },
           pageClear, "the page was still covered before Load mix..." });
        steps->push_back ({ 0, [&host, &ctx, folder, when, sameFolder]
        {
            ctx.expect (sameFolder (host.fileBrowserFolder(), folder),
                        "Load mix... " + when + " opened in '" + host.fileBrowserFolder().string() + "', not '"
                            + folder.string() + "'");
            ctx.expect (host.clickModalButton ("Cancel"), "the Load mix browser has no Cancel");
        }, [&host] { return ! host.fileBrowserFolder().empty() && ! host.fileBrowserScanning(); },
           "the Load mix browser did not open " + when });
    };
    browseFrom (sessionDir, "with no mix named");
    steps->push_back ({ 0, [&host, &ctx, mix]
    { ctx.expect (host.loadMasteringFile (mix), "the named mix did not load"); },
       [&host] { return host.modalStackEmpty(); }, "the Load mix browser did not close" });
    browseFrom (mixDir, "with a mix named");
    steps->push_back ({ 0, [&host, &ctx, &mastering, &player]
    {
        mastering.sourceFile = juce::File();
        player.unloadFile();
        host.refreshMasteringSource();
        ctx.expect (host.clickMasteringButton ("Export master..."), "Export master... is unavailable");
    }, pageClear, "the Load mix browser did not clear the page" });
    steps->push_back ({ 300, [&host, &ctx]
    {
        ctx.expect (host.modalStackEmpty(), "Export master... with no mix opened something");
        ctx.expect (host.clickMasteringButton ("Load latest mixdown"), "Load latest mixdown is unavailable");
    }, [&host] { return host.masteringSourceText() == "Load a mix first, then export."; },
       "Export master... with no mix did not say to load one" });
    steps->push_back ({ 300, [&host, &ctx, &player]
    {
        ctx.expect (host.modalStackEmpty(), "Load latest mixdown with no file opened something");
        ctx.expect (! player.isLoaded(), "Load latest mixdown with no file loaded something");
    }, [&host] { return host.masteringSourceText() == "No mixdown.wav or bounce.wav in session dir"; },
       "Load latest mixdown with no file did not say so" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar masteringLoadPrompts { Scenario {
    "gui.mastering_load_prompts", { "gui", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 20000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringLoadPrompts (host, ctx); }
} };

// A session saves its mastering source, so every switch brings the Mastering
// page in line with the incoming session: its mix loads, stopped; a session
// without one empties the page; a saved mix that has gone missing is reported
// as failing to load and listed with the missing audio. The outgoing mix is
// closed each time, which is what lets Windows rename or delete it.
std::optional<ScenarioResult> runMasteringFollowsSession (GuiHost& host, ScenarioContext& ctx)
{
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
    ctx.cleanup ([&host, &session, originalDir, restore]
    {
        drainModals (host);
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
        host.refreshMasteringSource();
    });

    // Each fixture opens on the Mastering stage, so the page is up for every check.
    const auto fixture = [&ctx] (const std::string& name, const std::string& mix, bool keepMix)
    {
        const auto folder = ctx.tempDir() / name;
        std::filesystem::create_directories (folder);
        auto saved = std::make_unique<Session>();
        applySessionDirectory (*saved, folder);
        saved->uiStage.store ((int) AudioEngine::Stage::Mastering);
        if (! keepMix)
        {
            // A region whose take is gone too, so the alert has both kinds.
            AudioRegion region;
            region.file = decltype (region.file) ((folder / "audio" / "lost take.wav").u8string().c_str());
            region.lengthInSamples = 4800;
            saved->track (0).regions = { region };
        }
        if (! mix.empty())
        {
            dusk::audio::WriteSpec spec;
            spec.sampleRate = 48000;
            spec.numChannels = 2;
            auto writer = dusk::audio::FileWriter::create (folder / mix, spec);
            std::vector<float> silence (4800);
            const float* channels[] = { silence.data(), silence.data() };
            if (! ctx.expect (writer && writer->write (channels, 2, 4800) && writer->flush(),
                              "could not write the " + name + " mix"))
                return std::filesystem::path();
            writer.reset();
            saved->mastering().sourceFile = decltype (saved->mastering().sourceFile) ((folder / mix).u8string().c_str());
        }
        if (! ctx.expect (SessionSerializer::save (*saved, folder / "session.json"),
                          "could not write the " + name + " session"))
            return std::filesystem::path();
        if (! keepMix) std::filesystem::remove (folder / mix);
        return folder / "session.json";
    };
    const auto first = fixture ("Session A", "mixdown.wav", true);
    const auto second = fixture ("Session B", "master b.wav", true);
    const auto empty = fixture ("Session C", "", true);
    const auto missing = fixture ("Session D", "gone.wav", false);
    if (first.empty() || second.empty() || empty.empty() || missing.empty()) return ctx.verdict();
    const auto firstMix = first.parent_path() / "mixdown.wav";
    const auto secondMix = second.parent_path() / "master b.wav";

    const auto same = [] (const std::filesystem::path& a, const std::filesystem::path& b)
    {
        std::error_code ignored;
        return ! a.empty() && std::filesystem::weakly_canonical (a, ignored)
                                  == std::filesystem::weakly_canonical (b, ignored);
    };
    const auto shows = [&host, &ctx, &player, same] (const std::filesystem::path& mix, const std::string& when)
    {
        const auto held = player.getLoadedFile();
        ctx.expect (player.isLoaded() && same (held, mix), when + ": the mastering player holds '" + held.string() + "'");
        ctx.expect (! player.isPlaying(), when + ": the switch left the mastering player playing");
        ctx.expect (player.getPlayhead() == 0, when + ": the mix did not load from its start");
        const auto line = mix.filename().string() + "  (" + mix.parent_path().filename().string() + "/)";
        ctx.expect (host.masteringSourceText() == line,
                    when + ": the page reads '" + host.masteringSourceText() + "', not '" + line + "'");
        ctx.expect (same (host.masteringWaveformFile(), mix),
                    when + ": the waveform shows '" + host.masteringWaveformFile().string() + "'");
    };
    const auto showsNothing = [&host, &ctx, &player] (const std::string& line, const std::string& when)
    {
        ctx.expect (! player.isLoaded(), when + ": the mastering player still holds a mix");
        ctx.expect (host.masteringSourceText() == line,
                    when + ": the page reads '" + host.masteringSourceText() + "', not '" + line + "'");
        ctx.expect (host.masteringWaveformFile().empty(),
                    when + ": the waveform still shows '" + host.masteringWaveformFile().string() + "'");
    };
    // Linux counts the descriptors; everywhere the rename is refused while
    // anything in the process holds the file open on Windows.
    const auto released = [&ctx] (const std::filesystem::path& mix, const std::string& what)
    {
        ctx.expect (openHandlesInProcess (mix) == 0, what + " is still open after the switch");
        auto moved = mix;
        moved += ".moved";
        const bool away = renameSucceeds (mix, moved);
        ctx.expect (away && renameSucceeds (moved, mix), what + " could not be renamed after the switch");
    };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 200, [&host, first] { reopenSavedSession (host, first); } });
    steps->push_back ({ 300, [&host, &player, shows, firstMix, second]
    {
        shows (firstMix, "opening a session with a mix");
        player.play();
        reopenSavedSession (host, second);
    } });
    steps->push_back ({ 300, [&host, shows, released, firstMix, secondMix, empty]
    {
        shows (secondMix, "switching to a session with another mix");
        released (firstMix, "the first session's mix");
        reopenSavedSession (host, empty);
    } });
    steps->push_back ({ 300, [&host, showsNothing, released, secondMix, missing]
    {
        showsNothing ("No mix loaded", "switching to a session without a mix");
        released (secondMix, "the second session's mix");
        reopenSavedSession (host, missing);
    } });
    // The load posts its missing-audio alert for the next message-loop turn.
    steps->push_back ({ 0, [&host, &ctx, &session, same, showsNothing, missing]
    {
        const auto saved = std::filesystem::u8path (session.mastering().sourceFile.getFullPathName().toStdString());
        ctx.expect (same (saved, missing.parent_path() / "gone.wav"),
                    "the session with a missing mix does not name it: '" + saved.string() + "'");
        showsNothing ("Failed to load: " + saved.u8string(), "switching to a session whose mix is missing");
        // The take is listed under the regions' wording, the mix apart from it.
        const auto text = host.modalText();
        const auto regions = text.find ("These audio files referenced by the session could not be found:");
        const auto mix = text.find ("The mastering mix this session had loaded could not be found:\n\n    "
                                    + saved.u8string() + "\n\nThe MASTERING stage opens without a mix. "
                                    "Put the file back and reload the session, or load another mix.");
        ctx.expect (text.rfind ("Missing audio files", 0) == 0 && regions != std::string::npos
                        && mix != std::string::npos && regions < mix
                        && text.find ("lost take.wav") < mix && text.find ("gone.wav") > mix,
                    "the missing-audio alert does not list the take and the mix apart: '" + text + "'");
        ctx.expect (host.clickModalButton ("OK"), "the missing-audio alert has no OK button");
    },
    [&host] { return ! host.modalStackEmpty(); }, "the session whose mix is missing put up no alert" });
    // OK only closes the alert, so a press the window lost is pressed again.
    steps->push_back ({ 0, [&host, first] { reopenSavedSession (host, first); },
                        [&host] { return host.modalStackEmpty(); }, "OK did not close the missing-audio alert",
                        [&host] { host.clickModalButton ("OK"); } });
    steps->push_back ({ 300, [shows, firstMix] { shows (firstMix, "switching back from an empty page"); } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar masteringFollowsSession { Scenario {
    "gui.mastering_follows_session", { "gui", "mastering", "session" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringFollowsSession (host, ctx); }
} };

// Save As copies a session-local mix into the new folder with the audio and
// repoints the session at the copy. The player moves onto the copy and plays on
// from where it was, and lets go of the old folder's file; a Save As that fails
// leaves the player on the original, which the session still names.
std::optional<ScenarioResult> runMasteringMixFollowsSaveAs (GuiHost& host, ScenarioContext& ctx)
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
    ctx.cleanup ([&host, &session, originalDir, restore]
    {
        drainModals (host);
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
        host.refreshMasteringSource();
    });

    // Thirty seconds, so playback started before the Save As is still running
    // at it however long a loaded host takes over the browser.
    static constexpr int kFrames = 1440000;
    const auto folder = ctx.tempDir() / "Mix session";
    const auto original = folder / "mixdown.wav";
    fs::create_directories (folder);
    {
        dusk::audio::WriteSpec spec;
        spec.sampleRate = 48000;
        spec.numChannels = 2;
        auto writer = dusk::audio::FileWriter::create (original, spec);
        std::vector<float> silence (kFrames);
        const float* channels[] = { silence.data(), silence.data() };
        if (! writer || ! writer->write (channels, 2, kFrames) || ! writer->flush())
            return ScenarioResult::fail ("could not write the mix");
    }
    {
        auto saved = std::make_unique<Session>();
        applySessionDirectory (*saved, folder);
        saved->uiStage.store ((int) AudioEngine::Stage::Mastering);
        saved->mastering().sourceFile = decltype (saved->mastering().sourceFile) (original.u8string().c_str());
        if (! SessionSerializer::save (*saved, folder / "session.json"))
            return ScenarioResult::fail ("could not write the session");
    }
    reopenSavedSession (host, folder / "session.json");

    const auto same = [] (const fs::path& a, const fs::path& b)
    {
        std::error_code ignored;
        return ! a.empty() && fs::weakly_canonical (a, ignored) == fs::weakly_canonical (b, ignored);
    };
    const auto held = [&player]
    { return player.getLoadedFile(); };
    const auto named = [&session]
    { return fs::u8path (session.mastering().sourceFile.getFullPathName().toStdString()); };
    if (! same (held(), original)) return ScenarioResult::fail ("could not open the session with its mix");
    const auto holds = [&host, &ctx, same, held, named] (const fs::path& mix, const std::string& when)
    {
        ctx.expect (same (held(), mix), when + ": the mastering player holds '" + held().string() + "'");
        ctx.expect (same (named(), mix), when + ": the session names '" + named().string() + "'");
        const auto line = mix.filename().string() + "  (" + mix.parent_path().filename().string() + "/)";
        ctx.expect (host.masteringSourceText() == line,
                    when + ": the page reads '" + host.masteringSourceText() + "', not '" + line + "'");
        ctx.expect (same (host.masteringWaveformFile(), mix),
                    when + ": the waveform shows '" + host.masteringWaveformFile().string() + "'");
    };

    // A folder where session.json's temporary file would go makes that write
    // fail for any user, in a folder that holds no session's files.
    const auto blocked = ctx.tempDir() / "Blocked json";
    fs::create_directories (blocked / "session.json.tmp");
    std::ofstream (blocked / "session.json.tmp" / "keep") << "theirs";
    const auto copy = ctx.tempDir() / "Saved copy";
    static constexpr std::int64_t kStart = 48000;

    auto steps = std::make_shared<std::vector<Step>>();
    pushSaveAsSteps (host, ctx, *steps, blocked);
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.modalText().rfind ("Save failed\nDusk Studio could not write the session file:", 0) == 0,
                    "the blocked Save As showed '" + host.modalText() + "' rather than Save failed");
        ctx.expect (host.clickModalButton ("OK"), "the Save failed alert has no OK button");
    } });
    // OK only closes the alert, so a press the window lost is pressed again.
    steps->push_back ({ 0, [&ctx, &player, holds, original, blocked]
    {
        holds (original, "after a failed Save As");
        std::error_code ignored;
        ctx.expect (! fs::exists (blocked / "mixdown.wav", ignored), "the failed Save As left its copy of the mix");
        player.setPlayhead (kStart);
        player.play();
    },
    [&host] { return host.modalStackEmpty(); }, "OK did not close the Save failed alert",
    [&host] { host.clickModalButton ("OK"); } });
    auto atSave = std::make_shared<std::int64_t> (0);
    pushSaveAsSteps (host, ctx, *steps, copy, [&player, atSave] { *atSave = player.getPlayhead(); });
    // The player advances on the audio thread, which a busy message loop does
    // not hold up, so the mix is past where the Save press found it by the time
    // this runs; a playhead the save sent back towards the start is short of it.
    steps->push_back ({ 300, [&ctx, &session, &player, holds, original, copy, atSave]
    {
        ctx.expect (currentSessionDirectory (session) == copy,
                    "Save As left the session at '" + currentSessionDirectory (session).string() + "'");
        holds (copy / "mixdown.wav", "after Save As");
        ctx.expect (player.isPlaying(), "the mix stopped playing at the Save As");
        ctx.expect (*atSave > kStart && player.getPlayhead() > *atSave && player.getPlayhead() < kFrames,
                    "the mix did not carry on from where it was playing: playhead " + std::to_string (player.getPlayhead())
                        + ", " + std::to_string (*atSave) + " at the Save press");
        player.stop();
        ctx.expect (openHandlesInProcess (original) == 0, "the old folder's mix is still open after Save As");
        auto moved = original;
        moved += ".moved";
        const bool away = renameSucceeds (original, moved);
        ctx.expect (away && renameSucceeds (moved, original), "the old folder's mix could not be renamed after Save As");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar masteringMixFollowsSaveAs { Scenario {
    "gui.mastering_mix_follows_save_as", { "gui", "mastering", "session" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringMixFollowsSaveAs (host, ctx); }
} };

// Saving reads every plug-in's state with the audio thread held out, but it
// stays on the device, so nothing re-prepares and the MASTERING loudness
// readings carry on through Save and Save As. A real change of configuration -
// Effect oversampling, or the device's block size where it offers another -
// re-prepares the engine and starts them again, as does opening another
// session. The mix is stopped before each check, so a meter that was cleared
// cannot measure its way back.
std::optional<ScenarioResult> runMasteringLoudnessSurvivesSave (GuiHost& host, ScenarioContext& ctx)
{
    namespace fs = std::filesystem;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& player = engine.getMasteringPlayer();
    auto& meters = session.mastering();
    if (! engine.getTransport().isStopped() || player.isPlaying() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and mastering player and no modal");
    if (! engine.isAudioCallbackRegistered() || engine.getCurrentSampleRate() <= 0.0)
        return ScenarioResult::skip ("requires a running audio device");
    const auto originalDir = currentSessionDirectory (session);
    const auto originalFactor = session.oversamplingFactor.load();
    auto& devices = engine.getDeviceManager();
    const auto originalSetup = devices.getSetup();
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    keepStage (host, ctx);
    auto registration = std::make_shared<std::vector<bool>>();
    ctx.cleanup ([&host, &engine, &session, &player, &devices, originalDir, originalFactor, originalSetup, restore]
    {
        engine.observeAudioRegistrationForScenario ({});
        engine.stop();
        player.stop();
        drainModals (host);
        if (devices.getSetup().bufferSize != originalSetup.bufferSize)
            devices.setSetup (originalSetup, false);
        if (session.oversamplingFactor.load() != originalFactor)
        {
            session.oversamplingFactor.store (originalFactor);
            engine.restartDspWhenIdle();
        }
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
        host.refreshMasteringSource();
    });

    // Twenty seconds of a steady tone, so every pass plays well inside it. It
    // plays through the real device, so it sits near -50 LUFS: well clear of
    // the -70 gate, and barely audible if the machine has speakers.
    static constexpr int kFrames = 960000;
    const auto folder = ctx.tempDir() / "Tone session";
    const auto mix = folder / "mixdown.wav";
    fs::create_directories (folder);
    {
        dusk::audio::WriteSpec spec;
        spec.sampleRate = 48000;
        spec.numChannels = 2;
        auto writer = dusk::audio::FileWriter::create (mix, spec);
        std::vector<float> tone (kFrames);
        for (int i = 0; i < kFrames; ++i)
            tone[(size_t) i] = 0.004f * (float) std::sin (6.283185307179586 * 997.0 * i / 48000.0);
        const float* channels[] = { tone.data(), tone.data() };
        if (! writer || ! writer->write (channels, 2, kFrames) || ! writer->flush())
            return ScenarioResult::fail ("could not write the mix");
    }
    {
        auto saved = std::make_unique<Session>();
        applySessionDirectory (*saved, folder);
        saved->uiStage.store ((int) AudioEngine::Stage::Mastering);
        saved->mastering().sourceFile = decltype (saved->mastering().sourceFile) (mix.u8string().c_str());
        if (! SessionSerializer::save (*saved, folder / "session.json"))
            return ScenarioResult::fail ("could not write the session");
    }
    reopenSavedSession (host, folder / "session.json");
    if (! player.isLoaded()) return ScenarioResult::fail ("could not open the session with its mix");

    struct Reading { float integrated = -100.0f; float truePeak = -100.0f; };
    auto measured = std::make_shared<Reading>();
    const auto read = [&meters]
    { return Reading { meters.meterIntegratedLufs.load(), meters.meterTruePeakDb.load() }; };
    const auto format = [] (const Reading& r)
    { return std::to_string (r.integrated) + " LUFS, " + std::to_string (r.truePeak) + " dBTP"; };
    // The MASTERING stage returns from the callback before the transport moves,
    // and no plug-in is loaded here, so nothing above would notice a gate the
    // save never lifted; gui.save_keeps_mixer_running covers the mixer side.
    const auto kept = [&ctx, &engine, read, format, measured, registration] (const std::string& after)
    {
        const auto now = read();
        ctx.expect (std::abs (now.integrated - measured->integrated) < 0.01f
                        && std::abs (now.truePeak - measured->truePeak) < 0.01f,
                    after + " changed the loudness readings from " + format (*measured) + " to " + format (now));
        ctx.expect (registration->empty(), after + " took the engine off the audio device");
        ctx.expect (! engine.isProcessingSuspended(), after + " left the audio thread held out");
    };
    // The audio thread clears them once the device or the DSP runs again.
    const auto pushCleared = [read] (std::vector<Step>& into, const std::string& after, std::function<bool()> applies = {})
    {
        into.push_back ({ 400, [] {}, [read, applies]
        {
            const auto now = read();
            return (applies && ! applies()) || (now.integrated <= -99.0f && now.truePeak <= -99.0f);
        }, after + " did not clear the loudness readings", {}, kSettleBoundMs });
    };
    // Plays a second and a half of the mix, then stops it and lets the meter
    // publish what it measured.
    const auto measure = [&player] (std::vector<Step>& into)
    {
        into.push_back ({ 200, [&player] { player.play(); } });
        into.push_back ({ 1500, [&player] { player.stop(); } });
    };
    const auto remember = [&ctx, read, format, measured] (const std::string& what)
    {
        *measured = read();
        ctx.expect (measured->integrated > -65.0f && measured->integrated < -35.0f
                        && measured->truePeak > -65.0f && measured->truePeak < -35.0f,
                    what + " measured " + format (*measured));
    };

    const auto copy = ctx.tempDir() / "Tone copy";
    auto steps = std::make_shared<std::vector<Step>>();
    measure (*steps);
    steps->push_back ({ 700, [&engine, remember, registration]
    {
        remember ("the mix");
        engine.observeAudioRegistrationForScenario ([registration] (bool attached) { registration->push_back (attached); });
        engine.play();
    } });
    pushFileMenuSteps (host, ctx, *steps, "Save");
    steps->push_back ({ 500, [&host, &ctx, &engine, kept]
    {
        ctx.expect (host.modalStackEmpty(), "Save left '" + host.modalText() + "' up");
        ctx.expect (host.statusMessage() == "Saved: Tone session", "Save reported '" + host.statusMessage() + "'");
        ctx.expect (engine.getTransport().isPlaying(), "Save stopped the rolling transport");
        kept ("Save");
    } });
    pushSaveAsSteps (host, ctx, *steps, copy);
    steps->push_back ({ 800, [&ctx, &engine, &session, &player, kept, copy]
    {
        ctx.expect (currentSessionDirectory (session) == copy,
                    "Save As left the session at '" + currentSessionDirectory (session).string() + "'");
        ctx.expect (player.getLoadedFile().parent_path() == copy,
                    "Save As did not move the player onto the copied mix");
        ctx.expect (engine.getTransport().isPlaying(), "Save As stopped the rolling transport");
        engine.stop();
        kept ("Save As");
        engine.observeAudioRegistrationForScenario ({});
    } });

    // Effect oversampling re-prepares every stage that takes it.
    steps->push_back ({ 100, [&engine, &session, originalFactor]
    {
        session.oversamplingFactor.store (originalFactor == 2 ? 1 : 2);
        engine.restartDspWhenIdle();
    } });
    pushCleared (*steps, "changing Effect oversampling");

    // A block size the device offers, if it offers another.
    measure (*steps);
    auto resized = std::make_shared<bool> (false);
    steps->push_back ({ 700, [&ctx, &devices, remember, resized]
    {
        remember ("the mix again");
        auto* device = devices.getCurrentDevice();
        const int current = device != nullptr ? device->getCurrentBufferSizeSamples() : 0;
        int other = 0;
        if (device != nullptr)
            for (const int size : device->getAvailableBufferSizes())
                if (size != current && (other == 0 || std::abs (size - current) < std::abs (other - current)))
                    other = size;
        if (other == 0)
        {
            ctx.note ("the device offers no other block size; that change was not tried");
            return;
        }
        auto setup = devices.getSetup();
        setup.bufferSize = other;
        const auto error = devices.setSetup (setup, false);
        device = devices.getCurrentDevice();
        *resized = error.empty() && device != nullptr && device->getCurrentBufferSizeSamples() == other;
        if (! *resized)
            ctx.note ("the device did not take a block size of " + std::to_string (other) + ": " + error);
    } });
    pushCleared (*steps, "changing the block size", [resized] { return *resized; });

    // So does opening another session.
    measure (*steps);
    steps->push_back ({ 700, [&host, remember, folder]
    {
        remember ("the copied mix");
        reopenSavedSession (host, folder / "session.json");
    } });
    pushCleared (*steps, "opening another session");
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar masteringLoudnessSurvivesSave { Scenario {
    "gui.mastering_loudness_survives_save", { "gui", "mastering", "session" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringLoudnessSurvivesSave (host, ctx); }
} };

std::optional<ScenarioResult> runMasteringTransport (GuiHost& host, ScenarioContext& ctx)
{
    auto& player = ctx.engine().getMasteringPlayer();
    auto& transport = ctx.engine().getTransport();
    if (! ctx.expect (! player.isLoaded(), "the fixture already has a mastering file")) return ctx.verdict();
    const auto path = ctx.tempDir() / "mastering.wav";
    auto writer = dusk::audio::FileWriter::create (path, { 48000.0, 2, 24 });
    if (! ctx.expect (writer != nullptr, "could not create the mastering fixture")) return ctx.verdict();
    std::vector<float> silence (480000, 0.0f);
    const float* channels[] { silence.data(), silence.data() };
    if (! ctx.expect (writer->write (channels, 2, 480000), "could not write the mastering fixture"))
        return ctx.verdict();
    writer.reset();
    const auto stage = ctx.engine().getStage();
    ctx.cleanup ([&host, &ctx, &player, &transport, stage, source = ctx.session().mastering().sourceFile,
                  state = transport.getState(), position = transport.getPlayhead()]
    {
        drainModals (host);
        ctx.engine().stop();
        player.stop();
        player.unloadFile();
        // unloadFile is only the player's half: the view wrote the path into
        // the session too, and this one points inside a temp directory that
        // dies with the case. Left behind it is saved into every later
        // session and reloads as a missing file.
        ctx.session().mastering().sourceFile = source;
        host.refreshMasteringSource();
        host.switchToStage (guiStage (stage));
        transport.setPlayhead (position);
        transport.setState (state);
    });
    ctx.cleanup (host.preserveKeyboardFocus());
    host.switchToStage (GuiHost::Stage::Recording);
    const int consolePages = host.consolePageCount();
    ctx.expect (host.pressKey ("spacebar", ' ') && transport.isPlaying(), "Space did not start multitrack playback");
    ctx.expect (host.pressKey ("command + 3") && host.stageViewMatches (GuiHost::Stage::Mastering),
                "Cmd+3 did not select Mastering");
    ctx.expect (transport.isStopped(), "entering Mastering did not stop multitrack playback");
    if (! ctx.expect (host.loadMasteringFile (path), "Load mix did not accept the fixture")) return ctx.verdict();
    auto steps = std::make_shared<std::vector<Step>>();
    for (const float fraction : { 0.25f, 0.75f })
    {
        steps->push_back ({ 300, [&host, &ctx, fraction]
        { ctx.expect (host.clickMasteringWaveform (fraction), "the Mastering waveform is not available for seeking"); } });
        steps->push_back ({ 100, [&ctx, &player, fraction]
        {
            const auto position = static_cast<double> (player.getPlayhead()) / static_cast<double> (player.getLengthSamples());
            ctx.expect (std::abs (position - fraction) < 0.01, "the waveform click did not seek to its horizontal position");
            ctx.expect (! player.isPlaying(), "clicking the stopped waveform started playback");
        } });
    }
    steps->push_back ({ 100, [] {}, [&host] { return host.clickMasteringButton ("Play"); },
                        "Play is unavailable", {}, kSettleBoundMs });
    steps->push_back ({ 150, [&host, &ctx, &player, &transport]
    {
        ctx.expect (player.isPlaying() && player.getPlayhead() > 0, "Play did not advance the mastering player");
        ctx.expect (transport.isStopped(), "mastering Play started multitrack playback");
        ctx.expect (host.clickMasteringButton ("Stop"), "Stop is unavailable");
    } });
    steps->push_back ({ 100, [&host, &ctx, &player]
    {
        ctx.expect (! player.isPlaying(), "Stop did not stop the mastering player");
        player.setPlayhead (96000);
        ctx.expect (host.clickMasteringButton ("|<<"), "Rewind is unavailable");
    } });
    steps->push_back ({ 100, [&host, &ctx, &player]
    {
        ctx.expect (player.getPlayhead() == 0, "Rewind did not return to the start");
        ctx.expect (host.pressKey ("spacebar", ' '), "Space was not handled in Mastering");
    } });
    steps->push_back ({ 150, [&host, &ctx, &player, &transport]
    {
        ctx.expect (player.isPlaying() && player.getPlayhead() > 0, "Space did not play the loaded mix");
        ctx.expect (transport.isStopped(), "Space in Mastering started multitrack playback");
        ctx.expect (host.pressKey ("spacebar", ' '), "second Space was not handled");
        ctx.expect (! player.isPlaying(), "second Space did not stop the loaded mix");
    } });
    steps->push_back ({ 100, [&host, &ctx, &player]
    {
        ctx.expect (host.pressKey ("spacebar", ' ') && player.isPlaying(), "could not restart Mastering before leaving");
        ctx.expect (host.pressKey ("command + 1") && host.stageViewMatches (GuiHost::Stage::Recording),
                    "Cmd+1 did not select Recording");
        ctx.expect (! player.isPlaying(), "leaving Mastering did not stop its player");
    } });
    steps->push_back ({ 100, [&host, &ctx, &transport]
    {
        ctx.expect (transport.isStopped(), "leaving Mastering started multitrack playback");
        ctx.expect (host.pressKey ("command + 2") && host.stageViewMatches (GuiHost::Stage::Mixing),
                    "Cmd+2 did not select Mixing");
    } });
    for (int page = 0; page < consolePages; ++page)
    {
        steps->push_back ({ 0, [&host, &ctx, page]
        {
            const char digit = static_cast<char> ('1' + page);
            ctx.expect (host.pressKey (std::string (1, digit), digit), "the console did not take its page digit");
        } });
        steps->push_back ({ 0, [] {}, [&host, page] { return host.consolePageMatches (page); },
                            "the console did not show page " + std::to_string (page + 1), {}, kSettleBoundMs });
    }
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.pressKey ("command + 4") && host.stageViewMatches (GuiHost::Stage::Aux),
                    "Cmd+4 did not select Aux");
    } });
    steps->push_back ({ 200, [&host, &ctx]
    {
        ctx.expect (host.pressKey ("shift + /", '?'), "the shortcuts key was not handled");
    } });
    steps->push_back ({ 200, [&host, &ctx]
    {
        ctx.expect (host.shortcutsOpen(), "? did not open Keyboard Shortcuts");
        host.closeTopModal();
    } });
    steps->push_back ({ 200, [&host, &ctx]
    { ctx.expect (! host.shortcutsOpen(), "Keyboard Shortcuts cleanup left the panel open"); } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar masteringTransport { Scenario {
    "gui.mastering_transport", { "gui", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMasteringTransport (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
