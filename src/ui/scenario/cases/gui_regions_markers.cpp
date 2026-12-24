#include "../GuiScenarioSupport.h"
#include "../../AppConfig.h"
#include "../../../engine/audiofile/FileWriter.h"
#include "../../../engine/audiofile/FileReader.h"
#include "../../../session/RegionEditActions.h"
#include "../../../session/SessionSerializer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
std::optional<ScenarioResult> runAudioAutomationGestures (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    const auto originalDir = currentSessionDirectory (session);
    const auto originalPlayhead = engine.getTransport().getPlayhead();
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save session");
    ctx.cleanup ([&host, &engine, &session, originalDir, originalPlayhead, restore]
    {
        engine.stop();
        drainModals (host);
        host.closeAudioEditor();
        host.openSession (restore);
        applySessionDirectory (session, originalDir);
        engine.getTransport().locate (originalPlayhead);
    });
    const auto source = ctx.tempDir() / "Automation.wav";
    dusk::audio::WriteSpec spec;
    spec.sampleRate = 48000;
    spec.numChannels = 1;
    auto writer = dusk::audio::FileWriter::create (source, spec);
    std::vector<float> signal (48000, 0.5f);
    const float* channels[] = { signal.data() };
    if (! writer || ! writer->write (channels, 1, 48000) || ! writer->flush())
        return ScenarioResult::fail ("could not write editor fixture");
    writer.reset();
    const auto read = [] (const std::filesystem::path& path)
    {
        std::ifstream input (path, std::ios::binary);
        return std::string (std::istreambuf_iterator<char> (input), std::istreambuf_iterator<char>());
    };
    const auto originalBytes = read (source);
    auto& track = session.track (0);
    track.frozen.store (false);
    track.regions.clear();
    AudioRegion region;
    region.file = decltype (region.file) (source.string());
    region.lengthInSamples = 48000;
    track.regions.push_back (region);
    session.audioEditorSnap = false;
    if (! host.openAudioEditor (0, 0)) return ScenarioResult::fail ("audio editor unavailable");
    auto& lane = track.automationLanes[(size_t) AutomationParam::FaderDb];
    lane.publishPoints ({});
    track.automationMode.store ((int) AutomationMode::Off);
    const auto pointer = [&host, &ctx] (std::int64_t sample, float value, bool down, int modifiers = 0)
    {
        const auto point = host.audioAutomationPoint (sample, value);
        if (ctx.expect (point.size() == 2, "automation point geometry unavailable"))
            ctx.expect (host.audioEditorPointer (point[0], point[1], down, modifiers), "automation pointer failed");
    };
    const auto onePoint = [&ctx, &lane] (std::int64_t time, float value)
    {
        const auto& points = lane.pointsConst();
        if (ctx.expect (points.size() == 1, "expected one automation point"))
            ctx.expect (std::abs (points[0].timeSamples - time) < 128 && std::abs (points[0].value - value) < 0.01f,
                        "automation point time/value differs from gesture");
    };
    const auto stroke = [pointer]
    {
        pointer (6000, 0.2f, true);
        pointer (12000, 0.5f, true);
        pointer (18000, 0.8f, true);
        pointer (24000, 0.3f, true);
        pointer (24000, 0.3f, false);
    };
    auto drawn = std::make_shared<std::vector<AutomationPoint>>();
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 400, [] {}, [&host] { return host.clickAudioEditorButton ("Auto: Off"); },
                        "automation picker unavailable", {}, kSettleBoundMs });
    steps->push_back ({ 150, [] {}, [&host] { return host.clickContextMenuItem ("Fader (dB)"); },
                        "fader lane unavailable", {}, kSettleBoundMs });
    steps->push_back ({ 150, [pointer] { pointer (12000, 0.25f, true); pointer (12000, 0.25f, false); } });
    steps->push_back ({ 150, [onePoint, &track, &ctx, pointer]
    {
        onePoint (12000, 0.25f);
        ctx.expect (track.automationMode.load() == (int) AutomationMode::Read, "adding a point did not arm READ");
        pointer (12000, 0.25f, true); pointer (24000, 0.75f, true); pointer (24000, 0.75f, false);
    } });
    steps->push_back ({ 150, [onePoint, pointer]
    { onePoint (24000, 0.75f); pointer (24000, 0.75f, true, 4); pointer (24000, 0.75f, false, 4); } });
    steps->push_back ({ 150, [&lane, &ctx, &host, &track]
    {
        ctx.expect (lane.pointsConst().empty(), "right-click did not delete point");
        track.automationMode.store ((int) AutomationMode::Write);
        ctx.expect (host.clickAudioEditorButton ("Draw"), "Draw toolbar button unavailable");
    } });
    steps->push_back ({ 150, [stroke] { stroke(); } });
    steps->push_back ({ 150, [&lane, &ctx, &track, &host, drawn]
    {
        *drawn = lane.pointsConst();
        if (ctx.expect (drawn->size() >= 3, "freehand stroke did not retain its shape"))
        {
            ctx.expect (std::abs (drawn->front().timeSamples - 6000) < 128
                        && std::abs (drawn->front().value - 0.2f) < 0.01f
                        && std::abs (drawn->back().timeSamples - 24000) < 128
                        && std::abs (drawn->back().value - 0.3f) < 0.01f, "stroke endpoints differ from gesture");
            ctx.expect (std::is_sorted (drawn->begin(), drawn->end(), [] (const auto& a, const auto& b)
                        { return a.timeSamples < b.timeSamples; }), "stroke points are not sorted");
            ctx.expect (std::any_of (drawn->begin(), drawn->end(), [] (const auto& point)
                        { return point.value > 0.78f; }), "stroke lost its peak");
        }
        ctx.expect (track.automationMode.load() == (int) AutomationMode::Read, "drawing did not replace WRITE with READ");
        ctx.expect (host.clickAudioEditorButton ("Undo"), "stroke Undo unavailable");
    } });
    steps->push_back ({ 150, [&lane, &ctx, &host]
    {
        ctx.expect (lane.pointsConst().empty(), "stroke was not one undo step");
        ctx.expect (host.clickAudioEditorButton ("Redo"), "stroke Redo unavailable");
    } });
    steps->push_back ({ 150, [&lane, &ctx, &engine, drawn]
    {
        ctx.expect (lane.pointsConst() == *drawn, "Redo did not restore stroke");
        engine.play();
    } });
    steps->push_back ({ 200, [&engine, &ctx, pointer]
    {
        ctx.expect (! engine.getTransport().isStopped(), "transport did not start for editing guard");
        pointer (30000, 0.9f, true);
        pointer (36000, 0.1f, true);
        pointer (36000, 0.1f, false);
    } });
    steps->push_back ({ 150, [&lane, &track, &ctx, &engine, drawn]
    {
        ctx.expect (lane.pointsConst() == *drawn, "gesture begun during playback edited automation");
        ctx.expect (track.regions.size() == 1 && track.regions[0].timelineStart == 0
                    && track.regions[0].lengthInSamples == 48000, "blocked drawing changed region");
        engine.stop();
    } });
    steps->push_back ({ 150, [&engine, &ctx, read, source, originalBytes]
    {
        ctx.expect (engine.getTransport().isStopped(), "transport did not stop");
        ctx.expect (read (source) == originalBytes, "automation modified source audio");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar audioAutomationGestures { Scenario {
    "gui.audio_automation_gestures", { "gui", "automation" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runAudioAutomationGestures (host, ctx); }
} };

std::optional<ScenarioResult> runMiniTimelineMarkers (GuiHost& host, ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    if (! transport.isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (engine.getStage() != AudioEngine::Stage::Recording && engine.getStage() != AudioEngine::Stage::Mixing)
        return ScenarioResult::skip ("requires a stage with the mini timeline");
    for (int track = 0; track < Session::kNumTracks; ++track)
        if (! session.track (track).regions.empty() || ! session.track (track).midiRegions.current().empty())
            return ScenarioResult::skip ("requires an empty arrangement");
    const auto markers = session.getMarkers();
    const auto playhead = transport.getPlayhead();
    const bool shown = host.setTimelineShown (false);
    ctx.cleanup ([&host, &session, &transport, markers, playhead, shown]
    {
        host.closeAudioSettings();
        drainModals (host);
        host.captureMiniMarkers (false);
        session.getMarkers() = markers;
        transport.locate (playhead);
        host.setTimelineShown (shown);
    });
    const double rate = engine.getCurrentSampleRate();
    session.getMarkers().clear();
    const std::array<const char*, 3> names { "Verse##1", "Chorus 日本語", "Outro" };
    for (int index = 0; index < 3; ++index)
    {
        Marker marker;
        marker.name = decltype (marker.name)::fromUTF8 (names[(size_t) index]);
        marker.timelineSamples = (std::int64_t) ((10 + index * 15) * rate);
        marker.colour = decltype (marker.colour) (0xff906030);
        session.getMarkers().push_back (std::move (marker));
    }
    transport.locate (0);
    if (! host.captureMiniMarkers (true)) return ScenarioResult::fail ("mini timeline is unavailable");
    auto baseline = std::make_shared<std::vector<MiniMarkerPaint>>();
    const auto check = [&ctx, &host, baseline, names] (int active)
    {
        const auto rows = host.miniMarkerPaint();
        if (! ctx.expect (rows.size() == 3 && baseline->size() == 3, "mini timeline did not paint every marker")) return;
        const auto brightness = [] (std::uint32_t colour)
        { return ((colour >> 16) & 255) + ((colour >> 8) & 255) + (colour & 255); };
        for (int index = 0; index < 3; ++index)
        {
            const auto& row = rows[(size_t) index];
            const auto& dim = (*baseline)[(size_t) index];
            ctx.expect (row.name == names[(size_t) index] && row.labelWidth > 0,
                        "marker label was not painted: " + row.name + " (width " + std::to_string (row.labelWidth) + ")");
            if (index == active)
            {
                ctx.expect (brightness (row.tickColour) > brightness (dim.tickColour)
                            && brightness (row.labelColour) > brightness (dim.labelColour), "current section was not brightened");
                ctx.expect (row.tickHeight > dim.tickHeight && row.tickWidth > dim.tickWidth,
                            "current marker tick was not emphasized");
            }
            else
                ctx.expect (row.tickColour == dim.tickColour && row.labelColour == dim.labelColour
                            && std::abs (row.tickHeight - dim.tickHeight) < 0.001f
                            && std::abs (row.tickWidth - dim.tickWidth) < 0.001f, "inactive marker was highlighted");
        }
    };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 350, [&host, &ctx, rate]
    { ctx.expect (host.clickMiniSample ((std::int64_t) (5 * rate)), "mini timeline seek failed"); } });
    steps->push_back ({ 200, [&host, &ctx, &transport, rate, baseline, check]
    {
        ctx.expect (transport.getPlayhead() > 0 && transport.getPlayhead() < (std::int64_t) (10 * rate),
                    "mini timeline did not seek before the first marker");
        *baseline = host.miniMarkerPaint();
        check (-1);
    } });
    for (int index = 0; index < 3; ++index)
    {
        steps->push_back ({ 150, [&host, &ctx, rate, index]
        { ctx.expect (host.clickMiniSample ((std::int64_t) ((20 + index * 15) * rate)), "section seek failed"); } });
        steps->push_back ({ 200, [check, index] { check (index); } });
    }
    steps->push_back ({ 150, [&host, &ctx]
    { ctx.expect (host.clickMiniMarker (0), "visible marker label did not receive a click"); } });
    steps->push_back ({ 200, [&ctx, &session, &transport, check]
    {
        ctx.expect (transport.getPlayhead() == session.getMarkers()[0].timelineSamples, "marker label did not seek exactly to the marker");
        check (0);
    } });
    steps->push_back ({ 150, [&host, &ctx]
    { ctx.expect (host.openAudioSettings(), "could not cover the mini timeline with a modal"); } });
    steps->push_back ({ 350, [&host, &ctx]
    {
        ctx.expect (! host.clickMiniMarker (0), "covered mini timeline still accepts native input");
        ctx.expect (host.inputAudioSettings ("escape"), "could not dismiss audio settings");
    } });
    const auto markerReady = [&host]
    {
        const auto rows = host.miniMarkerPaint();
        return host.modalStackEmpty() && rows.size() > 1 && rows[1].labelWidth > 0
            && host.panelFrames ("mini-timeline").value_or (0) >= 2;
    };
    const auto markerReached = [&session, &transport]
    { return session.getMarkers().size() > 1 && transport.getPlayhead() == session.getMarkers()[1].timelineSamples; };
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickMiniMarker (1), "reopened marker did not accept a click"); },
    markerReady, "mini timeline did not repaint its markers after the modal closed" });
    steps->push_back ({ 0, [] {}, markerReached, "reopened marker did not seek" });
    steps->push_back ({ 150, [&host] { host.setTimelineShown (true); } });
    steps->push_back ({ 200, [&host, &ctx]
    {
        ctx.expect (! host.clickMiniMarker (1), "expanded timeline left its native mini window open");
        host.setTimelineShown (false);
    } });
    steps->push_back ({ 350, [&host, &session, rate]
    {
        session.getMarkers()[0].timelineSamples = static_cast<std::int64_t> (12 * rate);
        session.getMarkers()[0].name = decltype (Marker::name)::fromUTF8 ("Moved##日本語");
        session.getMarkers()[0].colour = decltype (session.getMarkers()[0].colour) (0xff308090);
        host.captureMiniMarkers (true);
    } });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickMiniMarker (0), "moved marker label did not accept native input"); },
    [&host]
    {
        const auto rows = host.miniMarkerPaint();
        return rows.size() == 3 && rows[0].name == "Moved##日本語" && rows[0].labelWidth > 0;
    }, "direct marker edit did not refresh the native view" });
    steps->push_back ({ 0, [] {}, [&session, &transport]
    { return transport.getPlayhead() == session.getMarkers()[0].timelineSamples; }, "moved marker hit geometry was stale" });
    steps->push_back ({ 200, [&host]
    { host.raiseAlert ("Marker navigation", "Return to the mini timeline after closing this message."); } });
    steps->push_back ({ 200, [&host, &ctx]
    {
        ctx.expect (host.modalBodyOnTop(), "closing the mini timeline covered the modal");
        ctx.expect (! host.clickMiniMarker (0), "mini timeline accepts native input behind the alert");
        ctx.expect (host.pressPeerKey ("escape"), "the covering alert did not accept Escape");
    }, [&host] { return host.modalHasKeyboardFocus(); },
       "closing the mini timeline took focus from the modal", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickMiniMarker (1), "reopened marker did not accept a click after the alert"); },
    markerReady, "mini timeline did not repaint its markers after the alert" });
    steps->push_back ({ 0, [] {}, markerReached, "reopened marker did not seek after the alert" });

    // The strip rereads the regions only when the session counts an edit, as
    // every region edit, its undo and its redo do, and then at once.
    auto shownEnd = std::make_shared<std::int64_t> (-1);
    auto placed = std::make_shared<AudioRegion>();
    steps->push_back ({ 0, [&host, &ctx, &session, &engine, rate, shownEnd, placed]
    {
        auto& track = session.track (0);
        ctx.keep (track.mode);
        ctx.keep (track.frozen);
        ctx.cleanup ([&session, &engine]
        {
            engine.getUndoManager().clearUndoHistory();
            session.track (0).regions.clear();
            engine.getPlaybackEngine().preparePlayback();
        });
        track.mode.store ((int) Track::Mode::Mono);
        track.frozen.store (false);
        const auto length = static_cast<std::int64_t> (rate);
        const auto path = ctx.tempDir() / "mini-extent.wav";
        auto writer = dusk::audio::FileWriter::create (path, { rate, 1, 24 });
        std::vector<float> silence (static_cast<std::size_t> (length), 0.0f);
        const float* channels[] { silence.data() };
        if (! ctx.expect (writer != nullptr && writer->write (channels, 1, length), "could not write the region fixture"))
            return;
        writer.reset();
        placed->file = decltype (placed->file) (path.u8string().c_str());
        placed->lengthInSamples = length;
        placed->numChannels = 1;
        track.regions = { *placed };
        session.noteRegionsEdited();
        engine.getUndoManager().clearUndoHistory();
        *shownEnd = host.miniTimelineEnd();
    } });
    steps->push_back ({ 700, [&host, &ctx, &session, rate, shownEnd]
    {
        ctx.expect (host.miniTimelineEnd() == *shownEnd,
                    "the mini timeline's end moved with no change to the session's regions");
        session.track (0).regions[0].timelineStart = static_cast<std::int64_t> (300 * rate);
    } });
    steps->push_back ({ 700, [&host, &ctx, &session, &engine, rate, shownEnd, placed]
    {
        ctx.expect (host.miniTimelineEnd() == *shownEnd,
                    "the mini timeline reread the regions though the session counted no edit");
        session.track (0).regions[0] = *placed;
        auto moved = *placed;
        moved.timelineStart = static_cast<std::int64_t> (300 * rate);
        engine.getUndoManager().beginNewTransaction ("Move region");
        ctx.expect (engine.getUndoManager().perform (new RegionEditAction (session, engine, 0, 0, *placed, moved)),
                    "the region move was refused");
    } });
    const auto expectEnd = [&host, &ctx, rate, shownEnd] (bool moved, const std::string& after)
    {
        const auto end = host.miniTimelineEnd();
        ctx.expect (moved ? end >= static_cast<std::int64_t> (301 * rate) : end == *shownEnd,
                    "the mini timeline ends at sample " + std::to_string (end) + " after " + after);
    };
    steps->push_back ({ 150, [&engine, expectEnd]
    {
        expectEnd (true, "a region move to 300 s");
        engine.getUndoManager().undo();
    } });
    steps->push_back ({ 150, [&engine, expectEnd]
    {
        expectEnd (false, "undoing the move");
        engine.getUndoManager().redo();
    } });
    steps->push_back ({ 150, [expectEnd] { expectEnd (true, "redoing the move"); } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar miniTimelineMarkers { Scenario {
    "gui.mini_timeline_markers", { "gui", "tape" }, Needs::Engine | Needs::Gui,
    {}, {}, 25000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMiniTimelineMarkers (host, ctx); }
} };

// The strip holds the keyboard on Linux after it opens, so a shortcut matched on
// the character it types has to keep working from there.
std::optional<ScenarioResult> runMiniTimelineKeys (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    if (! transport.isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (engine.getStage() != AudioEngine::Stage::Recording && engine.getStage() != AudioEngine::Stage::Mixing)
        return ScenarioResult::skip ("requires a stage with the mini timeline");
    const auto playhead = transport.getPlayhead();
    const bool shown = host.setTimelineShown (false);
    ctx.cleanup ([&host, &transport, playhead, shown]
    {
        drainModals (host);
        transport.locate (playhead);
        host.setTimelineShown (shown);
    });
    const auto rate = engine.getCurrentSampleRate();
    transport.locate ((std::int64_t) (5 * rate));
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 350, [&host, &ctx]
    { ctx.expect (host.pressMiniKey ("."), "the mini timeline did not take '.'"); } });
    steps->push_back ({ 200, [&host, &ctx, &transport]
    {
        ctx.expect (transport.getPlayhead() == 0, "'.' at the mini timeline did not rewind");
        ctx.expect (host.pressMiniKey ("shift + /"), "the mini timeline did not take '?'");
    } });
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.shortcutsOpen(), "'?' at the mini timeline did not open Keyboard Shortcuts"); } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar miniTimelineKeys { Scenario {
    "gui.mini_timeline_keys", { "gui", "tape" }, Needs::Engine | Needs::Gui,
    {}, {}, 8000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMiniTimelineKeys (host, ctx); }
} };

