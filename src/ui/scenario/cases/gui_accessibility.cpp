#include "../GuiScenarioSupport.h"
#include "../../mastering/MasteringPageModel.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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

// The native console's tree, read and driven by the probe as the fixture's is:
// the case pages the console so most strips are off the page, tells the probe,
// and once it is done checks that what it set reached the session, on the page
// and off it, and that its click on bus 2's automation mode opened the menu.
std::optional<ScenarioResult> runAccessibleConsole (GuiHost& host, ScenarioContext& ctx)
{
    const char* directory = std::getenv ("DUSKSTUDIO_A11Y_PROBE_DIR");
    if (directory == nullptr || *directory == '\0')
        return ScenarioResult::skip ("runs under an accessibility probe leg, with DUSKSTUDIO_A11Y_PROBE_DIR");
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");

    auto& session = ctx.session();
    for (const int t : { 0, 1, 2, 19 })
    {
        auto& strip = session.track (t).strip;
        ctx.keep (strip.faderDb);
        ctx.keep (strip.pan);
        ctx.keep (strip.mute);
        strip.faderDb.store (0.0f);
        strip.pan.store (0.0f);
        strip.mute.store (false);
    }
    ctx.keep (session.bus (1).strip.automationMode);
    session.bus (1).strip.automationMode.store ((int) AutomationMode::Off);
    ctx.cleanup ([&session, soloed = session.bus (1).strip.solo.load()] { session.setBusSoloed (1, soloed); });
    session.setBusSoloed (1, false);
    // Cleanups run last first: the window takes its size back before the page
    // is chosen again, since the strips a page holds depend on the width.
    ctx.cleanup (host.preserveKeyboardFocus());
    if (const auto size = host.mainWindowSize(); size.size() >= 2)
        ctx.cleanup ([&host, size] { host.resizeMainWindow (size[0], size[1]); });
    const std::filesystem::path probe (directory);

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.resizeMainWindow (1280, 860), "the main window did not take 1280 x 860");
        host.restoreTrackFocus (host.tapeSelectedTrack(), 0);
    } });
    steps->push_back ({ 0, [probe] { std::ofstream (probe / "ready") << "ready\n"; }, [&host]
    {
        return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0
            && host.consolePageCount() > 2 && host.consoleBank() == 0;
    }, "the native console never showed the first of several pages" });
    steps->push_back ({ 0, [&host, &ctx, &session]
    {
        const auto within = [] (float a, float b) { return std::abs (a - b) < 1.0e-3f; };
        ctx.expect (session.track (0).strip.mute.load(), "the probe's click did not mute track 1");
        ctx.expect (session.track (1).strip.faderDb.load() <= ChannelStripParams::kFaderMinDb + 1.0e-3f,
                    "the probe did not take track 2's fader to -INF");
        ctx.expect (within (session.track (1).strip.pan.load(), -0.42f), "the probe did not pan track 2 to L42");
        ctx.expect (within (session.track (2).strip.faderDb.load(), -6.0f), "the probe did not set track 3 to -6 dB");
        ctx.expect (within (session.track (19).strip.faderDb.load(), -3.0f),
                    "the probe could not set track 20, off the page, to -3 dB");
        ctx.expect (! session.track (2).strip.faderTouched.load(), "track 3's fader was left held");
        ctx.expect (host.consoleFocusedStrip() == 4, "the probe's focus on track 5 did not focus its strip");
        ctx.expect (session.bus (1).strip.solo.load() && session.anyBusSoloed(),
                    "the probe's click did not solo bus 2");
        const auto items = host.contextMenuItems();
        ctx.expect (host.contextMenuNative() && std::find (items.begin(), items.end(), "Touch") != items.end(),
                    "the probe's click on bus 2's automation mode did not open its menu");
        ctx.expect (session.bus (1).strip.automationMode.load() == (int) AutomationMode::Off,
                    "opening bus 2's automation menu changed its mode");
        drainModals (host);
    }, [probe]
    {
        std::error_code ignored;
        return std::filesystem::exists (probe / "done", ignored);
    }, "the probe never wrote done", {}, kProbeBoundMs });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

std::optional<ScenarioResult> runAccessibleMastering (GuiHost& host, ScenarioContext& ctx)
{
    const char* directory = std::getenv ("DUSKSTUDIO_A11Y_PROBE_DIR");
    if (directory == nullptr || *directory == '\0')
        return ScenarioResult::skip ("runs under an accessibility probe leg, with DUSKSTUDIO_A11Y_PROBE_DIR");
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");

    const std::filesystem::path probe (directory);
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size and its limits are unavailable");
    ctx.cleanup (host.preserveKeyboardFocus());
    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Mastering);
    ctx.cleanup ([&host, size, module = host.masteringModuleIndex(),
                  target = ctx.session().mastering().targetPresetIndex.load()]
    {
        drainModals (host);
        host.restoreMasteringTarget (target);
        host.restoreMasteringModule (module);
        host.resizeMainWindow (size[0], size[1]);
    });
    ctx.expect (host.resizeMainWindow (size[2], size[3]), "could not enter compact mode");
    host.restoreMasteringTarget (2);
    host.restoreMasteringModule (2);
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [probe] { std::ofstream (probe / "ready") << "ready\n"; }, [&host]
    {
        return host.panelShown ("mastering-page") == 1 && host.panelFrames ("mastering-page").value_or (0) > 0;
    }, "the mastering page never appeared" });
    steps->push_back ({ 0, [] {}, [probe]
    {
        std::error_code ignored;
        return std::filesystem::exists (probe / "done", ignored);
    }, "the probe never wrote done", {}, kProbeBoundMs });
    steps->push_back ({ 0, [&host, &ctx]
    {
        const auto items = host.contextMenuItems();
        for (int i = 0; i < mastering::kNumTargets; ++i)
            ctx.expect (std::find (items.begin(), items.end(), mastering::targetLabel (i)) != items.end(),
                        "missing loudness target " + mastering::targetLabel (i));
    }, [&host] { return host.contextMenuNative(); }, "the probe did not open the Target menu" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar accessibleMastering { Scenario {
    "gui.a11y_mastering", { "gui", "a11y", "mastering" }, Needs::Engine | Needs::Gui,
    {}, {}, 180000, runAccessibleMastering
} };

const ScenarioRegistrar accessibleConsole { Scenario {
    "gui.a11y_console", { "gui", "a11y", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 180000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runAccessibleConsole (host, ctx); }
} };

const ScenarioRegistrar accessibilityFixture { Scenario {
    "gui.a11y_fixture", { "gui", "a11y" }, Needs::Engine | Needs::Gui,
    {}, {}, 180000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runAccessibilityFixture (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
