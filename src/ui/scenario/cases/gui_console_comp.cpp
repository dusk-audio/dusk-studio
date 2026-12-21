#include "../GuiScenarioSupport.h"
#include "../../console/ConsoleMenus.h"
#include "../../../engine/CompModeMap.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
bool menuHas (const GuiHost& host, const std::string& text)
{
    const auto items = host.contextMenuItems();
    return std::find (items.begin(), items.end(), text) != items.end();
}

void keepComp (ScenarioContext& ctx, CompParams& comp, std::atomic<bool>& enabled)
{
    for (std::size_t i = 0; i < kCompParamCount; ++i)
        ctx.keep (comp.atom (static_cast<CompParamId> (i)));
    ctx.keep (enabled);
}

void keepChannelComp (ScenarioContext& ctx, ChannelStripParams& strip)
{
    keepComp (ctx, strip.comp, strip.compEnabled);
    ctx.keep (strip.compMode);
    ctx.keep (strip.compModePicked);
}

std::optional<std::filesystem::path> captureDirectory (ScenarioContext& ctx)
{
   #if defined (__linux__)
    const auto* destination = std::getenv ("DUSKSTUDIO_SCENARIO_CAPTURE_DIR");
    if (destination == nullptr || *destination == '\0') return std::nullopt;
    const auto directory = std::filesystem::u8path (destination);
    std::error_code error;
    std::filesystem::create_directories (directory, error);
    if (! ctx.expect (! error, "could not create the scenario capture directory: " + error.message())) return std::nullopt;
    return directory;
   #else
    (void) ctx;
    return std::nullopt;
   #endif
}