std::optional<ScenarioResult> runTapeRuler (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& transport = engine.getTransport();
    if (! transport.isStopped()) return ScenarioResult::skip ("requires stopped transport");
    if (engine.getStage() != AudioEngine::Stage::Recording && engine.getStage() != AudioEngine::Stage::Mixing)
        return ScenarioResult::skip ("requires a stage with the timeline");
    if (! host.modalStackEmpty() || ! session.getMarkers().empty() || session.tempoMap.points().size() > 1)
        return ScenarioResult::skip ("requires an unobstructed ruler");
    const std::array<std::int64_t, 6> saved { transport.getPlayhead(), transport.getLoopStart(), transport.getLoopEnd(),
        transport.getPunchIn(), transport.getPunchOut(), session.lastClickedTimelineSample.load() };
    const bool loop = transport.isLoopEnabled(), punch = transport.isPunchEnabled(), snap = session.snapToGrid;
    const bool shown = host.setTimelineShown (true);
    ctx.cleanup ([&host, &session, &transport, saved, loop, punch, snap, shown]
    {
        host.tapeRulerPointer (0.18f, false);
        drainModals (host);
        transport.setLoopRange (saved[1], saved[2]);
        transport.setLoopEnabled (loop);
        transport.setPunchRange (saved[3], saved[4]);
        transport.setPunchEnabled (punch);
        transport.locate (saved[0]);
        session.lastClickedTimelineSample.store (saved[5]);
        session.snapToGrid = snap;
        host.setTimelineShown (shown);
    });
    transport.placeLoopRange (0, 0);
    transport.placePunchRange (0, 0);
    session.snapToGrid = false;
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 300, [&host, &ctx]
    {
        ctx.expect (host.tapeRulerPointer (0.18f, true), "ruler click failed");
        ctx.expect (host.tapeWheel (0.18f, 0.0f, false, false), "wheel release failed");
        const auto diff = host.launchStateDiff();
        ctx.expect (std::find (diff.begin(), diff.end(), "pointer button still held") == diff.end(),
                    "wheel release left a stale pointer press");
    } });
    steps->push_back ({ 150, [&host, &ctx, &transport, &session]
    {
        const auto expected = host.tapeRulerSample (0.18f);
        ctx.expect (expected > 0 && transport.getPlayhead() == expected, "ruler click did not seek");
        ctx.expect (session.lastClickedTimelineSample.load() == expected, "ruler click did not remember the stop-return point");
    } });
    const auto drag = [&host, &ctx, steps] (float from, float to, bool shift)
    {
        steps->push_back ({ 150, [&host, &ctx, from, shift]
        { ctx.expect (host.tapeRulerPointer (from, true, shift), "ruler drag did not start"); } });
        steps->push_back ({ 150, [&host, to, shift] { host.tapeRulerPointer (to, true, shift); } });
        steps->push_back ({ 150, [&host, to, shift] { host.tapeRulerPointer (to, false, shift); } });
    };
    drag (0.3f, 0.5f, false);
    steps->push_back ({ 150, [&host, &ctx, &transport]
    {
        ctx.expect (! transport.isLoopEnabled() && transport.getLoopStart() == 0 && transport.getLoopEnd() == 0,
                    "drag committed a loop before the menu choice");
        ctx.expect (host.clickContextMenuItem ("Set loop here"), "range menu lacks Set loop here");
    } });
    const auto checkLoop = [&host, &ctx, &transport]
    {
        ctx.expect (transport.isLoopEnabled() && transport.getLoopStart() == host.tapeRulerSample (0.3f)
                    && transport.getLoopEnd() == host.tapeRulerSample (0.5f), "loop does not match the dragged range");
    };
    steps->push_back ({ 150, checkLoop });
    drag (0.8f, 0.65f, true);
    steps->push_back ({ 150, [&host, &ctx, checkLoop]
    {
        checkLoop();
        ctx.expect (host.clickContextMenuItem ("Cancel"), "range menu lacks Cancel");
    } });
    steps->push_back ({ 150, checkLoop });
    drag (0.55f, 0.7f, false);
    steps->push_back ({ 150, [&host, &ctx, &transport]
    {
        ctx.expect (! transport.isPunchEnabled(), "drag committed punch before the menu choice");
        ctx.expect (host.clickContextMenuItem ("Set punch in / out here"), "range menu lacks punch placement");
    } });
    steps->push_back ({ 150, [&host, &ctx, &transport, checkLoop]
    {
        checkLoop();
        ctx.expect (transport.isPunchEnabled() && transport.getPunchIn() == host.tapeRulerSample (0.55f)
                    && transport.getPunchOut() == host.tapeRulerSample (0.7f), "punch does not match the dragged range");
    } });
    steps->push_back ({ 150, [&host, &ctx, &engine, &session]
    {
        const auto before = session.tempoMap.points();
        auto& undo = engine.getUndoManager();
        ctx.cleanup ([&engine, before]
        {
            engine.setTempoPoints (before);
            engine.getUndoManager().clearUndoHistory();
        });
        const auto start = host.tapeRulerSample (0.2f);
        const auto moved = host.tapeRulerSample (0.25f);
        undo.beginNewTransaction ("Add tempo point");
        undo.perform (new SetTempoMapAction (engine, before, { { 0, session.tempoBpm.load() }, { start, 110.0f } }));
        const auto pointAt = [&session] (std::int64_t sample)
        {
            const auto& points = session.tempoMap.points();
            return points.size() == 2 && points.back().timelineSamples == sample;
        };
        host.tapeRulerPointer (0.2f, true);
        host.tapeRulerPointer (0.25f, true);
        ctx.expect (pointAt (moved), "tempo point preview did not move");
        host.pressPeerKey ("command + Z", controlCharacter ('z'));
        ctx.expect (pointAt (moved), "undo changed the tempo map during a drag");
        host.tapeRulerPointer (0.25f, false);
        host.pressPeerKey ("command + Z", controlCharacter ('z'));
        ctx.expect (pointAt (start), "undo after release did not restore the original tempo point");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar tapeRuler { Scenario {
    "gui.tape_ruler", { "gui", "tape" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTapeRuler (host, ctx); }
} };

// The ruler's tempo items ask for a BPM: a starting tempo on bar 1, a change on an empty
// spot, a new tempo on a change that is there. Text that is not a number and an untouched
// OK change nothing, a number outside the range is held to it, and each edit is one undo
// step.
std::optional<ScenarioResult> runTapeTempoPrompts (GuiHost& host, ScenarioContext& ctx)
{
    AudioRegion region;
    if (auto early = seedTapeRegion (host, ctx, region)) return early;
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    ctx.keep (session.tempoBpm);
    ctx.cleanup ([&engine, points = session.tempoMap.points()] { engine.setTempoPoints (points); });
    session.tempoBpm.store (120.0f);
    engine.setTempoPoints ({});
    engine.getUndoManager().clearUndoHistory();

    static constexpr float kBarOne = 0.01f, kChange = 0.5f;
    const auto change = host.tapeRulerSample (kChange);
    if (change <= 0) return ScenarioResult::fail ("tape ruler geometry unavailable");
    auto steps = std::make_shared<std::vector<Step>>();
    const auto pick = [&host, &ctx, steps] (float at, const std::string& item)
    {
        steps->push_back ({ 200, [&host, &ctx, at]
        {
            ctx.expect (host.tapeRulerPointer (at, true, 4) && host.tapeRulerPointer (at, false, 4),
                        "the ruler did not take a right-click");
        } });
        steps->push_back ({ 200, [] {}, [&host, item] { return host.clickContextMenuItem (item); },
                            "the ruler's menu has no " + item, {}, kSettleBoundMs });
    };
    const auto answer = [&host, &ctx, steps] (const std::string& text)
    {
        steps->push_back ({ 300, [&host, &ctx, text]
        {
            if (! ctx.expect (host.focusModalTextInput(), "no tempo prompt opened for '" + text + "'")) return;
            if (! text.empty())
                ctx.expect (host.pressPeerKey ("command + A"), "the tempo prompt did not accept Select All");
            for (const char character : text)
                ctx.expect (host.pressPeerKey (std::string (1, character), character), "the tempo prompt rejected a character");
            ctx.expect (host.pressPeerKey ("return"), "the tempo prompt did not accept Return");
        } });
    };
    const auto check = [&host, &ctx, &session] (const std::vector<TempoPoint>& expected, const std::string& after)
    {
        ctx.expect (host.modalStackEmpty(), after + " left the prompt open");
        std::string held;
        const auto& points = session.tempoMap.points();
        for (const auto& point : points)
            held += " " + std::to_string (point.timelineSamples) + "@" + std::to_string (point.bpm);
        ctx.expect (std::equal (points.begin(), points.end(), expected.begin(), expected.end(),
                                [] (const TempoPoint& a, const TempoPoint& b)
                                { return a.timelineSamples == b.timelineSamples && std::abs (a.bpm - b.bpm) < 1.0e-3f; }),
                    after + " left the tempo map at" + (held.empty() ? std::string (" nothing") : held));
    };
    const auto expectTempo = [steps, check] (std::vector<TempoPoint> expected, const std::string& after)
    { steps->push_back ({ 300, [check, expected, after] { check (expected, after); } }); };

    pick (kBarOne, "Set starting tempo...");
    answer ("96.5");
    expectTempo ({ { 0, 96.5f } }, "a starting tempo");
    pick (kBarOne, "Set tempo...");
    answer ("");
    expectTempo ({ { 0, 96.5f } }, "an untouched OK");
    pick (kChange, "Set tempo here...");
    answer ("fast");
    expectTempo ({ { 0, 96.5f } }, "a word for a tempo");
    pick (kChange, "Set tempo here...");
    answer ("142");
    expectTempo ({ { 0, 96.5f }, { change, 142.0f } }, "a tempo change");
    pick (kChange, "Set tempo...");
    answer ("999");
    expectTempo ({ { 0, 96.5f }, { change, 300.0f } }, "a tempo past the range");
    steps->push_back ({ 600, [&host, &ctx]
    {
        for (int click = 0; click < 2; ++click)
            ctx.expect (host.tapeRulerPointer (kChange, true) && host.tapeRulerPointer (kChange, false),
                        "the tempo change did not take a click");
    } });
    answer ("88");
    expectTempo ({ { 0, 96.5f }, { change, 88.0f } }, "a double-clicked change");
    steps->push_back ({ 200, [&engine, check, change]
    {
        auto& undo = engine.getUndoManager();
        undo.undo();
        check ({ { 0, 96.5f }, { change, 300.0f } }, "one undo");
        undo.undo();
        undo.undo();
        check ({ { 0, 96.5f } }, "three undos");
        undo.undo();
        check ({}, "four undos");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar tapeTempoPrompts { Scenario {
    "gui.tape_tempo_prompts", { "gui", "tape" }, Needs::Engine | Needs::Gui,
    {}, {}, 20000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTapeTempoPrompts (host, ctx); }
} };

std::optional<ScenarioResult> runTimelineDrawer (GuiHost& host, ScenarioContext& ctx)
{
    const bool expanded = host.timelineViewMatches (true);
    const auto launchScale = static_cast<float> (host.uiScale());
    ctx.cleanup ([&host, expanded, launchScale]
    {
        if (! host.timelineViewMatches (expanded)) host.pressKey ("T", 't');
        host.restoreUiScale (launchScale);
    });
    ctx.expect (host.timelineViewMatches (false), "the timeline is not collapsed at launch");
    const auto anyCompact = [&host]
    {
        for (int track = 0; track < Session::kNumTracks; ++track)
            if (host.stripCompact (track)) return true;
        return false;
    };
    const auto toggle = [&host, &ctx]
    {
        auto steps = std::make_shared<std::vector<Step>>();
        auto moveResize = std::make_shared<GuiHost::MoveResizeProbe>();
        for (int toggleIndex = 0; toggleIndex < 4; ++toggleIndex)
        {
            const bool show = toggleIndex % 2 == 0;
            const bool useTimelineKey = toggleIndex < 2;
            steps->push_back ({ 0, [&host, &ctx, useTimelineKey, moveResize]
            {
                *moveResize = host.captureConsoleMoveResize();
               #if defined (__linux__) && DUSKSTUDIO_HAS_NATIVE_UI
                if (! host.nativeWaylandWindow())
                    ctx.expect (static_cast<bool> (*moveResize), "could not observe the X11 console's geometry");
               #endif
                ctx.expect (useTimelineKey ? host.pressKey ("T", 't') : host.pressKey ("command + \\", '\\'),
                            "the timeline shortcut was not handled");
            } });
            steps->push_back ({ 100, [&host, &ctx, show, moveResize]
            {
                if (*moveResize)
                    ctx.expect ((*moveResize)().value_or (false), "X11 moved and resized the console separately");
                ctx.expect (host.timelineViewMatches (show), "the timeline visibility did not follow its toggle");
                for (int track = 0; track < Session::kNumTracks; ++track)
                    ctx.expect (host.stripCompact (track) == show,
                                "timeline expansion left the wrong layout on strip " + std::to_string (track + 1));
                ctx.expect (host.grMetersShown(), "a strip, a bus or the master lost its gain reduction reading");
            }, [moveResize] { return ! *moveResize || (*moveResize)().has_value(); },
               "the X11 console's geometry did not follow the timeline toggle", {}, 1500 });
        }
        runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    };
    if (! anyCompact())
    {
        toggle();
        return std::nullopt;
    }
    // A window too short for full-height strips compacts them on its own, which
    // would hide the timeline doing it. At the smallest UI scale the same window
    // is twice as tall in interface units.
    host.restoreUiScale (appconfig::kUiScaleMin);
    ctx.later (1000, [&ctx, anyCompact, toggle]
    {
        if (anyCompact())
        {
            ctx.complete (ScenarioResult::skip ("the window is too short for full-height strips even at the "
                                                "smallest UI scale, so the timeline cannot be seen compacting them"));
            return;
        }
        toggle();
    });
    return std::nullopt;
}

const ScenarioRegistrar timelineDrawer { Scenario {
    "gui.timeline_drawer", { "gui", "timeline" }, Needs::Engine | Needs::Gui,
    {}, {}, 10000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTimelineDrawer (host, ctx); }
} };

std::optional<ScenarioResult> runTapeNudgeKeys (GuiHost& host, ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& track = session.track (0);
    const bool expanded = host.timelineViewMatches (true);
    ctx.keep (session.tempoBpm);
    ctx.keep (session.beatsPerBar);
    ctx.keep (track.mode);
    ctx.keep (track.frozen);
    ctx.cleanup (host.preserveKeyboardFocus());
    ctx.cleanup ([&host, &ctx, &track, expanded, regions = track.regions, mode = session.editMode]
    {
        track.regions = regions;
        ctx.session().editMode = mode;
        ctx.engine().getUndoManager().clearUndoHistory();
        if (! host.timelineViewMatches (expanded)) host.pressKey ("T", 't');
    });
    session.tempoBpm.store (120.0f);
    session.beatsPerBar.store (3);
    session.editMode = EditMode::Grab;
    track.mode.store ((int) Track::Mode::Mono);
    track.frozen.store (false);
    const auto beat = static_cast<std::int64_t> (std::llround (ctx.engine().getCurrentSampleRate() / 2.0));
    const auto path = ctx.tempDir() / "nudge.wav";
    auto writer = dusk::audio::FileWriter::create (path, { ctx.engine().getCurrentSampleRate(), 1, 24 });
    if (! ctx.expect (writer != nullptr, "could not create the nudge fixture")) return ctx.verdict();
    std::vector<float> silence (static_cast<std::size_t> (beat * 2), 0.0f);
    const float* channels[] { silence.data() };
    if (! ctx.expect (writer->write (channels, 1, beat * 2), "could not write the nudge fixture")) return ctx.verdict();
    writer.reset();
    AudioRegion first;
    first.file = decltype (first.file) (path.u8string().c_str());
    first.timelineStart = beat * 4;
    first.sourceOffset = beat / 2;
    first.lengthInSamples = beat;
    auto second = first;
    second.timelineStart = beat * 12;
    track.regions = { first, second };
    ctx.engine().getUndoManager().clearUndoHistory();
    if (! expanded) host.pressKey ("T", 't');
    auto steps = std::make_shared<std::vector<Step>>();
    struct Nudge { const char* key; int beatsFromStart; };
    for (const auto nudge : { Nudge { "command + cursor right", 1 }, Nudge { "command + cursor left", 0 },
                              Nudge { "command + shift + cursor right", 3 }, Nudge { "command + shift + cursor left", 0 } })
    {
        steps->push_back ({ 500, [] {}, [&host] { return host.clickAudioRegion (0, 0); },
                            "could not select the region with a timeline click", {}, kSettleBoundMs });
        steps->push_back ({ 100, [&host, &ctx, nudge]
        { ctx.expect (host.pressKey (nudge.key), "the region nudge shortcut was not handled"); } });
        steps->push_back ({ 100, [&ctx, &track, first, second, beat, nudge]
        {
            if (ctx.expect (track.regions.size() == 2, "nudge changed the region count"))
                ctx.expect (track.regions[0].timelineStart == first.timelineStart + beat * nudge.beatsFromStart
                            && track.regions[0].sourceOffset == first.sourceOffset
                            && track.regions[0].lengthInSamples == first.lengthInSamples
                            && track.regions[1].timelineStart == second.timelineStart,
                            "nudge did not move only the selected region by the requested beat or bar");
        } });
    }
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar tapeNudgeKeys { Scenario {
    "gui.tape_nudge_keys", { "gui", "keyboard", "region" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTapeNudgeKeys (host, ctx); }
} };

int regionStartingAt (const Track& track, std::int64_t start)
{
    for (std::size_t i = 0; i < track.regions.size(); ++i)
        if (track.regions[i].timelineStart == start) return static_cast<int> (i);
    return -1;
}

// Cmd/Ctrl+D puts a copy of the selected region straight after it, and
// Cmd/Ctrl+E splits the selected region at the playhead, both through the
// window's own key handling.
std::optional<ScenarioResult> runRegionEditKeys (GuiHost& host, ScenarioContext& ctx)
{
    AudioRegion original;
    if (auto early = seedTapeRegion (host, ctx, original)) return early;
    auto& track = ctx.session().track (0);
    auto& transport = ctx.engine().getTransport();
    const auto end = original.timelineStart + original.lengthInSamples;
    const auto cut = original.timelineStart + original.lengthInSamples / 4;
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 500, [] {}, [&host] { return host.clickAudioRegion (0, 0); },
                        "could not select the region with a timeline click", {}, kSettleBoundMs });
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.pressPeerKey ("command + D", 'd'), "Cmd+D was not handled"); } });
    steps->push_back ({ 100, [&ctx, &track, original, end]
    {
        const int copy = regionStartingAt (track, end);
        if (! ctx.expect (track.regions.size() == 2 && copy >= 0, "Cmd+D did not add a region right after the original"))
            return;
        const auto& placed = track.regions[(std::size_t) copy];
        ctx.expect (placed.lengthInSamples == original.lengthInSamples && placed.sourceOffset == original.sourceOffset
                    && placed.file == original.file, "Cmd+D did not place a copy of the original");
    } });
    // Adding a region clears the selection, so Cmd+E has nothing to split yet.
    steps->push_back ({ 100, [&host, &transport, cut]
    {
        transport.locate (cut);
        host.pressPeerKey ("command + E", 'e');
    } });
    // Past the double-click window, so the second click selects rather than
    // opening the region editor.
    steps->push_back ({ 700, [&host, &ctx, &track, &transport, original, cut]
    {
        ctx.expect (track.regions.size() == 2, "Cmd+E split a region the duplicate left unselected");
        ctx.expect (host.clickAudioRegion (0, regionStartingAt (track, original.timelineStart)),
                    "could not reselect the original region");
        transport.locate (cut);
    } });
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.pressPeerKey ("command + E", 'e'), "Cmd+E was not handled"); } });
    steps->push_back ({ 100, [&ctx, &track, original, end, cut]
    {
        const int head = regionStartingAt (track, original.timelineStart);
        const int tail = regionStartingAt (track, cut);
        if (! ctx.expect (track.regions.size() == 3 && head >= 0 && tail >= 0 && regionStartingAt (track, end) >= 0,
                          "Cmd+E did not split the selected region at the playhead"))
            return;
        ctx.expect (track.regions[(std::size_t) head].lengthInSamples == cut - original.timelineStart
                    && track.regions[(std::size_t) tail].lengthInSamples == end - cut
                    && track.regions[(std::size_t) tail].sourceOffset
                           == original.sourceOffset + (cut - original.timelineStart),
                    "Cmd+E split the region somewhere other than the playhead");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar regionEditKeys { Scenario {
    "gui.region_split_duplicate_keys", { "gui", "keyboard", "region" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runRegionEditKeys (host, ctx); }
} };

// The region right-click menu: Loop region, the label prompt, Reverse region,
// a Color swatch, and Lock / Unlock region, each on the region it opened over.
std::optional<ScenarioResult> runRegionMenuItems (GuiHost& host, ScenarioContext& ctx)
{
    AudioRegion original;
    if (auto early = seedTapeRegion (host, ctx, original)) return early;
    auto& track = ctx.session().track (0);
    auto& transport = ctx.engine().getTransport();
    const auto end = original.timelineStart + original.lengthInSamples;
    const auto takesDir = ctx.tempDir() / "session" / "takes";
    auto steps = std::make_shared<std::vector<Step>>();
    const auto pick = [&host, &ctx, steps] (std::vector<std::string> path)
    {
        steps->push_back ({ 300, [] {}, [&host] { return host.clickAudioRegion (0, 0, true); },
                            "the region did not take a right-click", {}, kSettleBoundMs });
        for (const auto& item : path)
            steps->push_back ({ 200, [] {}, [&host, item] { return host.clickContextMenuItem (item); },
                                "region menu item is unavailable: " + item, {}, kSettleBoundMs });
    };
    const auto check = [&ctx, &track, steps] (std::function<bool (const AudioRegion&)> holds, std::string failure)
    {
        steps->push_back ({ 300, [&ctx, &track, holds, failure]
        { ctx.expect (track.regions.size() == 1 && holds (track.regions.front()), failure); } });
    };

    pick ({ "Loop region" });
    steps->push_back ({ 300, [&ctx, &transport, original, end]
    {
        ctx.expect (transport.isLoopEnabled() && transport.getLoopStart() == original.timelineStart
                    && transport.getLoopEnd() == end && transport.getPlayhead() == original.timelineStart,
                    "Loop region did not loop the region's span from its start");
    } });

    pick ({ "Add label..." });
    steps->push_back ({ 300, [&host, &ctx]
    {
        if (! ctx.expect (host.focusModalTextInput(), "Add label did not open a text input")) return;
        for (const char character : std::string ("verse"))
            ctx.expect (host.pressPeerKey (std::string (1, character), character), "the label input rejected a character");
        ctx.expect (host.pressPeerKey ("return"), "the label input did not accept Return");
    } });
    check ([] (const AudioRegion& r) { return r.label == "verse"; }, "the label prompt did not name the region");

    pick ({ "Reverse region" });
    steps->push_back ({ 300, [&ctx, &track, original, takesDir]
    {
        if (! ctx.expect (track.regions.size() == 1, "Reverse region changed the region count")) return;
        const auto& reversed = track.regions.front();
        const std::filesystem::path file (reversed.file.getFullPathName().toStdString());
        if (! ctx.expect (reversed.file != original.file && file.parent_path() == takesDir
                          && reversed.sourceOffset == 0 && reversed.lengthInSamples == original.lengthInSamples,
                          "Reverse region did not point the region at a rendered copy in takes/")) return;
        auto reader = dusk::audio::FileReader::open (file);
        if (! ctx.expect (reader != nullptr, "the reversed take is not readable")) return;
        std::array<float, 1> first {};
        float* destination[] { first.data() };
        const auto rampFrames = static_cast<float> (original.lengthInSamples * 2);
        const float lastOfSlice = -0.5f + static_cast<float> (original.sourceOffset + original.lengthInSamples - 1) / rampFrames;
        ctx.expect (reader->read (destination, 1, 0, 1) == 1 && std::abs (first[0] - lastOfSlice) < 1.0e-4f,
                    "the reversed take does not open on the region's last sample");
    } });

    pick ({ "Color", "Blue" });
    check ([] (const AudioRegion& r) { return r.customColour.getARGB() == 0xff6090d0; },
           "the Color submenu did not tint the region");

    pick ({ "Lock region" });
    check ([] (const AudioRegion& r) { return r.locked; }, "Lock region did not lock the region");
    pick ({ "Unlock region" });
    check ([] (const AudioRegion& r) { return ! r.locked; }, "Unlock region did not unlock the region");

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar regionMenuItems { Scenario {
    "gui.region_menu_items", { "gui", "region" }, Needs::Engine | Needs::Gui,
    {}, {}, 20000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runRegionMenuItems (host, ctx); }
} };

// A locked region's right-click menu offers neither Split at playhead nor Delete
// region, and Join selected regions is unavailable while a selected region is
// locked; the track keeps its regions and no undo step is recorded.
std::optional<ScenarioResult> runRegionMenuLockedRefuses (GuiHost& host, ScenarioContext& ctx)
{
    AudioRegion original;
    if (auto early = seedTapeRegion (host, ctx, original)) return early;
    auto& engine = ctx.engine();
    auto& track = ctx.session().track (0);
    auto neighbour = original;
    neighbour.timelineStart = original.timelineStart + original.lengthInSamples;
    track.regions.push_back (neighbour);
    track.regions.front().locked = true;
    host.pressKey ("0", '0');
    const auto before = track.regions;
    const auto playhead = original.timelineStart + original.lengthInSamples / 2;

    const auto untouched = [&ctx, &engine, &track, before] (const std::string& what)
    {
        ctx.expect (sameRegions (track.regions, before) && track.regions.front().locked,
                    what + " changed the track's regions");
        ctx.expect (! engine.getUndoManager().canUndo(), what + " recorded an undo step");
    };
    const auto refused = [&host, &ctx] (const char* item, const std::string& when)
    { ctx.expect (! host.contextMenuItemEnabled (item), std::string (item) + " is offered " + when); };
    const auto closeMenu = [&host, &ctx]
    { ctx.expect (host.clickContextMenuItem ("Loop region"), "the region menu did not open"); };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 500, [&host, &ctx, &transport = engine.getTransport(), playhead]
    {
        transport.locate (playhead);
        ctx.expect (host.clickAudioRegion (0, 0, true), "the locked region did not take a right-click");
    } });
    steps->push_back ({ 200, [refused, closeMenu]
    {
        refused ("Split at playhead", "on a locked region");
        refused ("Delete region", "on a locked region");
        closeMenu();
    } });
    steps->push_back ({ 300, [&host, &ctx, untouched]
    {
        untouched ("the locked region's menu");
        ctx.expect (host.clickAudioRegion (0, 0), "could not select the locked region");
    } });
    steps->push_back ({ 300, [] {}, [&host] { return host.clickAudioRegion (0, 1, false, 2); },
                        "the neighbour did not take a Cmd-click", {}, kSettleBoundMs });
    steps->push_back ({ 300, [] {}, [&host] { return host.clickAudioRegion (0, 1, true); },
                        "the neighbour did not take a right-click", {}, kSettleBoundMs });
    steps->push_back ({ 200, [&host, &ctx, refused, closeMenu]
    {
        ctx.expect (host.contextMenuItemEnabled ("Split at playhead") || host.contextMenuItemEnabled ("Delete region"),
                    "the neighbour's menu offers neither Split at playhead nor Delete region");
        refused ("Join selected regions", "with a locked region selected");
        closeMenu();
    } });
    steps->push_back ({ 300, [untouched] { untouched ("Join selected regions"); } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar regionMenuLockedRefuses { Scenario {
    "gui.region_menu_locked_refuses", { "gui", "region" }, Needs::Engine | Needs::Gui,
    {}, {}, 20000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runRegionMenuLockedRefuses (host, ctx); }
} };

// Alt+T and Alt+Shift+T step the selected MIDI region round its take ring, key
// after key, undo and redo drop the selection they step, and the region's menu
// brings a chosen take live and labels the region. An audio region has no takes to
// step: the keys leave it alone and its menu has no Takes.
std::optional<ScenarioResult> runRegionTakeControls (GuiHost& host, ScenarioContext& ctx)
{
    AudioRegion live;
    if (auto early = seedTapeRegion (host, ctx, live)) return early;
    auto& session = ctx.session();
    auto& audioTrack = session.track (0);
    const auto liveFile = live.file.getFullPathName().toStdString();

    auto& midiTrack = session.track (1);
    midiTrack.frozen.store (false);
    midiTrack.regions.clear();
    midiTrack.mode.store ((int) Track::Mode::Midi);
    const auto takeOf = [] (int pitch)
    {
        MidiTakeRef take;
        take.lengthInTicks = 3840;
        take.notes = { { 1, pitch, 100, 0, 480 } };
        return take;
    };
    MidiRegion midi;
    midi.timelineStart = live.timelineStart;
    midi.lengthInTicks = 3840;
    midi.lengthInSamples = live.lengthInSamples;
    midi.notes = takeOf (60).notes;
    midi.previousTakes = { takeOf (62), takeOf (64) };
    midiTrack.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (std::initializer_list<MidiRegion> { midi }));
    const auto livePitch = [&midiTrack]
    {
        const auto& regions = midiTrack.midiRegions.current();
        return regions.size() == 1 && regions.front().notes.size() == 1 ? regions.front().notes.front().noteNumber : -1;
    };

    auto steps = std::make_shared<std::vector<Step>>();
    const auto expectPitch = [&ctx, livePitch, steps] (int pitch, std::string failure)
    {
        steps->push_back ({ 200, [&ctx, livePitch, pitch, failure] { ctx.expect (livePitch() == pitch, failure); } });
    };
    // One click: a take step keeps the region selected for the next key.
    const auto press = [&host, &ctx, steps] (std::string key, char text)
    {
        steps->push_back ({ 100, [&host, &ctx, key, text]
        { ctx.expect (host.pressPeerKey (key, text), key + " was not handled"); } });
    };
    steps->push_back ({ 500, [] {}, [&host] { return host.clickMidiRegion (1, 0); },
                        "could not select the MIDI region with a timeline click", {}, kSettleBoundMs });
    press ("alt + T", 't');
    expectPitch (62, "Alt+T did not bring the next MIDI take live");
    press ("alt + shift + T", 'T');
    expectPitch (60, "Alt+Shift+T did not step back to the previous MIDI take");
    press ("alt + shift + T", 'T');
    expectPitch (64, "Alt+Shift+T did not wrap to the last MIDI take");
    steps->push_back ({ 100, [&ctx] { ctx.engine().getUndoManager().undo(); } });
    expectPitch (60, "undo did not take back the last step");
    // Undo may have moved regions, so it drops the selection: Alt+T has
    // nothing to step until the region is clicked again.
    steps->push_back ({ 100, [&host] { host.pressPeerKey ("alt + T", 't'); } });
    expectPitch (60, "Alt+T stepped a region the undo left unselected");
    steps->push_back ({ 700, [] {}, [&host] { return host.clickMidiRegion (1, 0); },
                        "could not select the MIDI region with a timeline click", {}, kSettleBoundMs });
    steps->push_back ({ 100, [&ctx] { ctx.engine().getUndoManager().redo(); } });
    expectPitch (64, "redo did not bring the step back");
    steps->push_back ({ 100, [&host] { host.pressPeerKey ("alt + T", 't'); } });
    expectPitch (64, "Alt+T stepped a region the redo left unselected");
    auto secondTake = std::make_shared<int> (-1);
    steps->push_back ({ 700, [&host, &ctx, &midiTrack, secondTake]
    {
        const auto& regions = midiTrack.midiRegions.current();
        if (regions.size() == 1 && ! regions.front().previousTakes.empty()
            && regions.front().previousTakes.front().notes.size() == 1)
            *secondTake = regions.front().previousTakes.front().notes.front().noteNumber;
        ctx.expect (host.clickMidiRegion (1, 0, true), "the MIDI region did not take a right-click");
    } });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickContextMenuItem ("Takes"); },
                        "the MIDI region menu has no Takes submenu", {}, kSettleBoundMs });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickContextMenuItem ("Take 2"); },
                        "the Takes submenu has no Take 2", {}, kSettleBoundMs });
    steps->push_back ({ 200, [&ctx, livePitch, secondTake]
    { ctx.expect (*secondTake >= 0 && livePitch() == *secondTake, "Take 2 in the Takes submenu did not bring that take live"); } });

    steps->push_back ({ 700, [] {}, [&host] { return host.clickMidiRegion (1, 0, true); },
                        "the MIDI region did not take a right-click", {}, kSettleBoundMs });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickContextMenuItem ("Add label..."); },
                        "the MIDI region menu has no Add label item", {}, kSettleBoundMs });
    steps->push_back ({ 300, [&host, &ctx]
    {
        if (! ctx.expect (host.focusModalTextInput(), "Add label did not open a text input")) return;
        for (const char character : std::string ("riff"))
            ctx.expect (host.pressPeerKey (std::string (1, character), character), "the label input rejected a character");
        ctx.expect (host.pressPeerKey ("return"), "the label input did not accept Return");
    } });
    steps->push_back ({ 300, [&ctx, &midiTrack]
    {
        const auto& regions = midiTrack.midiRegions.current();
        ctx.expect (regions.size() == 1 && regions.front().label.toStdString() == "riff",
                    "the label prompt did not name the MIDI region");
    } });

    steps->push_back ({ 700, [] {}, [&host] { return host.clickAudioRegion (0, 0); },
                        "could not select the audio region with a timeline click", {}, kSettleBoundMs });
    steps->push_back ({ 100, [&host, &ctx, &audioTrack, liveFile]
    {
        host.pressPeerKey ("alt + T", 't');
        host.pressPeerKey ("alt + shift + T", 'T');
        ctx.expect (audioTrack.regions.size() == 1
                        && audioTrack.regions.front().file.getFullPathName().toStdString() == liveFile,
                    "Alt+T or Alt+Shift+T changed the audio region");
    } });
    steps->push_back ({ 700, [] {}, [&host] { return host.clickAudioRegion (0, 0, true); },
                        "the audio region did not take a right-click", {}, kSettleBoundMs });
    steps->push_back ({ 200, [&host, &ctx]
    {
        const auto items = host.contextMenuItems();
        ctx.expect (! items.empty(), "the audio region menu did not open");
        ctx.expect (std::find (items.begin(), items.end(), "Takes") == items.end(), "the audio region menu has a Takes submenu");
        host.closeTopModal();
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar regionTakeControls { Scenario {
    "gui.region_take_controls", { "gui", "keyboard", "region", "take" }, Needs::Engine | Needs::Gui,
    {}, {}, 25000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runRegionTakeControls (host, ctx); }
} };

// M drops a marker at the playhead and opens the naming prompt: typing names
// it, Escape keeps the default. The pill drags along the ruler, and its
// right-click menu renames and deletes it.
std::optional<ScenarioResult> runMarkerGestures (GuiHost& host, ScenarioContext& ctx)
{
    AudioRegion unused;
    if (auto early = seedTapeRegion (host, ctx, unused)) return early;
    auto& markers = ctx.session().getMarkers();
    auto& transport = ctx.engine().getTransport();
    const auto named = host.tapeRulerSample (0.3f);
    const auto unnamed = host.tapeRulerSample (0.2f);
    if (named <= unnamed) return ScenarioResult::fail ("tape ruler geometry unavailable");
    auto steps = std::make_shared<std::vector<Step>>();
    const auto type = [&host, &ctx] (const std::string& text)
    {
        for (const char character : text)
            ctx.expect (host.pressPeerKey (std::string (1, character), character), "the marker prompt rejected a character");
        ctx.expect (host.pressPeerKey ("return"), "the marker prompt did not accept Return");
    };
    steps->push_back ({ 300, [&host, &ctx, &transport, named]
    {
        transport.locate (named);
        ctx.expect (host.pressPeerKey ("M", 'm'), "M was not handled");
    } });
    steps->push_back ({ 300, [&host, &ctx, &markers, named, type]
    {
        ctx.expect (markers.size() == 1 && markers.front().timelineSamples == named, "M did not drop a marker at the playhead");
        // Typed straight in: the default name is pre-selected, so it is replaced.
        if (ctx.expect (! host.modalStackEmpty(), "M did not open the naming prompt")) type ("chorus");
    } });
    steps->push_back ({ 300, [&host, &ctx, &markers]
    {
        ctx.expect (host.modalStackEmpty() && markers.size() == 1 && markers.front().name == "chorus",
                    "typing in the naming prompt did not name the marker");
        if (markers.size() != 1) return;
        const auto from = markers.front().timelineSamples;
        const auto dropped = host.tapeRulerSample (0.6f);
        if (! ctx.expect (dropped > from, "the marker drag has no forward destination")) return;
        ctx.expect (host.dragTapeMarker (0, 0.6f), "the marker pill did not take a drag");
        ctx.expect (markers.size() == 1 && markers.front().timelineSamples == dropped,
                    "dragging the pill from " + std::to_string (from) + " did not reach sample "
                        + std::to_string (dropped) + " (marker at "
                        + (markers.empty() ? std::string ("none") : std::to_string (markers.front().timelineSamples)) + ")");
    } });
    steps->push_back ({ 300, [] {}, [&host] { return host.clickTapeMarker (0, true); },
                        "the marker pill did not take a right-click", {}, kSettleBoundMs });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickContextMenuItem ("Rename \"chorus\"..."); },
                        "the marker menu has no Rename item", {}, kSettleBoundMs });
    steps->push_back ({ 300, [&host, &ctx, type]
    {
        if (! ctx.expect (host.focusModalTextInput(), "Rename did not open a text input")) return;
        ctx.expect (host.pressPeerKey ("command + A"), "the rename prompt did not accept Select All");
        type ("bridge");
    } });
    steps->push_back ({ 300, [&host, &ctx, &markers, &transport, unnamed]
    {
        ctx.expect (markers.size() == 1 && markers.front().name == "bridge", "Rename did not rename the marker");
        transport.locate (unnamed);
        ctx.expect (host.pressPeerKey ("M", 'm'), "M was not handled");
    } });
    auto defaultName = std::make_shared<std::string>();
    steps->push_back ({ 300, [&host, &ctx, &markers, unnamed, defaultName]
    {
        if (! ctx.expect (markers.size() == 2 && markers.front().timelineSamples == unnamed,
                          "the second M did not drop a marker at the playhead")) return;
        *defaultName = markers.front().name.toStdString();
        ctx.expect (host.pressPeerKey ("escape"), "the naming prompt did not take Escape");
    } });
    steps->push_back ({ 300, [&host, &ctx, &markers, defaultName]
    {
        ctx.expect (host.modalStackEmpty() && markers.size() == 2 && ! defaultName->empty()
                    && markers.front().name.toStdString() == *defaultName,
                    "Escape did not keep the default marker name");
        ctx.expect (host.clickTapeMarker (1, true), "the marker pill did not take a right-click");
    } });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickContextMenuItem ("Delete \"bridge\""); },
                        "the marker menu has no Delete item", {}, kSettleBoundMs });
    steps->push_back ({ 300, [&ctx, &markers, unnamed]
    {
        ctx.expect (markers.size() == 1 && markers.front().timelineSamples == unnamed,
                    "Delete did not remove only the right-clicked marker");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar markerGestures { Scenario {
    "gui.marker_key_prompt_and_pill", { "gui", "keyboard", "marker" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMarkerGestures (host, ctx); }
} };

// A marker renamed from its right-click menu with real pointer and keyboard input. The
// prompt has to take the keyboard over from the menu that opened it, which the suite's
// own input, sent straight into the widget, never asks of it. Runs only with a driver
// sending the input, which DUSKSTUDIO_REAL_INPUT_DRIVER names: "x11" or "wayland".
std::optional<ScenarioResult> runMarkerRealRename (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    AudioRegion unused;
    if (auto early = seedTapeRegion (host, ctx, unused)) return early;
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");
    ctx.cleanup ([&host, size]
    {
        drainModals (host);
        if (host.fullScreen()) host.pressKey ("F11");
        host.resizeMainWindow (size[0], size[1]);
    });
    ctx.session().addMarker (host.tapeRulerSample (0.4f), "Verse");
    goFullScreen (host);

    static constexpr int kBoundMs = 30000;
    auto steps = std::make_shared<std::vector<Step>>();
    const auto input = [&ctx, steps] (std::string kind, std::function<std::vector<int>()> where,
                                      std::string what, std::function<bool()> done)
    { pushRealInput (ctx, *steps, kind, std::move (where), what, std::move (done), kBoundMs); };
    const auto marker = [&host] { return host.tapeMarkerPoint (0); };
    const auto rename = [&host] { return host.contextMenuItemPoint ("Rename \"Verse\"..."); };

    steps->push_back ({ 0, [] {}, [&host, marker] { return goFullScreen (host) && ! marker().empty(); },
                        "the window did not go full screen with the marker on screen", {}, kBoundMs });
    pushRealPointerAlignment (host, ctx, *steps, marker, kBoundMs);
    input ("rclick", marker, "open the marker's menu",
           [&host, rename] { return host.contextMenuNative() && ! rename().empty(); });
    input ("click", rename, "pick Rename", [&host] { return host.alertNative(); });
    input ("type", {}, "Chorus", [] { return true; });
    input ("key", {}, "Return", [&host, &markers = ctx.session().getMarkers()]
    { return host.modalStackEmpty() && markers.size() == 1 && markers.front().name == "Chorus"; });
    steps->push_back ({ 300, [&ctx]
    { ctx.expect (ctx.engine().getTransport().isStopped(), "the R typed in the prompt reached the transport"); } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar markerRealRename { Scenario {
    "gui.marker_real_rename", { "gui", "keyboard", "marker" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runMarkerRealRename (host, ctx); }
} };

// With no audio device running the timeline still lays the session out at the
// rate the device last ran at: the ruler reads the times it read with the device
// up, an audio region draws on its row, and a MIDI region is there to double-click.
std::optional<ScenarioResult> runTimelineWithoutDevice (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    const double rate = engine.getCurrentSampleRate();
    if (host.engineDetached() || ! engine.isAudioCallbackRegistered() || rate <= 0.0)
        return ScenarioResult::skip ("requires a running audio device");
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (engine.getStage() != AudioEngine::Stage::Recording && engine.getStage() != AudioEngine::Stage::Mixing)
        return ScenarioResult::skip ("requires a stage with the timeline");
    auto& midiTrack = session.track (0);
    auto& audioTrack = session.track (1);
    ctx.keep (midiTrack.mode);
    ctx.keep (midiTrack.frozen);
    ctx.keep (audioTrack.frozen);
    const auto view = host.tapeView();
    const bool timeline = host.setTimelineShown (true);
    ctx.cleanup ([&host, &engine, &midiTrack, &audioTrack, timeline, view,
                  midi = midiTrack.midiRegions.current(), audio = audioTrack.regions]
    {
        host.closePianoRoll();
        if (! engine.isAudioCallbackRegistered()) engine.reattachAudioCallback();
        midiTrack.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (midi));
        audioTrack.regions = audio;
        host.setTimelineShown (timeline);
        host.restoreTapeView (view);
    });
    midiTrack.mode.store ((int) Track::Mode::Midi);
    midiTrack.frozen.store (false);
    audioTrack.frozen.store (false);
    MidiRegion midi;
    midi.timelineStart = (std::int64_t) std::llround (rate * 2.0);
    midi.lengthInTicks = 3840;
    midi.lengthInSamples = session.ticksToSamples (session.samplesToTicks (midi.timelineStart, rate) + midi.lengthInTicks, rate)
                         - midi.timelineStart;
    midi.notes = { { 1, 60, 100, 0, 480 } };
    midiTrack.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (std::vector<MidiRegion> { midi }));
    AudioRegion audio;
    audio.lengthInSamples = (std::int64_t) std::llround (rate * 4.0);
    audioTrack.regions.clear();
    audioTrack.regions.push_back (audio);

    const auto rulerAt = std::make_shared<std::int64_t> (0);
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.pressPeerKey ("0", '0'), "the zoom-to-fit key was not handled"); } });
    steps->push_back ({ 200, [&host, &ctx, &engine, rulerAt]
    {
        *rulerAt = host.tapeRulerSample (0.5f);
        ctx.expect (*rulerAt > 0, "with the device up the ruler's middle reads sample 0");
        engine.detachAudioCallback();
        ctx.expect (engine.getCurrentSampleRate() <= 0.0, "a detached engine still reads a running rate");
    } });
    steps->push_back ({ 300, [&host, &ctx, rulerAt]
    {
        const auto now = host.tapeRulerSample (0.5f);
        ctx.expect (now == *rulerAt, "with no device running the ruler's middle reads sample " + std::to_string (now)
                                         + ", not the " + std::to_string (*rulerAt) + " it read with the device up");
        ctx.expect (host.tapeRegionShown (1, 0), "with no device running the tape strip does not draw track 2's region");
        ctx.expect (host.doubleClickMidiRegion (0, 0), "with no device running track 1's MIDI region is not on screen");
    } });
    steps->push_back ({ 300, [&host, &ctx]
    {
        ctx.expect (host.pianoRollOpen() && host.pianoRollRegion() == 0,
                    "double-clicking the MIDI region with no device running did not open it");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar timelineWithoutDevice { Scenario {
    "gui.timeline_without_device", { "gui", "tape" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTimelineWithoutDevice (host, ctx); }
} };

const ScenarioRegistrar markerKeysPlayback { Scenario {
    "gui.marker_keys_preserve_playback", { "gui", "keyboard" }, Needs::Engine | Needs::Gui,
    {}, {}, 10000,
    [] (GuiHost& host, ScenarioContext& ctx) -> std::optional<ScenarioResult>
    {
        auto& engine = ctx.engine();
        auto& transport = engine.getTransport();
        if (! transport.isStopped()) return ScenarioResult::skip ("requires a stopped fixture");
        const auto position = transport.getPlayhead();
        ctx.keep (ctx.session().lastRecordPointSamples);
        ctx.cleanup ([&engine, &transport, position]
        {
            engine.stop();
            transport.setPlayhead (position);
        });
        const auto& scenarios = allScenarios();
        const auto marker = std::find_if (scenarios.begin(), scenarios.end(), [] (const auto& scenario)
        { return scenario.name == "gui.marker_arrow_keys"; });
        if (marker == scenarios.end()) return ScenarioResult::fail ("marker scenario is not registered");
        engine.play();
        const auto result = marker->runGui (host, ctx);
        ctx.expect (result && result->status == ScenarioStatus::Skip,
                    "marker-key scenario did not decline a running transport");
        ctx.expect (transport.isPlaying(), "marker-key scenario stopped existing playback");
        return ctx.verdict();
    }
} };

const ScenarioRegistrar markerKeys { Scenario {
    "gui.marker_arrow_keys", { "gui", "keyboard" }, Needs::Engine | Needs::Gui,
    {}, {}, 10000,
    [] (GuiHost& host, ScenarioContext& ctx) -> std::optional<ScenarioResult>
    {
        auto& session = ctx.session();
        auto& transport = ctx.engine().getTransport();
        if (! transport.isStopped())
            return ScenarioResult::skip ("requires a stopped transport");
        ctx.keep (session.lastRecordPointSamples);
        ctx.cleanup ([&session, &transport, markers = session.getMarkers(), at = transport.getPlayhead()]
        {
            session.getMarkers() = markers;
            transport.setPlayhead (at);
        });
        session.getMarkers().clear();
        for (auto at : { 48000, 96000, 144000 }) session.addMarker (at);
        transport.setPlayhead (120000);
        ctx.expect (host.pressKey ("shift + cursor left"), "Shift+Left was not handled");
        ctx.expect (transport.getPlayhead() == 96000, "Shift+Left did not reach the previous marker");
        ctx.expect (host.pressKey ("shift + cursor right"), "Shift+Right was not handled");
        ctx.expect (transport.getPlayhead() == 144000, "Shift+Right did not reach the next marker");
        session.getMarkers().clear();
        session.lastRecordPointSamples.store (72000);
        ctx.expect (host.pressKey ("shift + cursor left"), "empty-session Shift+Left was not handled");
        ctx.expect (transport.getPlayhead() == 0, "Shift+Left did not fall back to session start");
        ctx.expect (host.pressKey ("shift + cursor right"), "empty-session Shift+Right was not handled");
        ctx.expect (transport.getPlayhead() == 72000, "Shift+Right did not fall back to the last record point");
        return ctx.verdict();
    }
} };

std::optional<ScenarioResult> runEditKeys (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& transport = engine.getTransport();
    auto& track = session.track (0);
    if (! transport.isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires a stopped transport and no modal");
    const bool expanded = host.timelineViewMatches (true);
    ctx.keep (track.mode);
    ctx.keep (track.frozen);
    ctx.cleanup (host.preserveKeyboardFocus());
    // Zoom and scroll survive the runner's reset, so an earlier case can leave
    // the fixture off-screen for the clicks below. Start from the unzoomed view
    // at the session start and put back whatever was there.
    const auto view = host.tapeView();
    ctx.cleanup ([&host, view] { host.restoreTapeView (view); });
    if (view.size() == 7)
    {
        auto start = view;
        start[0] = 1.0;
        start[1] = 0.0;
        start[2] = 0.0;
        host.restoreTapeView (start);
    }
    ctx.cleanup ([&host, &engine, &session, &track, expanded, regions = track.regions,
                  mode = session.editMode, at = transport.getPlayhead(),
                  clipboard = engine.getRegionClipboard()]
    {
        track.regions = regions;
        session.editMode = mode;
        engine.getRegionClipboard() = clipboard;
        engine.getUndoManager().clearUndoHistory();
        engine.getTransport().setPlayhead (at);
        if (! host.timelineViewMatches (expanded)) host.pressKey ("T", 't');
    });
    session.editMode = EditMode::Grab;
    track.mode.store ((int) Track::Mode::Mono);
    track.frozen.store (false);
    const auto rate = engine.getCurrentSampleRate();
    const auto second = (std::int64_t) std::llround (rate);
    const auto write = [rate] (const std::filesystem::path& path, std::int64_t frames)
    {
        auto writer = dusk::audio::FileWriter::create (path, { rate, 1, 24 });
        if (writer == nullptr) return false;
        std::vector<float> silence ((std::size_t) frames, 0.0f);
        const float* channels[] { silence.data() };
        return writer->write (channels, 1, frames) && writer->flush();
    };
    const auto firstTake = ctx.tempDir() / "edit-take-1.wav";
    if (! ctx.expect (write (firstTake, second * 6), "could not write the edit fixture"))
        return ctx.verdict();
    AudioRegion region;
    using File = std::decay_t<decltype (region.file)>;
    region.file = File (firstTake.u8string().c_str());
    region.timelineStart = second * 2;
    region.lengthInSamples = second * 4;
    track.regions = { region };
    engine.getUndoManager().clearUndoHistory();
    engine.getRegionClipboard() = {};
    if (! expanded) host.pressKey ("T", 't');

    // The keys as the display server sends them: X11 fills the key code with
    // the XLookupString glyph, so a Cmd/Ctrl chord carries a control character
    // as its text.
    const auto command = [&host] (char letter)
    { return host.pressKey ("command + " + keyCodeDescription (letter), controlCharacter (letter)); };
    // The tape strip drops every selection when the undo manager broadcasts, so
    // each operation that needs one gets its own click rather than chaining off
    // the last one's. Everything an operation asserts is read in the same step,
    // before that broadcast lands.
    const auto click = [&host, &ctx]
    { ctx.expect (host.clickAudioRegion (0, 0), "could not select the region with a timeline click"); };
    const auto counted = [&ctx, &track] (std::size_t expected, const std::string& what)
    { return ctx.expect (track.regions.size() == expected, what); };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 500, click });
    steps->push_back ({ 150, [&ctx, &engine, &track, &transport, command, counted, second]
    {
        ctx.expect (command ('c'), "Copy was not handled");
        const auto& clip = engine.getRegionClipboard();
        ctx.expect (clip.hasContent && clip.sourceTrack == 0
                    && clip.region.timelineStart == second * 2
                    && clip.region.lengthInSamples == second * 4,
                    "Copy did not put the selected region on the clipboard");
        transport.setPlayhead (second * 10);
        ctx.expect (command ('v'), "Paste was not handled");
        if (counted (2, "Paste did not add a region"))
            ctx.expect (track.regions[1].timelineStart == second * 10
                        && track.regions[1].lengthInSamples == second * 4,
                        "Paste did not land the copy at the playhead");
        ctx.expect (command ('z'), "Undo after Paste was not handled");
        counted (1, "Undo did not remove the pasted region");
    } });
    steps->push_back ({ 500, click });
    steps->push_back ({ 150, [&host, &ctx, &track, command, counted, second]
    {
        ctx.expect (command ('d'), "Duplicate was not handled");
        if (counted (2, "Duplicate did not add a region"))
            ctx.expect (track.regions[1].timelineStart == second * 6,
                        "Duplicate did not follow the original");
        ctx.expect (command ('z'), "Undo after Duplicate was not handled");
        counted (1, "Undo did not remove the duplicate");
        ctx.expect (host.pressKey ("command + shift + Z", controlCharacter ('z')), "Redo was not handled");
        counted (2, "Cmd+Shift+Z did not redo the duplicate");
        ctx.expect (command ('z'), "Undo before the second Redo was not handled");
        counted (1, "Undo did not remove the redone duplicate");
        ctx.expect (command ('y'), "Cmd+Y was not handled");
        counted (2, "Cmd+Y did not redo the duplicate");
        ctx.expect (command ('z'), "Undo after Cmd+Y was not handled");
        counted (1, "Undo did not leave a single region");
    } });
    steps->push_back ({ 500, click });
    steps->push_back ({ 150, [&ctx, &track, &transport, command, counted, second]
    {
        transport.setPlayhead (second * 4);
        ctx.expect (command ('e'), "Split was not handled");
        if (counted (2, "Split did not divide the region in two"))
            ctx.expect (track.regions[0].lengthInSamples == second * 2
                        && track.regions[1].timelineStart == second * 4
                        && track.regions[1].lengthInSamples == second * 2,
                        "Split did not cut at the playhead");
        ctx.expect (command ('z'), "Undo after Split was not handled");
        if (counted (1, "Undo did not join the split back together"))
            ctx.expect (track.regions[0].lengthInSamples == second * 4, "Undo left the region trimmed");
    } });
    for (const char* key : { "delete", "backspace" })
    {
        steps->push_back ({ 500, click });
        steps->push_back ({ 150, [&host, &ctx, command, counted, key]
        {
            ctx.expect (host.pressKey (key), std::string (key) + " was not handled");
            counted (0, std::string (key) + " did not remove the selected region");
            ctx.expect (command ('z'), std::string ("Undo after ") + key + " was not handled");
            counted (1, std::string ("Undo after ") + key + " did not restore the region");
        } });
    }
    steps->push_back ({ 500, click });
    steps->push_back ({ 150, [&ctx, &engine, command, counted, second]
    {
        ctx.expect (command ('x'), "Cut was not handled");
        counted (0, "Cut did not remove the selected region");
        const auto& clip = engine.getRegionClipboard();
        ctx.expect (clip.hasContent && clip.region.timelineStart == second * 2,
                    "Cut did not put the region on the clipboard");
        ctx.expect (command ('z'), "Undo after Cut was not handled");
        counted (1, "Undo did not bring the cut region back");
    } });
    steps->push_back ({ 500, click });
    steps->push_back ({ 150, [&host, &ctx, &track, second]
    {
        host.pressKey ("alt + " + keyCodeDescription ('t'), 't');
        host.pressKey ("alt + shift + T", 'T');
        if (ctx.expect (track.regions.size() == 1, "Alt+T changed the region count"))
            ctx.expect (track.regions[0].lengthInSamples == second * 4
                        && track.regions[0].sourceOffset == 0,
                        "Alt+T or Alt+Shift+T changed the audio region");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar editKeys { Scenario {
    "gui.edit_keys", { "gui", "keyboard", "region" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runEditKeys (host, ctx); }
} };

// A locked region, audio or MIDI, takes a click on the tape strip but not a
// drag; unlocked, the same drag moves it.
std::optional<ScenarioResult> runTapeLockedRegionsStay (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (engine.getStage() != AudioEngine::Stage::Recording && engine.getStage() != AudioEngine::Stage::Mixing)
        return ScenarioResult::skip ("requires a stage with the timeline");
    auto& midiTrack = session.track (0);
    auto& audioTrack = session.track (1);
    ctx.keep (midiTrack.mode);
    for (auto* track : { &midiTrack, &audioTrack })
    {
        ctx.keep (track->frozen);
        track->frozen.store (false);
    }
    const auto view = host.tapeView();
    const bool timeline = host.setTimelineShown (true);
    ctx.cleanup ([&host, &engine, &session, &midiTrack, &audioTrack, timeline, view, snap = session.snapToGrid,
                  midi = midiTrack.midiRegions.current(), midiAudio = midiTrack.regions, audio = audioTrack.regions]
    {
        midiTrack.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (midi));
        midiTrack.regions = midiAudio;
        audioTrack.regions = audio;
        session.snapToGrid = snap;
        engine.getUndoManager().clearUndoHistory();
        host.setTimelineShown (timeline);
        host.restoreTapeView (view);
    });
    session.snapToGrid = false;
    midiTrack.mode.store ((int) Track::Mode::Midi);
    midiTrack.regions.clear();
    const double rate = engine.getTimelineSampleRate();
    MidiRegion midi;
    midi.timelineStart = (std::int64_t) std::llround (rate * 2.0);
    midi.lengthInTicks = 3840;
    midi.lengthInSamples = (std::int64_t) std::llround (rate * 2.0);
    midi.notes = { { 1, 60, 100, 0, 480 } };
    midi.locked = true;
    midiTrack.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (std::vector<MidiRegion> { midi }));
    AudioRegion audio;
    audio.timelineStart = midi.timelineStart;
    audio.lengthInSamples = midi.lengthInSamples;
    audio.locked = true;
    audioTrack.regions = { audio };
    engine.getUndoManager().clearUndoHistory();

    const auto start = [&midiTrack, &audioTrack] (bool isMidi)
    {
        if (isMidi) return midiTrack.midiRegions.current().empty() ? (std::int64_t) -1 : midiTrack.midiRegions.current().front().timelineStart;
        return audioTrack.regions.empty() ? (std::int64_t) -1 : audioTrack.regions.front().timelineStart;
    };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.pressPeerKey ("0", '0'), "the zoom-to-fit key was not handled"); } });
    for (const bool isMidi : { true, false })
    {
        const std::string what = isMidi ? "MIDI" : "audio";
        const int track = isMidi ? 0 : 1;
        steps->push_back ({ 300, [&host, &ctx, what, track, isMidi]
        { ctx.expect (host.dragTapeRegion (track, 0, isMidi, 120), "the locked " + what + " region was not on screen to drag"); } });
        steps->push_back ({ 300, [&ctx, &engine, &midiTrack, &audioTrack, start, what, isMidi, from = midi.timelineStart]
        {
            ctx.expect (start (isMidi) == from, "a drag moved the locked " + what + " region to sample " + std::to_string (start (isMidi)));
            ctx.expect (! engine.getUndoManager().canUndo(), "a drag on the locked " + what + " region left an undo step");
            if (isMidi) midiTrack.midiRegions.currentMutable().front().locked = false;
            else        audioTrack.regions.front().locked = false;
        } });
        steps->push_back ({ 300, [&host, &ctx, what, track, isMidi]
        { ctx.expect (host.dragTapeRegion (track, 0, isMidi, 120), "the unlocked " + what + " region was not on screen to drag"); } });
        steps->push_back ({ 300, [&ctx, &engine, start, what, isMidi, from = midi.timelineStart]
        {
            ctx.expect (start (isMidi) > from, "the same drag did not move the " + what + " region once unlocked");
            engine.getUndoManager().clearUndoHistory();
        } });
    }
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar tapeLockedRegionsStay { Scenario {
    "gui.tape_locked_regions_stay", { "gui", "tape", "region" }, Needs::Engine | Needs::Gui,
    {}, {}, 10000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTapeLockedRegionsStay (host, ctx); }
} };

struct TapePreviewTrace
{
    bool beforePress, sentPress, afterPress, sentMove, afterMove;

    std::string describe (int x, int y) const
    {
        return "Tape preview at " + std::to_string (x) + "," + std::to_string (y)
            + " sent(press/move)=" + std::to_string (sentPress) + "/" + std::to_string (sentMove)
            + " drag active(before/press/move)=" + std::to_string (beforePress) + "/"
            + std::to_string (afterPress) + "/" + std::to_string (afterMove);
    }
};

TapePreviewTrace traceTapePreview (GuiHost& host, int x, int y)
{
    const bool beforePress = host.tapeRegionDragActive();
    const bool sentPress = host.tapeRegionPointer (x, y, true);
    const bool afterPress = host.tapeRegionDragActive();
    const bool sentMove = host.tapeRegionPointer (x + 24, y, true);
    return { beforePress, sentPress, afterPress, sentMove, host.tapeRegionDragActive() };
}

std::optional<ScenarioResult> runTapeProtectedGestures (GuiHost& host, ScenarioContext& ctx, bool mixed)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (engine.getStage() != AudioEngine::Stage::Recording && engine.getStage() != AudioEngine::Stage::Mixing)
        return ScenarioResult::skip ("requires a stage with the timeline");
    ctx.cleanup (host.preserveKeyboardFocus());
    std::array<std::vector<AudioRegion>, 4> original;
    std::array<AudioRegion, 4> fixture;
    const auto rate = (std::int64_t) std::llround (engine.getTimelineSampleRate());
    for (int t = 0; t < 4; ++t)
    {
        auto& track = session.track (t);
        original[(size_t) t] = track.regions;
        ctx.keep (track.mode);
        ctx.keep (track.frozen);
        track.mode.store ((int) Track::Mode::Mono);
        track.frozen.store (false);
        auto& region = fixture[(size_t) t];
        region.timelineStart = t < 2 ? 0 : rate * t;
        region.lengthInSamples = rate * 4;
        region.sourceOffset = rate;
        region.gainDb = -3.0f;
        track.regions = { region };
    }
    const auto view = host.tapeView();
    const bool timeline = host.setTimelineShown (true);
    ctx.cleanup ([&host, &engine, &session, original, timeline, view, snap = session.snapToGrid,
                  playhead = engine.getTransport().getPlayhead()]
    {
        for (int t = 0; t < 4; ++t) session.track (t).regions = original[(size_t) t];
        session.snapToGrid = snap;
        engine.getTransport().locate (playhead);
        engine.getUndoManager().clearUndoHistory();
        host.setTimelineShown (timeline);
        host.restoreTapeView (view);
    });
    session.snapToGrid = false;
    engine.getTransport().locate (0);
    engine.getUndoManager().clearUndoHistory();
    const auto unchanged = [&ctx, &session, fixture] (int track, const std::string& what)
    {
        const auto& r = session.track (track).regions.front();
        const auto& before = fixture[(size_t) track];
        ctx.expect (r.timelineStart == before.timelineStart && r.lengthInSamples == before.lengthInSamples
                    && r.sourceOffset == before.sourceOffset && r.fadeInSamples == before.fadeInSamples
                    && r.fadeOutSamples == before.fadeOutSamples && std::abs (r.gainDb - before.gainDb) < 0.001f,
                    what + " changed a protected region");
    };
    const auto gesture = [&host, &ctx] (const std::string& kind, int dx, int dy, int modifiers)
    {
        const auto point = host.tapeRegionPoint (2, 0, kind);
        if (! ctx.expect (point.size() == 2, kind + " point unavailable")) return;
        ctx.expect (host.tapeRegionPointer (point[0], point[1], true, modifiers), kind + " press failed");
        host.tapeRegionPointer (point[0] + dx, point[1] + dy, true, modifiers);
        host.tapeRegionPointer (point[0] + dx, point[1] + dy, false, modifiers);
    };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.pressPeerKey ("0", '0'), "zoom-to-fit key was not handled"); } });
    if (! mixed)
    {
        session.track (2).frozen.store (true);
        for (const std::string kind : { "body", "trim-start", "trim-end", "fade-in", "fade-out", "gain" })
        {
            steps->push_back ({ 700, [gesture, kind]
            { gesture (kind == "gain" ? "body" : kind, kind == "fade-out" ? -24 : 24,
                       kind == "gain" ? -20 : 0, kind == "gain" ? 8 : 0); } });
            steps->push_back ({ 100, [&ctx, &engine, &session, unchanged, fixture, kind]
            {
                unchanged (2, "frozen " + kind);
                ctx.expect (! engine.getUndoManager().canUndo(), "frozen " + kind + " added undo history");
                session.track (2).regions = { fixture[2] };
            } });
        }
        steps->push_back ({ 700, [&host, &ctx, &session, fixture]
        {
            session.track (2).frozen.store (false);
            const auto point = host.tapeRegionPoint (2, 0, "body");
            if (! ctx.expect (point.size() == 2, "editable body point unavailable")) return;
            const auto trace = traceTapePreview (host, point[0], point[1]);
            if (! ctx.expect (session.track (2).regions.front().timelineStart > fixture[2].timelineStart,
                              "editable drag made no live preview"))
                ctx.note (trace.describe (point[0], point[1]));
            session.track (2).frozen.store (true);
            host.tapeRegionPointer (point[0] + 24, point[1], false);
        } });
        steps->push_back ({ 100, [&ctx, &engine, unchanged]
        {
            unchanged (2, "freeze before gesture commit");
            ctx.expect (! engine.getUndoManager().canUndo(), "refused gesture added undo history");
        } });
    }
    else
    {
        session.track (0).frozen.store (true);
        session.track (1).regions.front().locked = true;
        for (const bool gain : { false, true })
        {
            for (const int track : { 2, 0, 1, 3 })
                steps->push_back ({ 700, [] {},
                                    [&host, track]
                                    { return host.clickAudioRegion (track, 0, false, track == 2 ? 0 : 2); },
                                    "group selection failed", {}, kSettleBoundMs });
            steps->push_back ({ 700, [&host, &ctx, gain]
            {
                const auto point = host.tapeRegionPoint (2, 0, "body");
                if (! ctx.expect (point.size() == 2, "group anchor unavailable")) return;
                const int x = gain ? point[0] : 5;
                const int y = point[1] + (gain ? -20 : 0);
                host.tapeRegionPointer (point[0], point[1], true, gain ? 8 : 0);
                host.tapeRegionPointer (x, y, true, gain ? 8 : 0);
                host.tapeRegionPointer (x, y, false, gain ? 8 : 0);
            } });
            steps->push_back ({ 100, [&ctx, &engine, &session, unchanged, fixture, gain, rate]
            {
                unchanged (0, "group gesture on frozen member");
                unchanged (1, "group gesture on locked member");
                const auto& anchor = session.track (2).regions.front();
                const auto& other = session.track (3).regions.front();
                if (gain)
                    ctx.expect (std::abs (anchor.gainDb + 1.0f) < 0.001f && std::abs (other.gainDb + 1.0f) < 0.001f,
                                "group gain did not edit both eligible members");
                else
                    ctx.expect (anchor.timelineStart == 0 && other.timelineStart == rate,
                                "protected members constrained the editable group's timeline floor");
                ctx.expect (engine.getUndoManager().canUndo(), "editable group added no undo step");
                engine.getUndoManager().undo();
                for (int t = 0; t < 4; ++t) unchanged (t, "group undo");
                ctx.expect (! engine.getUndoManager().canUndo(), "group gesture used more than one undo step");
                for (int t = 0; t < 4; ++t) session.track (t).regions = { fixture[(size_t) t] };
                session.track (1).regions.front().locked = true;
                engine.getUndoManager().clearUndoHistory();
            } });
        }
    }
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar tapeFrozenGesturesStay { Scenario {
    "gui.tape_frozen_gestures_stay", { "gui", "tape", "region" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTapeProtectedGestures (host, ctx, false); }
} };

