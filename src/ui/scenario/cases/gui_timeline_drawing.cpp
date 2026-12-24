#include "../GuiScenarioSupport.h"
#include "../../../session/RegionEditActions.h"
#include "../../../session/SessionSerializer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
constexpr int kPastedRegions = 3;

// Window pixels per unit of the points GuiHost hands out.
double captureScale (GuiHost& host, const Capture& capture)
{
    const auto size = host.mainWindowSize();
    return size.empty() || size[0] <= 0 ? 1.0 : static_cast<double> (capture.width) / size[0];
}

std::optional<Capture> readWindow (GuiHost& host, ScenarioContext& ctx, const std::string& panel, const std::string& name)
{
    const auto ppm = ctx.tempDir() / (name + ".ppm");
    if (! ctx.expect (host.capturePanel (panel, ppm), "the " + panel + " window could not be read back for " + name))
        return std::nullopt;
    keepCapture (ppm);
    auto capture = readCapture (ppm);
    ctx.expect (capture.has_value(), name + " does not read as a picture");
    return capture;
}

// The share of a region's columns a waveform runs through. Inside its rim the body
// behind it is one flat colour.
double waveformShare (GuiHost& host, const Capture& capture, int track)
{
    const auto left = host.tapeRegionPoint (track, 0, "trim-start");
    const auto right = host.tapeRegionPoint (track, 0, "trim-end");
    if (left.size() < 2 || right.size() < 2) return 0.0;
    const double scale = captureScale (host, capture);
    const int x0 = static_cast<int> (left[0] * scale) + 4, x1 = static_cast<int> (right[0] * scale) - 4;
    const int middle = static_cast<int> (left[1] * scale), reach = static_cast<int> (3.0 * scale);
    int inked = 0;
    for (int x = x0; x < x1; ++x)
    {
        double darkest = 255.0, brightest = 0.0;
        for (int y = middle - reach; y <= middle + reach; ++y)
        {
            const double luma = capture.meanLuma (x, y, 1, 1);
            darkest = std::min (darkest, luma);
            brightest = std::max (brightest, luma);
        }
        inked += brightest - darkest > 15.0 ? 1 : 0;
    }
    return x1 > x0 ? static_cast<double> (inked) / (x1 - x0) : 0.0;
}