// With DUSKSTUDIO_SCENARIO_CAPTURE_DIR set, every channel face, in and out, full
// and compact, at 1x, 1.5x and 2x, with the Bus face on bus 1 and the master in
// the same state, from the console's own window. Track 6 keys track 1's and bus 1's
// compressors, so the compact headers carry the SC badge. Then the full console
// again with the master's tape controls the other way round.
void addFaceCaptures (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::filesystem::path& directory)
{
    auto& session = ctx.session();
    auto& strip = session.track (0).strip;
    auto& bus = session.bus (0).strip;
    auto& master = session.master();
    keepChannelComp (ctx, strip);
    keepComp (ctx, bus.comp, bus.compEnabled);
    keepComp (ctx, master.comp, master.compEnabled);
    ctx.keep (strip.compKeySource);
    ctx.keep (bus.compKeySource);
    static constexpr int kKeyTrack = 5;

    const auto originalScale = static_cast<float> (host.uiScale());
    const auto originalBounds = host.mainWindowBounds();
    if (! ctx.expect (originalBounds.size() == 5, "could not read the capture window bounds"))
        return;
    // X11 window readback requires the whole window to be within the screen.
    // Keep its top left fixed and size it in interface units at each zoom.
    const std::vector<int> captureBounds { 0, 0, std::min (originalBounds[2], 1300),
                                               std::min (originalBounds[3], 1120), 0 };
    auto timeline = std::make_shared<std::optional<bool>>();
    ctx.cleanup ([&host, originalScale, timeline, originalBounds]
    {
        host.restoreUiScale (originalScale);
        host.restoreMainWindowBounds (originalBounds);
        if (*timeline) host.setTimelineShown (**timeline);
    });
    auto frames = std::make_shared<std::uint64_t> (0);
    const auto drawn = [&host, frames] { return host.panelFrames ("console").value_or (0) > *frames + 2; };
    const auto mark = [&host, frames] { *frames = host.panelFrames ("console").value_or (0); };

    static constexpr const char* kModes[] { "opto", "fet", "vca", "digital" };
    static constexpr float kFactors[] { 1.0f, 1.5f, 2.0f };
    for (const bool compact : { false, true })
        for (const float factor : kFactors)
            for (int mode = 0; mode < 4; ++mode)
                for (const bool engaged : { true, false })
                {
                    steps.push_back ({ 0, [&host, &session, &strip, &bus, &master, timeline, compact, factor,
                                           originalScale, mode, engaged, mark, captureBounds]
                    {
                        session.setTrackKeySource (0, kKeyTrack);
                        session.setBusKeySource (0, kKeyTrack);
                        const auto shown = host.setTimelineShown (compact);
                        if (! *timeline) *timeline = shown;
                        host.restoreUiScale (originalScale * factor);
                        host.restoreMainWindowBounds (captureBounds);
                        strip.compMode.store (mode == 3 ? comp::kDigitalMode : mode, std::memory_order_relaxed);
                        for (auto* enabled : { &strip.compEnabled, &bus.compEnabled, &master.compEnabled })
                            enabled->store (engaged, std::memory_order_release);
                        mark();
                    } });
                    const auto name = std::string ("native-") + kModes[mode] + (engaged ? "-in-" : "-out-")
                                    + (compact ? "compact-" : "full-")
                                    + std::to_string (static_cast<int> (factor * 100.0f)) + ".ppm";
                    steps.push_back ({ 500, [&host, &ctx, directory, name]
                    {
                        ctx.expect (host.capturePanel ("console", directory / name),
                                    "could not capture " + name);
                    }, drawn, "the console did not draw the face for " + name });
                }

    // Tracks 1 to 3 in the original three modes, all keyed, on a window big enough for full
    // faces at 2x: compact with the timeline, then full with the tape both ways.
    for (int track = 1; track < 3; ++track)
    {
        auto& other = session.track (track).strip;
        keepChannelComp (ctx, other);
        ctx.keep (other.compKeySource);
    }
    for (const float factor : { 1.0f, 2.0f })
    {
        const auto suffix = std::to_string (static_cast<int> (factor * 100.0f)) + ".ppm";
        const std::vector<int> wide { 0, 0, factor > 1.0f ? 2700 : 1300, factor > 1.0f ? 2300 : 1120, 0 };
        for (const bool compact : { true, false })
        {
            steps.push_back ({ 0, [&host, &session, compact, factor, originalScale, mark, wide]
            {
                host.setTimelineShown (compact);
                host.restoreUiScale (originalScale * factor);
                host.restoreMainWindowBounds (wide);
                for (int track = 0; track < 3; ++track)
                {
                    auto& keyed = session.track (track).strip;
                    keyed.compMode.store (track, std::memory_order_relaxed);
                    keyed.compEnabled.store (true, std::memory_order_release);
                    session.setTrackKeySource (track, kKeyTrack);
                }
                session.setBusKeySource (0, kKeyTrack);
                mark();
            } });
            if (compact)
            {
                steps.push_back ({ 500, [&host, &ctx, directory, suffix]
                {
                    const auto name = "native-keyed-compact-" + suffix;
                    ctx.expect (host.capturePanel ("console", directory / name), "could not capture " + name);
                }, drawn, "the console did not draw the keyed compact strips" });
                continue;
            }
            for (int toggle = 0; toggle < 2; ++toggle)
            {
                steps.push_back ({ 500, [&host, &ctx, directory, suffix, mark]
                {
                    const bool open = ! host.consoleControlPoint ("master.tape.input").empty();
                    const auto name = std::string ("native-keyed-full-tape-") + (open ? "open-" : "closed-") + suffix;
                    ctx.expect (host.capturePanel ("console", directory / name), "could not capture " + name);
                    ctx.expect (host.panelClick ("console", "master.tape.expand"), "the console has no tape + or -");
                    mark();
                }, drawn, "the console did not draw the full strips" });
            }
            steps.push_back ({ 0, [] {}, drawn, "the console did not draw the master after the tape + or -" });
        }
    }
}