const ScenarioRegistrar tapeMixedProtectedGestures { Scenario {
    "gui.tape_mixed_protected_gestures", { "gui", "tape", "region" }, Needs::Engine | Needs::Gui,
    {}, {}, 20000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTapeProtectedGestures (host, ctx, true); }
} };

std::optional<ScenarioResult> runTapeGestureBounds (GuiHost& host, ScenarioContext& ctx, bool shortClip,
                                                     bool heldEditKeys = false)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (0);
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (engine.getStage() != AudioEngine::Stage::Recording && engine.getStage() != AudioEngine::Stage::Mixing)
        return ScenarioResult::skip ("requires a stage with the timeline");
    ctx.cleanup (host.preserveKeyboardFocus());
    ctx.keep (track.mode);
    ctx.keep (track.frozen);
    track.mode.store ((int) Track::Mode::Mono);
    track.frozen.store (false);
    const auto view = host.tapeView();
    const bool timeline = host.setTimelineShown (true);
    auto point = std::make_shared<std::vector<int>>();
    ctx.cleanup ([&host, &engine, &session, &track, original = track.regions, view, timeline, point,
                  snap = session.snapToGrid, playhead = engine.getTransport().getPlayhead(),
                  clipboard = engine.getRegionClipboard()]
    {
        // A timeout between steps must release the pointer while its fixture still exists.
        if (point->size() == 2)
            host.tapeRegionPointer ((*point)[0] + 24, (*point)[1], false);
        track.regions = original;
        session.snapToGrid = snap;
        engine.getRegionClipboard() = clipboard;
        engine.getTransport().locate (playhead);
        engine.getUndoManager().clearUndoHistory();
        host.setTimelineShown (timeline);
        host.restoreTapeView (view);
    });
    session.snapToGrid = false;
    engine.getTransport().locate (0);
    const auto rate = (std::int64_t) std::llround (engine.getTimelineSampleRate());
    AudioRegion first;
    first.timelineStart = shortClip ? 0 : 2 * rate;
    first.lengthInSamples = shortClip ? 512 : 2 * rate;
    if (shortClip)
    {
        const auto source = ctx.tempDir() / "short.wav";
        auto writer = dusk::audio::FileWriter::create (source, { (double) rate, 1, 24 });
        const std::vector<float> samples (512, 0.25f);
        const float* channels[] { samples.data() };
        if (! writer || ! writer->write (channels, 1, 512) || ! writer->flush())
            return ScenarioResult::fail ("could not write short region source");
        first.file = decltype (first.file) (source.string());
    }
    AudioRegion second = first;
    second.timelineStart = 6 * rate;
    track.regions = shortClip ? std::vector<AudioRegion> { first } : std::vector<AudioRegion> { first, second };
    engine.getUndoManager().clearUndoHistory();
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.pressPeerKey ("0", '0'), "zoom-to-fit key was not handled"); } });
    if (shortClip)
    {
        steps->push_back ({ 300, [&host, &ctx]
        {
            const auto trim = host.tapeRegionPoint (0, 0, "trim-start");
            if (! ctx.expect (trim.size() == 2, "short trim point unavailable")) return;
            host.tapeRegionPointer (trim[0], trim[1], true);
            host.tapeRegionPointer (trim[0] + 1, trim[1], true);
            host.tapeRegionPointer (trim[0] + 1, trim[1], false);
        } });
        steps->push_back ({ 150, [&ctx, &session, &track]
        {
            const auto valid = [&ctx] (const AudioRegion& region, const std::string& what)
            {
                ctx.expect (region.timelineStart >= 0 && region.sourceOffset >= 0
                            && region.lengthInSamples > 0 && region.lengthInSamples <= 512
                            && region.sourceOffset + region.lengthInSamples <= 512,
                            what + " exceeded the short source bounds");
            };
            if (! ctx.expect (track.regions.size() == 1, "short trim changed region count")) return;
            valid (track.regions.front(), "left trim");
            const auto saved = ctx.tempDir() / "short-trim.json";
            if (! ctx.expect (SessionSerializer::save (session, saved), "could not save short trim")) return;
            Session reopened;
            if (ctx.expect (SessionSerializer::load (reopened, saved) && reopened.track (0).regions.size() == 1,
                            "could not reload short trim"))
                valid (reopened.track (0).regions.front(), "reloaded left trim");
        } });
    }
    else if (heldEditKeys)
    {
        const auto sameRegion = [] (const AudioRegion& a, const AudioRegion& b)
        {
            return a.timelineStart == b.timelineStart && a.lengthInSamples == b.lengthInSamples
                && a.sourceOffset == b.sourceOffset && a.fadeInSamples == b.fadeInSamples
                && a.fadeOutSamples == b.fadeOutSamples && std::abs (a.gainDb - b.gainDb) < 0.001f;
        };
        const std::array<std::pair<const char*, char>, 6> keys {{
            { "delete", 0 }, { "command + X", controlCharacter ('x') },
            { "command + V", controlCharacter ('v') }, { "command + E", controlCharacter ('e') },
            { "command + D", controlCharacter ('d') }, { "command + cursor right", 0 }
        }};
        for (const auto& key : keys)
        {
            auto preview = std::make_shared<std::vector<AudioRegion>>();
            const std::string name = key.first;
            steps->push_back ({ 150, [&engine, &track, first, second, rate]
            {
                track.regions = { first, second };
                engine.getUndoManager().clearUndoHistory();
                engine.getTransport().locate (3 * rate);
                auto& clipboard = engine.getRegionClipboard();
                clipboard.hasContent = true;
                clipboard.sourceTrack = 0;
                clipboard.region = second;
            } });
            steps->push_back ({ 700, [&host, &ctx, &track, point, preview, first, key, name]
            {
                *point = host.tapeRegionPoint (0, 0, "body");
                if (! ctx.expect (point->size() == 2, name + " anchor unavailable")) return;
                const auto trace = traceTapePreview (host, (*point)[0], (*point)[1]);
                if (! ctx.expect (track.regions.size() == 2 && track.regions.front().timelineStart > first.timelineStart,
                                  name + " made no held preview"))
                    ctx.note (trace.describe ((*point)[0], (*point)[1]));
                *preview = track.regions;
                host.pressPeerKey (name, key.second);
            } });
            steps->push_back ({ 150, [&host, &ctx, &engine, &track, point, preview, sameRegion, second, name]
            {
                if (ctx.expect (track.regions.size() == 2 && preview->size() == 2,
                                name + " reshaped regions during a held drag"))
                    ctx.expect (sameRegion (track.regions[0], (*preview)[0])
                                && sameRegion (track.regions[1], (*preview)[1]),
                                name + " changed the held preview");
                ctx.expect (! engine.getUndoManager().canUndo(), name + " added history before release");
                const auto& clipboard = engine.getRegionClipboard();
                ctx.expect (clipboard.hasContent && clipboard.sourceTrack == 0 && sameRegion (clipboard.region, second),
                            name + " changed the clipboard during a held drag");
                if (point->size() != 2) return;
                host.tapeRegionPointer ((*point)[0] + 48, (*point)[1], true);
                host.tapeRegionPointer ((*point)[0] + 48, (*point)[1], false);
                point->clear();
            } });
            steps->push_back ({ 150, [&ctx, &engine, &track, sameRegion, first, second, name]
            {
                if (ctx.expect (track.regions.size() == 2, name + " changed topology after release"))
                    ctx.expect (track.regions[0].timelineStart > first.timelineStart
                                && track.regions[0].lengthInSamples == first.lengthInSamples
                                && track.regions[0].sourceOffset == first.sourceOffset
                                && sameRegion (track.regions[1], second),
                                name + " retargeted a region after release");
                ctx.expect (engine.getUndoManager().canUndo(), name + " lost the completed drag's undo step");
                engine.getUndoManager().undo();
                if (ctx.expect (track.regions.size() == 2, name + " undo changed topology"))
                    ctx.expect (sameRegion (track.regions[0], first) && sameRegion (track.regions[1], second),
                                name + " undo restored the wrong region");
                ctx.expect (! engine.getUndoManager().canUndo(), name + " added more than one undo step");
            } });
        }
    }
    else
    {
        steps->push_back ({ 300, [] {}, [&host] { return host.clickAudioRegion (0, 0); },
                            "could not select first region", {}, kSettleBoundMs });
        steps->push_back ({ 150, [&host, &ctx, &track]
        {
            ctx.expect (host.pressPeerKey ("delete", 0), "delete key was not handled");
            ctx.expect (track.regions.size() == 1, "delete did not remove first region");
        } });
        steps->push_back ({ 700, [&host, &ctx, &track, point, second]
        {
            *point = host.tapeRegionPoint (0, 0, "body");
            if (! ctx.expect (point->size() == 2, "remaining region body unavailable")) return;
            host.tapeRegionPointer ((*point)[0], (*point)[1], true);
            host.tapeRegionPointer ((*point)[0] + 24, (*point)[1], true);
            ctx.expect (track.regions.size() == 1 && track.regions.front().timelineStart > second.timelineStart,
                        "held drag made no preview on remaining region");
            ctx.expect (host.pressPeerKey ("command + Z", controlCharacter ('z')), "held undo was not handled");
        } });
        steps->push_back ({ 150, [&host, &ctx, &track, point, first, second]
        {
            if (track.regions.size() == 2)
                ctx.expect (track.regions[0].timelineStart == first.timelineStart
                            && track.regions[1].timelineStart == second.timelineStart,
                            "undo reshaped regions without canceling the held preview");
            if (point->size() != 2) return;
            host.tapeRegionPointer ((*point)[0] + 48, (*point)[1], true);
            host.tapeRegionPointer ((*point)[0] + 48, (*point)[1], false);
            point->clear();
        } });
        steps->push_back ({ 150, [&ctx, &engine, &track, first, second]
        {
            if (track.regions.size() == 1)
            {
                ctx.expect (track.regions.front().timelineStart > second.timelineStart,
                            "gated undo lost the continuing drag");
                engine.getUndoManager().undo();
                ctx.expect (track.regions.size() == 1 && track.regions.front().timelineStart == second.timelineStart,
                            "drag undo lost the remaining region's original position");
                engine.getUndoManager().undo();
            }
            if (ctx.expect (track.regions.size() == 2, "delete undo did not restore both regions"))
                ctx.expect (track.regions[0].timelineStart == first.timelineStart
                            && track.regions[1].timelineStart == second.timelineStart,
                            "release retargeted a region after undo reshaped the list");
        } });
        // Reset mid-drag while the regions that own the preview still exist.
        steps->push_back ({ 150, [&host, &ctx, &track, point, first]
        {
            *point = host.tapeRegionPoint (0, 0, "body");
            if (! ctx.expect (point->size() == 2, "restored region body unavailable")) return;
            const auto trace = traceTapePreview (host, (*point)[0], (*point)[1]);
            if (! ctx.expect (! trace.beforePress && trace.afterMove && track.regions.size() == 2
                              && track.regions.front().timelineStart > first.timelineStart,
                              "no active drag preview at fixture teardown"))
                ctx.note (trace.describe ((*point)[0], (*point)[1]));
            host.resetForScenario();
            point->clear();
            ctx.expect (! host.tapeRegionDragActive() && track.regions.size() == 2
                        && track.regions.front().timelineStart == first.timelineStart,
                        "cancelling a held drag left its preview in the session");
        } });
    }
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar tapeDragUndoKeepsRegions { Scenario {
    "gui.tape_drag_undo_keeps_regions", { "gui", "tape", "region" }, Needs::Engine | Needs::Gui,
    {}, {}, 10000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTapeGestureBounds (host, ctx, false); }
} };