// While the timeline is folded it reads its regions' waveforms, so its first
// picture once it opens has every one: after an edit, and after a session opens.
std::optional<ScenarioResult> runTimelineOpensWithWaveforms (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("this build draws no waveforms on the timeline");
   #else
    AudioRegion region;
    if (auto early = seedTapeRegion (host, ctx, region)) return early;
    auto& engine = ctx.engine();
    auto& session = ctx.session();

    const auto folder = currentSessionDirectory (session);
    auto pasted = std::make_shared<std::vector<AudioRegion>>();
    for (int i = 0; i < kPastedRegions; ++i)
    {
        const auto file = folder / ("Pasted " + std::to_string (i + 1) + ".wav");
        if (! writeRampFixture (file, engine.getCurrentSampleRate(), region.sourceOffset + region.lengthInSamples))
            return ScenarioResult::fail ("could not write a region's audio");
        auto copy = loadMonoFixtureRegion (ctx, file, region.lengthInSamples);
        if (! copy) return ctx.verdict();
        copy->timelineStart = region.timelineStart;
        copy->sourceOffset = region.sourceOffset;
        pasted->push_back (std::move (*copy));
        ctx.keep (session.track (i + 1).mode);
        session.track (i + 1).mode.store ((int) Track::Mode::Mono);
    }

    auto wanted = std::make_shared<int> (0);
    auto unread = std::make_shared<int> (0);
    auto paints = std::make_shared<int> (0);
    auto steps = std::make_shared<std::vector<Step>>();
    const auto pushOpensComplete = [&host, &ctx, steps, wanted, unread, paints] (const std::string& after,
                                                                                const std::string& capture)
    {
        steps->push_back ({ 0, [&host, unread, paints]
        {
            *unread = host.tapeWaveforms().paintedUnread;
            *paints = host.tapePaints();
            host.setTimelineShown (true);
        }, [&host, wanted] { return host.tapeWaveforms().read >= *wanted; },
            "the folded timeline did not read its regions' waveforms after " + after, {}, 5000 });
        steps->push_back ({ 0, [&host, &ctx, unread, after]
        {
            const int bare = host.tapeWaveforms().paintedUnread - *unread;
            ctx.expect (bare == 0, "the timeline opened with " + std::to_string (bare) + " regions without their waveform after "
                                       + after);
            for (int track = 1; track <= kPastedRegions; ++track)
                ctx.expect (! host.tapeRegionPoint (track, 0, "body").empty(),
                            "track " + std::to_string (track + 1) + "'s region is not on screen after " + after);
        }, [&host, paints] { return host.tapePaints() > *paints; }, "the timeline did not draw after " + after, {}, 5000 });
        steps->push_back ({ 200, [&host, &ctx, after, capture]
        {
            if (! panelReadable (host)) return;
            const auto window = readWindow (host, ctx, "main", capture);
            if (! window) return;
            for (int track = 1; track <= kPastedRegions; ++track)
            {
                const double share = waveformShare (host, *window, track);
                ctx.expect (share > 0.5, "track " + std::to_string (track + 1) + "'s region shows a waveform on only "
                                             + std::to_string (share) + " of its width after " + after);
            }
        } });
    };

    steps->push_back ({ 300, [&host] { host.setTimelineShown (false); } });
    steps->push_back ({ 300, [&host, &ctx, &engine, &session, pasted, wanted]
    {
        *wanted = host.tapeWaveforms().read + kPastedRegions;
        auto& undo = engine.getUndoManager();
        undo.beginNewTransaction ("Paste regions");
        for (int i = 0; i < kPastedRegions; ++i)
            ctx.expect (undo.perform (new PasteRegionAction (session, engine, i + 1, (*pasted)[(std::size_t) i])),
                        "a region was not pasted");
    } });
    pushOpensComplete ("a paste", "timeline-opened-after-paste");

    steps->push_back ({ 0, [&host, &ctx, &session, folder, wanted]
    {
        host.setTimelineShown (false);
        const auto saved = folder / "session.json";
        if (! ctx.expect (SessionSerializer::save (session, saved), "could not save the session")) return;
        reopenSavedSession (host, saved);
        // The seeded region's file is read again too.
        *wanted = kPastedRegions + 1;
        ctx.expect (host.tapeWaveforms().read < *wanted, "opening a session kept the waveforms of the one before");
        ctx.expect (host.timelineViewMatches (false), "opening a session unfolded the timeline");
    } });
    pushOpensComplete ("a session opened", "timeline-opened-after-session");
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar timelineOpensWithWaveforms { Scenario {
    "gui.timeline_opens_with_waveforms", { "gui", "timeline" }, Needs::Engine | Needs::Gui,
    {}, {}, 25000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTimelineOpensWithWaveforms (host, ctx); }
} };

