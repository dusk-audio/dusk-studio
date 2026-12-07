#include "../GuiScenarioSupport.h"
#include "../../console/ConsoleTooltips.h"

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
using Clock = std::chrono::steady_clock;

constexpr const char* kName = "track.0.name";
constexpr const char* kNameTip = "Double-click to rename, right-click for colour";
constexpr const char* kBusFader = "bus.0.fader";
constexpr const char* kMeter = "track.0.meter";
constexpr const char* kBusFaderTip = "Bus fader (-90..+12 dB). Double-click for 0 dB; Shift-drag for fine.";

bool consoleUp (GuiHost& host)
{
    return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0
        && ! host.consoleControlPoint (kName).empty() && ! host.consoleControlPoint (kBusFader).empty()
        && ! host.consoleControlPoint (kMeter).empty();
}

std::string printTip (const Track& track)
{
    const bool midi = track.mode.load() == static_cast<int> (Track::Mode::Midi);
    if (track.frozen.load()) return "FROZEN - ";
    if (midi || ! track.regions.empty()) return "FREEZE - ";
    return "PRINT - ";
}

// The pointer resting on a strip's name shows its tooltip once the hover delay has
// passed, not before; moving onto a bus fader hides it and shows the fader's after
// its own delay; a press hides the name's, which stays hidden after the release
// while the pointer stays; PRINT's tooltip says what the button is now.
std::optional<ScenarioResult> runNativeConsoleTooltips (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");
    ctx.cleanup ([&host, tapeTrack = host.tapeSelectedTrack(), strip = host.consoleFocusedStrip()]
    {
        drainModals (host);
        host.restoreTrackFocus (tapeTrack, strip);
    });
    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Recording);

    auto hoveredAt = std::make_shared<Clock::time_point>();
    const auto hover = [&host, &ctx, hoveredAt] (const char* control)
    {
        *hoveredAt = Clock::now();
        ctx.expect (host.hoverConsoleControl (control), std::string ("the console has no ") + control + " to hover");
    };
    const auto waited = [&ctx, hoveredAt] (const std::string& what)
    {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds> (Clock::now() - *hoveredAt).count();
        ctx.expect (Clock::now() - *hoveredAt >= console::kTooltipDelay,
                    what + " showed " + std::to_string (ms) + " ms after the pointer came to rest");
    };

    // Each step waits for its condition, then runs. The pointer goes to a meter first,
    // which has no tooltip, so the name's delay starts with the move onto it whatever
    // an earlier case left under the pointer.
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 300, [&ctx, &host]
    {
        ctx.expect (host.hoverConsoleControl (kMeter), "the console has no track 1 meter to hover");
    }, [&host] { return consoleUp (host); }, "the native console never drew track 1's name and bus 1's fader" });
    steps->push_back ({ 0, [hover] { hover (kName); }, [&host] { return host.consoleTooltip().empty(); },
                        "a tooltip stayed up over track 1's meter" });
    steps->push_back ({ 0, [waited, hover]
    {
        waited ("the name's tooltip");
        hover (kBusFader);
    }, [&host] { return host.consoleTooltip() == kNameTip; }, "resting on track 1's name never showed its tooltip" });
    steps->push_back ({ 0, [] {}, [&host] { return host.consoleTooltip().empty(); },
                        "moving onto bus 1's fader did not hide the name's tooltip" });
    steps->push_back ({ 0, [waited, hover]
    {
        waited ("the bus fader's tooltip");
        hover (kName);
    }, [&host] { return host.consoleTooltip() == kBusFaderTip; }, "resting on bus 1's fader never showed its tooltip" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelPointer ("console", kName, 0.5f, true), "the console took no press on the name");
    }, [&host] { return host.consoleTooltip() == kNameTip; }, "the name's tooltip did not come back" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelPointer ("console", kName, 0.5f, false), "the console took no release on the name");
    }, [&host] { return host.consoleTooltip().empty(); }, "a press on the name did not hide its tooltip" });
    steps->push_back ({ 1500, [&host, &ctx]
    {
        ctx.expect (host.consoleTooltip().empty(),
                    "the name's tooltip came back after the press while the pointer stayed");
        ctx.expect (host.hoverConsoleControl ("track.0.print"), "track 1 shows no PRINT / FREEZE button to hover");
    } });
    steps->push_back ({ 0, [] {}, [&host, &ctx]
    { return host.consoleTooltip().rfind (printTip (ctx.session().track (0)), 0) == 0; },
       "PRINT's tooltip did not say what the button is now" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar nativeConsoleTooltips { Scenario {
    "gui.native_console_tooltips", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleTooltips (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