const ScenarioRegistrar tapeShortTrimBounds { Scenario {
    "gui.tape_short_trim_bounds", { "gui", "tape", "region" }, Needs::Engine | Needs::Gui,
    {}, {}, 10000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTapeGestureBounds (host, ctx, true); }
} };

const ScenarioRegistrar tapeHeldEditKeysKeepRegions { Scenario {
    "gui.tape_held_edit_keys_keep_regions", { "gui", "tape", "region", "keyboard" }, Needs::Engine | Needs::Gui,
    {}, {}, 20000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTapeGestureBounds (host, ctx, false, true); }
} };

// A region that reaches a track with nothing announcing it, as a take committed
// when the device stops does, shows on the tape strip within a tick of its timer.
std::optional<ScenarioResult> runTapeRepaintsUnannouncedRegions (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (engine.getStage() != AudioEngine::Stage::Recording && engine.getStage() != AudioEngine::Stage::Mixing)
        return ScenarioResult::skip ("requires a stage with the timeline");
    auto& midiTrack = session.track (0);
    auto& audioTrack = session.track (1);
    ctx.keep (midiTrack.mode);
    const auto view = host.tapeView();
    const bool timeline = host.setTimelineShown (true);
    ctx.cleanup ([&host, &midiTrack, &audioTrack, timeline, view,
                  midi = midiTrack.midiRegions.current(), audio = audioTrack.regions]
    {
        midiTrack.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (midi));
        audioTrack.regions = audio;
        host.setTimelineShown (timeline);
        host.restoreTapeView (view);
    });
    midiTrack.mode.store ((int) Track::Mode::Midi);
    const double rate = engine.getTimelineSampleRate();
    MidiRegion midi;
    midi.timelineStart = (std::int64_t) std::llround (rate);
    midi.lengthInTicks = 1920;
    midi.lengthInSamples = (std::int64_t) std::llround (rate);
    midi.notes = { { 1, 60, 100, 0, 480 } };
    midiTrack.midiRegions.publish (std::make_unique<std::vector<MidiRegion>> (std::vector<MidiRegion> { midi }));
    AudioRegion audio;
    audio.lengthInSamples = (std::int64_t) std::llround (rate);
    audioTrack.regions = { audio };

    const auto paints = std::make_shared<int> (-1);
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.pressPeerKey ("0", '0'), "the zoom-to-fit key was not handled"); } });
    steps->push_back ({ 500, [&host, paints] { *paints = host.tapePaints(); } });
    steps->push_back ({ 500, [&host, &ctx, &midiTrack, midi, rate, paints]
    {
        if (host.tapePaints() != *paints)
        {
            ctx.complete (ScenarioResult::skip (
                "the tape strip repaints with nothing changed on this display, so an unannounced change cannot be told apart"));
            return;
        }
        auto later = midi;
        later.timelineStart += (std::int64_t) std::llround (rate * 2.0);
        midiTrack.midiRegions.mutate ([&later] (std::vector<MidiRegion>& v) { v.push_back (later); });
    } });
    steps->push_back ({ 300, [&host, &ctx, &audioTrack, audio, rate, paints]
    {
        ctx.expect (host.tapePaints() > *paints, "a MIDI region committed with no broadcast did not repaint the tape strip");
        *paints = host.tapePaints();
        auto later = audio;
        later.timelineStart += (std::int64_t) std::llround (rate * 2.0);
        audioTrack.regions.push_back (later);
    } });
    steps->push_back ({ 300, [&host, &ctx, paints]
    { ctx.expect (host.tapePaints() > *paints, "an audio region committed with no broadcast did not repaint the tape strip"); } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar tapeRepaintsUnannouncedRegions { Scenario {
    "gui.tape_repaints_unannounced_regions", { "gui", "tape" }, Needs::Engine | Needs::Gui,
    {}, {}, 10000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTapeRepaintsUnannouncedRegions (host, ctx); }
} };

// The playhead band follows the display's vblank only while the playhead can
// move, so an idle window lets the frame timer rest; a locate while stopped
// still shows on the next tick of the strip's own timer.
std::optional<ScenarioResult> runTapePlayheadVBlankWhileMoving (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& transport = engine.getTransport();
    if (! transport.isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (engine.getStage() != AudioEngine::Stage::Recording && engine.getStage() != AudioEngine::Stage::Mixing)
        return ScenarioResult::skip ("requires a stage with the timeline");
    const auto view = host.tapeView();
    const bool timeline = host.setTimelineShown (true);
    ctx.cleanup ([&host, &engine, &transport, timeline, view, position = transport.getPlayhead()]
    {
        engine.stop();
        transport.setPlayhead (position);
        host.setTimelineShown (timeline);
        host.restoreTapeView (view);
    });

    const auto stopped = [&host, &ctx, &engine]
    {
        engine.stop();
        ctx.waitUntil ([&host] { return ! host.tapePlayheadOnVBlank(); }, 3000,
                       [&ctx] { ctx.complete (ctx.verdict()); },
                       "the tape strip's playhead stayed on the vblank after the transport stopped");
    };
    const auto rolling = [&host, &ctx, &engine, stopped]
    {
        engine.play();
        ctx.waitUntil ([&host] { return host.tapePlayheadOnVBlank(); }, 3000, stopped,
                       "the tape strip's playhead did not follow the vblank while the transport rolled");
    };
    ctx.waitUntil ([&host] { return ! host.tapePlayheadOnVBlank(); }, 3000,
                   [&host, &ctx, &engine, &transport, rolling]
    {
        const auto paints = host.tapePaints();
        transport.setPlayhead (transport.getPlayhead()
                               + (std::int64_t) std::llround (engine.getTimelineSampleRate() * 2.0));
        ctx.waitUntil ([&host, paints] { return host.tapePaints() > paints; }, 2000, [&host, &ctx, rolling]
        {
            ctx.waitUntil ([&host] { return ! host.tapePlayheadOnVBlank(); }, 3000, rolling,
                           "the tape strip's playhead stayed on the vblank after a locate while stopped");
        }, "a locate while stopped did not repaint the tape strip");
    }, "the tape strip's playhead followed the vblank with the transport stopped and the playhead still");
    return std::nullopt;
}

const ScenarioRegistrar tapePlayheadVBlankWhileMoving { Scenario {
    "gui.tape_playhead_vblank_only_while_moving", { "gui", "tape" }, Needs::Engine | Needs::Gui,
    {}, {}, 20000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTapePlayheadVBlankWhileMoving (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