// Both forms of the timeline take the theme while they are up: its names, its
// ruler, its rows, its regions and the prompts it opens, and the ribbon it folds into.
std::optional<ScenarioResult> runTimelineLightTheme (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("this build has no Light theme");
   #else
    if (! panelReadable (host)) return ScenarioResult::skip (kNoReadBack);
    AudioRegion region;
    if (auto early = seedTapeRegion (host, ctx, region)) return early;
    ctx.cleanup ([&host, light = host.lightAppearance()] { host.setLightAppearance (light); });
    host.setLightAppearance (false);

    const auto expectShade = [&ctx] (const std::string& what, double luma, bool light)
    {
        ctx.note (what + (light ? " in Light: " : " in Dark: ") + std::to_string (static_cast<int> (std::lround (luma))));
        ctx.expect (light ? luma > 150.0 : luma >= 0.0 && luma < 90.0,
                    what + " has a mean brightness of " + std::to_string (luma) + (light ? " in Light" : " in Dark"));
    };
    auto regionLuma = std::make_shared<double> (0.0);
    auto steps = std::make_shared<std::vector<Step>>();
    const auto pushTimeline = [&host, &ctx, steps, regionLuma, expectShade] (bool light)
    {
        steps->push_back ({ 400, [&host, &ctx, regionLuma, expectShade, light]
        {
            const auto window = readWindow (host, ctx, "main", light ? "timeline-light" : "timeline-dark");
            const auto body = host.tapeRegionPoint (0, 0, "body");
            const auto name = host.tapeTrackNamePoint (1);
            const int row = host.tapeTrackRowY (0), rowHeight = host.tapeTrackRowY (1) - row;
            if (! window || ! ctx.expect (body.size() == 2 && name.size() == 2 && row > 0 && rowHeight > 0,
                                          "the timeline's rows are not on screen"))
                return;
            const double scale = captureScale (host, *window);
            const auto luma = [&window, scale] (int x, int y, int w, int h)
            {
                return window->meanLuma (static_cast<int> (x * scale), static_cast<int> (y * scale),
                                         static_cast<int> (w * scale), static_cast<int> (h * scale));
            };
            expectShade ("the name column", luma (name[0] - 12, name[1] - 4, 24, 8), light);
            expectShade ("the ruler", luma (body[0] - 20, row - rowHeight / 2 - 12, 40, 6), light);
            expectShade ("an empty row", luma (body[0] - 20, name[1] - 4, 40, 8), light);
            const double shade = luma (body[0] - 20, body[1] - 4, 40, 8);
            if (light)
                ctx.expect (shade > *regionLuma + 50.0, "a region is as dark in Light as in Dark: " + std::to_string (shade)
                                                            + " and " + std::to_string (*regionLuma));
            *regionLuma = shade;
        } });
    };
    const auto pushRibbon = [&host, &ctx, steps, expectShade] (bool light)
    {
        steps->push_back ({ 400, [&host, &ctx, expectShade, light]
        {
            if (const auto ribbon = readWindow (host, ctx, "mini-timeline", light ? "ribbon-light" : "ribbon-dark"))
                expectShade ("the folded timeline", ribbon->meanLuma (0, 0, ribbon->width, ribbon->height), light);
        }, [&host] { return host.panelFrames ("mini-timeline").value_or (0) > 0; }, "the folded timeline did not draw",
            {}, 5000 });
    };

    pushTimeline (false);
    steps->push_back ({ 0, [&host] { host.setLightAppearance (true); } });
    pushTimeline (true);
    steps->push_back ({ 0, [&host, &ctx, at = region.timelineStart]
    {
        ctx.session().addMarker (at, "Verse");
        ctx.expect (host.clickTapeMarker (0, true), "the marker did not take a right-click");
    } });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickContextMenuItem ("Rename \"Verse\"..."); },
                        "the marker's menu has no Rename item", {}, kSettleBoundMs });
    steps->push_back ({ 300, [&host, &ctx, expectShade]
    {
        if (const auto prompt = readWindow (host, ctx, "alert", "rename-light"))
            expectShade ("the marker's Rename prompt", prompt->meanLuma (0, 0, prompt->width, prompt->height), true);
        drainModals (host);
    }, [&host] { return host.alertNative() && host.panelFrames ("alert").value_or (0) > 0; },
        "the marker's Rename prompt did not open", {}, 5000 });
    steps->push_back ({ 0, [&host] { host.setTimelineShown (false); } });
    pushRibbon (true);
    steps->push_back ({ 0, [&host] { host.setLightAppearance (false); } });
    pushRibbon (false);
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar timelineLightTheme { Scenario {
    "gui.timeline_light_theme", { "gui", "timeline" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runTimelineLightTheme (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