std::optional<ScenarioResult> runNativeConsoleComp (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    const auto directory = captureDirectory (ctx);
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");

    auto& track = ctx.session().track (0);
    auto& strip = track.strip;
    keepChannelComp (ctx, strip);
    strip.compMode.store (comp::kOptoMode);
    strip.compEnabled.store (false);
    strip.comp.set (CompParamId::OptoLimit, 0.0f);
    const bool timeline = host.setTimelineShown (false);
    const bool compact = host.setStripCompact (0, false);
    ctx.cleanup ([&host, tapeTrack = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip(), timeline, compact]
    {
        drainModals (host);
        host.setStripCompact (0, compact);
        host.setTimelineShown (timeline);
        host.restoreTrackFocus (tapeTrack, focused);
    });

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelClick ("console", "track.0.comp.limit"), "the console has no LIMIT switch on track 1");
    }, [&host] { return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0; },
       "the native console never opened and drew" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelRightClick ("console", "track.0.comp.editor"), "the console has no COMP header on track 1");
    }, [&strip]
    {
        return strip.comp.get (CompParamId::OptoLimit) > 0.5f && strip.compEnabled.load (std::memory_order_relaxed);
    }, "a click on COMPRESS / LIMIT did not switch to LIMIT and engage the compressor" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.contextMenuNative(), "the COMP menu was not drawn natively");
        ctx.expect (! menuHas (host, "FET") && ! menuHas (host, "DIGITAL"), "the COMP menu lists the modes");
        ctx.expect (host.contextMenuKey ("escape"), "the COMP menu took no Escape");
    }, [&host] { return menuHas (host, "Reset comp"); }, "a right-click on the COMP header opened no COMP menu" });

    steps->push_back ({ 150, [&host, &ctx]
    {
        ctx.expect (host.panelClick ("console", "track.0.comp.mode"), "the console has no mode dropdown on track 1");
    }, [&host] { return host.modalStackEmpty() && host.contextMenuItems().empty(); }, "Escape did not close the COMP menu" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.modalStackEmpty(), "the mode dropdown opened a modal");
        ctx.expect (! host.consoleControlPoint ("track.0.comp.mode.OPTO").empty(), "the mode dropdown has no OPTO item");
        ctx.expect (host.panelClick ("console", "track.0.comp.mode.FET"), "the mode dropdown has no FET item");
    }, [&host] { return ! host.consoleControlPoint ("track.0.comp.mode.VCA").empty(); },
       "a click on the mode dropdown did not list the modes" });

    steps->push_back ({ 300, [&host, &ctx]
    {
        ctx.expect (host.panelClick ("console", "track.0.comp.enabled"), "the console has no COMP light on track 1");
    }, [&host, &strip]
    {
        return comp::compModeOf (strip) == comp::kFetMode && host.contextMenuItems().empty()
            && host.panelFrames ("console").value_or (0) > 0;
    }, "picking FET in the mode dropdown did not switch the face" });

    steps->push_back ({ 0, [] {}, [&strip] { return ! strip.compEnabled.load (std::memory_order_relaxed); },
                        "a click on the COMP light did not take the compressor out" });

    steps->push_back ({ 150, [&host, &ctx, &strip]
    {
        strip.compModePicked.store (false);
        ctx.expect (host.panelClick ("console", "track.0.comp.mode"), "the mode dropdown did not reopen");
    } });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.stripCompDrawing (0).choiceFits, "the Digital row is narrower than the mode control");
        ctx.expect (host.panelClick ("console", "track.0.comp.mode.DIGITAL"), "could not select Digital");
    }, [&host] { return ! host.consoleControlPoint ("track.0.comp.mode.DIGITAL").empty(); },
       "the mode dropdown has no DIGITAL item" });
    steps->push_back ({ 0, [&host, &strip, &ctx]
    {
        ctx.expect (comp::compModeOf (strip) == comp::kDigitalMode && strip.compModePicked.load(),
                    "the dropdown did not mark Digital as picked");
        ctx.expect (! strip.compEnabled.load(),
                    "selecting Digital must leave the compressor bypassed");
        const auto face = host.stripCompDrawing (0);
        ctx.expect (face.headerFits && face.framed, "the Digital header overlaps or its rim is incomplete");
    }, [&host]
    {
        return host.stripCompLabel (0) == "DIGITAL" && host.consoleControlValue ("track.0.comp.mode") == "DIGITAL"
            && ! host.consoleControlPoint ("track.0.comp.digitalThreshold").empty();
    }, "the strip did not draw and expose Digital" });

    const auto checkKnob = [&] (const std::string& name, const std::string& tip)
    {
        const auto id = "track.0.comp." + name;
        steps->push_back ({ 0, [&host, &ctx, id]
        {
            const auto point = host.consoleControlPoint (id);
            const auto meter = host.consoleControlPoint ("track.0.gr");
            ctx.expect (point.size() >= 2 && meter.size() >= 2 && point[1] < meter[1], id + " is missing or below the meter");
            ctx.expect (! host.consoleControlValue (id).empty(), id + " has no accessible value");
            ctx.expect (host.hoverConsoleControl (id), "could not hover " + id);
        } });
        steps->push_back ({ 0, [] {}, [&host, tip] { return host.consoleTooltip().rfind (tip, 0) == 0; },
                            id + " did not show its tooltip" });
    };
    checkKnob ("digitalThreshold", "Digital compressor threshold.");
    checkKnob ("digitalRatio", "Compression ratio, ");
    checkKnob ("digitalOutput", "Output gain (dB)");

    steps->push_back ({ 0, [&host, &ctx, &track]
    {
        host.hoverConsoleControl ("track.0.meter");
        // Hold the input and reduction steady across the console's meter polls.
        auto& engine = ctx.engine();
        if (! engine.isProcessingSuspended())
        {
            engine.suspendProcessing();
            ctx.cleanup ([&engine] { engine.resumeProcessing(); });
        }
        ctx.keep (track.meterInputDb);
        ctx.keep (track.meterGrDb);
        track.meterInputDb.store (-6.0f);
        track.strip.compEnabled.store (true);
    } });
    auto threeDb = std::make_shared<float> (0.0f);
    for (const int reduction : { 3, 6, 10, 20 })
    {
        steps->push_back ({ 0, [&track, reduction] { track.meterGrDb.store (-static_cast<float> (reduction)); } });
        steps->push_back ({ 0, [] {}, [&host, reduction, threeDb]
        {
            const auto face = host.stripCompDrawing (0);
            if (reduction == 3) *threeDb = face.green;
            return face.green > (reduction == 3 ? 0.0f : *threeDb)
                && (reduction >= 10 ? face.yellow > face.green : face.yellow <= 0)
                && (reduction >= 20 ? face.red > face.yellow : face.red <= 0);
        }, "wrong Digital lamps at " + std::to_string (reduction) + " dB reduction" });
    }
    steps->push_back ({ 0, [&strip] { strip.compEnabled.store (false); } });
    steps->push_back ({ 0, [&host] { host.setStripCompact (0, true); }, [&host]
    {
        const auto face = host.stripCompDrawing (0);
        return face.framed && face.green <= 0 && face.yellow <= 0 && face.red <= 0;
    }, "the bypassed Digital face kept its lamps lit" });
    steps->push_back ({ 0, [&host] { host.setStripCompact (0, false); }, [&host]
    {
        const auto face = host.stripCompDrawing (0);
        return face.framed && face.headerFits && host.consoleControlPoint ("track.0.comp.digitalThreshold").empty();
    }, "the compact Digital face did not draw its header and rim" });

    if (directory) addFaceCaptures (host, ctx, *steps, *directory);

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

