#include "../GuiScenarioSupport.h"

#include <algorithm>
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
// The probe reads the tree and acts on it from outside the process, which
// is the only way to know what assistive technology sees; this case holds the
// fixture open meanwhile and checks that every request the probe made reached
// the producer. Only a probe leg runs it.
constexpr int kProbeBoundMs = 150000;

bool acted (const std::vector<std::string>& actions, const std::string& prefix)
{
    return std::any_of (actions.begin(), actions.end(),
                        [&prefix] (const std::string& line) { return line.rfind (prefix, 0) == 0; });
}

std::optional<ScenarioResult> runAccessibilityFixture (GuiHost& host, ScenarioContext& ctx)
{
    const char* directory = std::getenv ("DUSKSTUDIO_A11Y_PROBE_DIR");
    if (directory == nullptr || *directory == '\0')
        return ScenarioResult::skip ("runs under an accessibility probe leg, with DUSKSTUDIO_A11Y_PROBE_DIR");
    if (! host.canEmbedPluginEditors() || ! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires an embeddable window with no modal");

    ctx.cleanup ([&host] { host.closeAccessibilityFixture(); });
    if (! host.openAccessibilityFixture (std::filesystem::path (directory)))
        return ScenarioResult::fail ("the accessibility fixture did not open (native UI and AccessKit required)");

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, [&host] { return host.accessibilityFixtureReady(); },
        "the fixture's tree never reached the accessibility bridge" });
    steps->push_back ({ 0, [] {}, [&host] { return host.accessibilityProbeFinished(); },
        "the probe never wrote done", {}, kProbeBoundMs });
    steps->push_back ({ 0, [&host, &ctx]
    {
        const auto actions = host.accessibilityFixtureActions();
        for (const auto& line : actions)
            ctx.note ("acted on: " + line);
        ctx.expect (acted (actions, "mute\ttoggle"), "the probe's click on Mute did not toggle it");
        ctx.expect (acted (actions, "units\ttoggle"), "the probe's click on Show decibels did not toggle it");
        ctx.expect (acted (actions, "freeze\tpress"), "the probe's click on Freeze did not press it");
        ctx.expect (acted (actions, "level\tsetValue\t0.2500"), "the probe's value for Level did not reach it");
        ctx.expect (acted (actions, "level\tfocus"), "the probe's focus request for Level did not reach it");
    } });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar accessibilityFixture { Scenario {
    "gui.a11y_fixture", { "gui", "a11y" }, Needs::Engine | Needs::Gui,
    {}, {}, 180000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runAccessibilityFixture (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