std::optional<ScenarioResult> runNativeConsoleBusComp (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");

    auto& bus = ctx.session().bus (0).strip;
    keepComp (ctx, bus.comp, bus.compEnabled);
    bus.compEnabled.store (false);
    bus.comp.set (CompParamId::BusRatio, 0.0f);
    bus.comp.set (CompParamId::BusThreshold, -12.0f);
    ctx.cleanup ([&host] { drainModals (host); });

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelClick ("console", "bus.0.comp.ratio"), "the console has no ratio keys on bus 1");
    }, [&host] { return ! host.consoleControlPoint ("bus.0.comp.ratio").empty(); },
       "the native console never drew the bus 1 ratio keys" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelClick ("console", "bus.0.comp.enabled"), "the console has no COMP light on bus 1");
    }, [&bus]
    {
        return std::lround (bus.comp.get (CompParamId::BusRatio)) == 1 && ! bus.compEnabled.load (std::memory_order_relaxed);
    }, "a click on the middle ratio key did not pick 4:1, or engaged the compressor" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelRightClick ("console", "bus.0.comp.editor"), "the console has no COMP header on bus 1");
    }, [&bus] { return bus.compEnabled.load (std::memory_order_relaxed); },
       "a click on the COMP light did not engage the bus compressor" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (! menuHas (host, "VCA"), "the bus COMP menu offers the channel modes");
        ctx.expect (host.clickContextMenuItem ("Reset comp"), "the bus COMP menu has no Reset comp");
    }, [&host] { return menuHas (host, "Open editor..."); }, "a right-click on the bus COMP header opened no menu" });

    steps->push_back ({ 0, [&host, &ctx, &bus]
    {
        ctx.expect (host.consoleCover() <= 0.0f, "closing the bus COMP menu left the console dimmed");
        bus.comp.set (CompParamId::BusRatio, 0.0f);
        ctx.expect (host.panelClick ("console", "bus.0.comp.ratio"), "the console has no ratio keys on bus 1");
    }, [&host, &bus]
    {
        const auto& spec = compParamSpec (CompParamId::BusThreshold);
        return std::abs (bus.comp.get (CompParamId::BusThreshold) - spec.hostDefault) < 1.0e-4f
            && bus.compEnabled.load (std::memory_order_relaxed) && host.contextMenuItems().empty();
    }, "Reset comp did not return the bus threshold to its default with the compressor still in" });

    steps->push_back ({ 0, [] {}, [&bus]
    {
        return std::lround (bus.comp.get (CompParamId::BusRatio)) == 1;
    }, "clicking bus 1's middle ratio key right after Reset comp did not pick 4:1" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// Ends with the press on the dim that closes bus 1's compressor editor. The suite runs
// cases in name order, so gui.native_console_dim_dismiss_then_click runs right after it.
std::optional<ScenarioResult> runNativeConsoleDimDismiss (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");
    if (! host.canEmbedPluginEditors())
        return ScenarioResult::skip ("requires a window the compressor editor can embed into");

    const console::EditorRef editor { console::EditorKind::busComp, 0 };
    ctx.cleanup ([&host, editor]
    {
        drainModals (host);
        if (host.consoleEditorOpen (editor)) host.toggleConsoleEditor (editor);
    });

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelClick ("console", "bus.0.comp.editor"), "the console has no COMP header on bus 1");
    }, [&host] { return ! host.consoleControlPoint ("bus.0.comp.editor").empty(); },
       "the native console never drew bus 1's COMP header" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.clickCompEditorDim(), "the dim behind the compressor editor took no click");
    }, [&host] { return host.compEditorDrawn (GuiHost::StripKind::Bus, 0); },
       "a click on bus 1's COMP header did not open its editor" });
    runSteps (ctx, steps, [&host, &ctx, editor]
    {
        ctx.waitUntil ([&host, editor] { return ! host.consoleEditorOpen (editor); }, 3000,
                       [&ctx] { ctx.complete (ctx.verdict()); },
                       "a click on the dim left bus 1's compressor editor open");
    });
    return std::nullopt;
   #endif
}

// The console takes a press that comes a moment after a press on a dim for the
// same press, so the runner starts the next case only once that moment is over:
// its first click on the console lands.
std::optional<ScenarioResult> runNativeConsoleDimDismissThenClick (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");
    if (host.panelShown ("console") != 1 || host.consoleControlPoint ("bus.0.comp.ratio").empty())
        return ScenarioResult::skip ("requires the console on screen with bus 1's ratio keys drawn");

    ctx.expect (host.consoleCover() <= 0.0f, "the previous case left the console dimmed at the first click");
    auto& bus = ctx.session().bus (0).strip;
    keepComp (ctx, bus.comp, bus.compEnabled);
    bus.comp.set (CompParamId::BusRatio, 0.0f);
    ctx.expect (host.panelClick ("console", "bus.0.comp.ratio"), "the console has no ratio keys on bus 1");
    ctx.waitUntil ([&bus] { return std::lround (bus.comp.get (CompParamId::BusRatio)) == 1; }, 2000,
                   [&ctx] { ctx.complete (ctx.verdict()); },
                   "the case's first click, on bus 1's middle ratio key, did not pick 4:1");
    return std::nullopt;
   #endif
}

std::optional<ScenarioResult> runNativeConsoleMasterComp (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");

    auto& master = ctx.session().master();
    keepComp (ctx, master.comp, master.compEnabled);
    master.compEnabled.store (false);
    master.comp.set (CompParamId::BusThreshold, -20.0f);
    const console::EditorRef editor { console::EditorKind::masterComp, 0 };
    ctx.cleanup ([&host, editor]
    {
        drainModals (host);
        if (host.consoleEditorOpen (editor)) host.toggleConsoleEditor (editor);
    });

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.dragStripComp (GuiHost::StripKind::Master, 0, "bus_threshold", 30),
                    "the console has no threshold knob on the master");
    }, [&host] { return ! host.consoleControlPoint ("master.comp.threshold").empty(); },
       "the native console never drew the master's threshold knob" });

    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelClick ("console", "master.comp.editor"), "the console has no COMP header on the master");
    }, [&master]
    {
        return master.comp.get (CompParamId::BusThreshold) > -20.0f && master.compEnabled.load (std::memory_order_relaxed);
    }, "a drag up on the master's threshold knob did not raise the threshold and engage the compressor" });

    steps->push_back ({ 0, [&host, editor] { host.toggleConsoleEditor (editor); },
                        [&host, editor] { return host.consoleEditorOpen (editor); },
                        "a click on the master COMP label did not open its editor" });

    steps->push_back ({ 0, [] {}, [&host, editor] { return ! host.consoleEditorOpen (editor); },
                        "the master COMP editor did not close" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

std::optional<ScenarioResult> runNativeConsoleCompKey (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");

    auto& session = ctx.session();
    auto& track = session.track (0).strip;
    auto& loopSource = session.track (2).strip;
    auto& bus = session.bus (0).strip;
    for (auto* source : { &track.compKeySource, &loopSource.compKeySource, &bus.compKeySource })
    {
        ctx.keep (*source);
        source->store (ChannelStripParams::kNoKeySource);
    }
    ctx.keep (track.compKeyListen);
    track.compKeyListen.store (false);
    if (! ctx.expect (session.setTrackKeySource (2, 0), "could not set up a potential key loop"))
        return ctx.verdict();
    ctx.cleanup ([&host, tapeTrack = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip()]
    {
        drainModals (host);
        host.restoreTrackFocus (tapeTrack, focused);
    });

    auto steps = std::make_shared<std::vector<Step>>();
    const auto drawn = [&host] (const char* panel, std::string item)
    {
        return [&host, panel, item = std::move (item)]
        {
            return menuHas (host, item) && host.panelFrames (panel).value_or (0) > 0;
        };
    };
    const auto open = [&] (const std::string& header)
    {
        steps->push_back ({ 0, [&host, &ctx, header]
        {
            ctx.expect (host.panelRightClick ("console", header), "could not open " + header);
        }, [&host, header]
        {
            return host.consoleCover() <= 0.0f && host.contextMenuItems().empty()
                && host.panelFrames ("console").value_or (0) >= 2
                && ! host.consoleControlPoint (header).empty();
        }, "the console did not expose " + header, {}, kSettleBoundMs });
        steps->push_back ({ 0, [&host, &ctx]
        {
            ctx.expect (host.clickContextMenuItem ("Sidechain"), "could not open Sidechain");
        }, drawn ("context-menu", "Sidechain"), header + " menu has no Sidechain" });
    };

    open ("track.0.comp.editor");
    steps->push_back ({ 0, [&host, &ctx]
    {
        const auto& live = ctx.session();
        ctx.expect (! host.contextMenuItemEnabled (console::menus::trackMenuLabel (live, 0)),
                    "the channel offered itself as a sidechain source");
        ctx.expect (! host.contextMenuItemEnabled (console::menus::trackMenuLabel (live, 2)),
                    "the channel offered a key loop");
        ctx.expect (host.clickContextMenuItem (console::menus::trackMenuLabel (live, 1)), "could not pick Track 2");
    }, drawn ("context-submenu", console::menus::trackMenuLabel (ctx.session(), 1)), "the sidechain list did not open" });
    steps->push_back ({ 0, [] {}, [&host, &track]
    {
        return track.compKeySource.load() == 1 && host.contextMenuItems().empty()
            && ! host.consoleControlPoint ("track.0.comp.key").empty();
    }, "the channel did not draw its Track 2 sidechain badge" });
    // The console refuses an accessible action while a dim covers it, and its
    // accessible tree catches up with a newly drawn badge only on its next
    // rebuild. A refused action changes nothing, so it is tried until the menu opens.
    steps->push_back ({ 0, [] {}, [&host]
    {
        return host.consoleAccessibleAction ("track.0.comp.key", "showMenu");
    }, "the badge has no accessible COMP menu" });
    steps->push_back ({ 0, [] {}, [&host]
    {
        return menuHas (host, "SC Listen") && host.clickContextMenuItem ("SC Listen");
    }, "the accessible SC Listen row never became clickable" });
    steps->push_back ({ 0, [] {}, [&track] { return track.compKeyListen.load(); },
                        "the channel did not switch on SC Listen" });

    open ("track.0.comp.editor");
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.clickContextMenuItem ("None"), "could not clear the channel's sidechain");
    }, drawn ("context-submenu", "None"), "the sidechain list has no None option" });
    steps->push_back ({ 0, [] {}, [&track]
    {
        return track.compKeySource.load() == ChannelStripParams::kNoKeySource && track.compKeyListen.load();
    }, "clearing the sidechain did not keep SC Listen on" });

    open ("bus.0.comp.editor");
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.clickContextMenuItem (console::menus::trackMenuLabel (ctx.session(), 0)),
                    "could not key bus 1 from Track 1");
    }, drawn ("context-submenu", console::menus::trackMenuLabel (ctx.session(), 0)),
       "the bus sidechain list did not open" });
    steps->push_back ({ 0, [] {}, [&host, &bus]
    {
        return bus.compKeySource.load() == 0 && ! host.consoleControlPoint ("bus.0.comp.key").empty();
    }, "the bus did not draw its Track 1 sidechain badge" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar nativeConsoleComp { Scenario {
    "gui.native_console_comp", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleComp (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleBusComp { Scenario {
    "gui.native_console_bus_comp", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleBusComp (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleDimDismiss { Scenario {
    "gui.native_console_dim_dismiss", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleDimDismiss (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleDimDismissThenClick { Scenario {
    "gui.native_console_dim_dismiss_then_click", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleDimDismissThenClick (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleMasterComp { Scenario {
    "gui.native_console_master_comp", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleMasterComp (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleCompKey { Scenario {
    "gui.native_console_comp_key", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleCompKey (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
