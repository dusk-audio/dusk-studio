#include "../GuiScenarioSupport.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
using console::EditorKind;
using console::EditorRef;

constexpr int kBoundMs = 30000;

bool consoleUp (GuiHost& host)
{
    return host.panelShown ("console") == 1 && host.panelFrames ("console").value_or (0) > 0;
}

bool menuHas (const GuiHost& host, const std::string& text)
{
    const auto items = host.contextMenuItems();
    return std::find (items.begin(), items.end(), text) != items.end();
}

bool closeTo (float value, float expected, float tolerance = 0.05f)
{
    return std::abs (value - expected) < tolerance;
}

bool shows (GuiHost& host, const std::string& control)
{
    return ! host.consoleControlPoint (control).empty();
}

// The master at unity, unmuted, stereo, its Tube EQ flat and out, the tape out on
// its default deck with automation off, in the mixing stage at full screen; the
// cleanup puts all of it back.
std::optional<ScenarioResult> beginMasterCase (GuiHost& host, ScenarioContext& ctx)
{
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");
    auto& master = ctx.session().master();
    for (auto* value : { &master.faderDb, &master.eqLfBoost, &master.eqLfAtten, &master.eqLfFreq, &master.eqHfBoost,
                         &master.eqHfBoostFreq, &master.eqHfBoostBandwidth, &master.eqHfAtten, &master.eqHfAttenFreq,
                         &master.eqOutputGainDb, &master.eqMidLowFreq, &master.eqMidLowPeak, &master.eqMidDipFreq,
                         &master.eqMidDip, &master.eqMidHighFreq, &master.eqMidHighPeak, &master.tape.inputGainDb,
                         &master.tape.bias, &master.tape.outputGainDb })
        ctx.keep (*value);
    for (auto* flag : { &master.mute, &master.monoSum, &master.eqEnabled, &master.eqMidEnabled, &master.eqMidIn,
                        &master.tapeEnabled, &master.tape.autoCal, &master.tape.autoComp })
        ctx.keep (*flag);
    for (auto* choice : { &master.automationMode, &master.tape.machine, &master.tape.speed })
        ctx.keep (*choice);
    master.faderDb.store (0.0f);
    master.mute.store (false);
    master.monoSum.store (false);
    master.automationMode.store ((int) AutomationMode::Off);
    master.eqEnabled.store (false);
    for (auto* gain : { &master.eqLfBoost, &master.eqLfAtten, &master.eqHfBoost, &master.eqHfAtten })
        gain->store (0.0f);
    master.eqHfBoostFreq.store (8000.0f);
    master.tapeEnabled.store (false);
    master.tape.machine.store (0);
    master.tape.speed.store (1);
    master.tape.inputGainDb.store (0.0f);
    master.tape.outputGainDb.store (0.0f);
    master.tape.bias.store (50.0f);
    master.tape.autoCal.store (true);
    master.tape.autoComp.store (true);

    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");
    static constexpr std::array masterEditors { EditorKind::masterEq, EditorKind::masterComp, EditorKind::masterTape };
    keepStage (host, ctx);
    ctx.cleanup ([&host, size, tapeTrack = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip()]
    {
        host.restoreTrackFocus (tapeTrack, focused);
        host.resizeMainWindow (size[0], size[1]);
    });
    keepFullscreenMode (host, ctx);
    ctx.cleanupOnceSettled ([&host]
    {
        return ! host.panelCapturesKeyboard ("console")
            && std::none_of (masterEditors.begin(), masterEditors.end(), [&host] (EditorKind kind)
            { return host.consoleEditorOpen ({ kind, 0 }); });
    }, 3000, "the master controls kept the keyboard during cleanup");
    ctx.cleanup ([&host]
    {
        drainModals (host);
        for (const auto kind : masterEditors)
            if (host.consoleEditorOpen ({ kind, 0 })) host.toggleConsoleEditor ({ kind, 0 });
        if (host.panelCapturesKeyboard ("console")) host.panelInput ("console", "escape");
    });
    host.switchToStage (GuiHost::Stage::Mixing);
    if (! host.fullScreen()) host.pressKey ("F11");
    return std::nullopt;
}

std::function<bool()> masterShown (GuiHost& host, const std::string& what)
{
    return [&host, what] { return host.fullScreen() && consoleUp (host) && shows (host, what); };
}

// A press at `from` down a control and a drag to `to` down another, released there.
void pushDrag (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& from, float fromAt,
               const std::string& to, float toAt)
{
    steps.push_back ({ 100, [&host, &ctx, from, fromAt]
    { ctx.expect (host.panelPointer ("console", from, fromAt, true), "the console has no " + from); } });
    steps.push_back ({ 100, [&host, &ctx, to, toAt]
    { ctx.expect (host.panelPointer ("console", to, toAt, true), "the console has no " + to); } });
    steps.push_back ({ 100, [&host, &ctx, to, toAt]
    { ctx.expect (host.panelPointer ("console", to, toAt, false), "the drag on the console did not let go"); } });
}

// A click on a console control, then a wait for what it should do.
void pushClick (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& target,
                std::function<bool()> done, const std::string& timeout)
{
    steps.push_back ({ 100, [&host, &ctx, target]
    { ctx.expect (host.panelClick ("console", target), "the console has no " + target); } });
    steps.push_back ({ 0, [] {}, std::move (done), timeout });
}

// A click or right-click that opens a native menu showing `shows`, then a pick from it.
void pushMenuPick (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& target,
                   bool right, const std::string& showsItem, const std::string& item)
{
    steps.push_back ({ 100, [&host, &ctx, target, right]
    {
        ctx.expect (right ? host.panelRightClick ("console", target) : host.panelClick ("console", target),
                    "the console has no " + target);
    } });
    steps.push_back ({ 0, [&host, &ctx, item]
    {
        ctx.expect (host.contextMenuNative(), "the menu was not drawn natively");
        ctx.expect (host.clickContextMenuItem (item), "the menu has no " + item);
    }, [&host, showsItem] { return menuHas (host, showsItem); },
       "a click on " + target + " opened no menu with " + showsItem });
}

// A typed value into a readout: a click on it, the text, then Return.
void pushTyped (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& readout,
                const std::string& text)
{
    steps.push_back ({ 100, [&host, &ctx, readout]
    { ctx.expect (host.panelClick ("console", readout), "the console has no " + readout); } });
    appendPanelTextCommit (host, ctx, steps, "console", text);
}

// The master's fader dragged and typed, M and MONO, a Tube EQ knob turned and a
// frequency typed, the header's Reset EQ, and READ from the automation menu
// locking the fader and leaving M.
std::optional<ScenarioResult> runNativeConsoleMaster (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (auto early = beginMasterCase (host, ctx)) return early;
    auto& master = ctx.session().master();

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, masterShown (host, "master.eq.lfBoost"), "the console never showed the master's EQ",
                        {}, kBoundMs });

    pushDrag (host, ctx, *steps, "master.fader", 0.5f, "master.fader", 0.0f);
    steps->push_back ({ 0, [] {}, [&master] { return ! master.faderTouched.load() && closeTo (master.faderDb.load(), 12.0f); },
                        "a drag to the top of the master fader did not set +12 dB inside one touch" });
    pushTyped (host, ctx, *steps, "master.fader.value", "-6");
    steps->push_back ({ 0, [] {}, [&master] { return closeTo (master.faderDb.load(), -6.0f); },
                        "typing -6 into the master fader's readout did not set -6 dB" });

    pushClick (host, ctx, *steps, "master.mute", [&master] { return master.mute.load(); },
               "a click on M did not mute the master");
    pushClick (host, ctx, *steps, "master.mute", [&master] { return ! master.mute.load(); },
               "a second click on M left the master muted");
    pushClick (host, ctx, *steps, "master.mono", [&master] { return master.monoSum.load(); },
               "a click on STEREO did not fold the master to mono");
    pushClick (host, ctx, *steps, "master.mono", [&master] { return ! master.monoSum.load(); },
               "a click on MONO did not put the master back in stereo");

    pushDrag (host, ctx, *steps, "master.eq.lfBoost", 0.5f, "master", 0.0f);
    steps->push_back ({ 0, [] {}, [&master] { return master.eqLfBoost.load() > 1.0f && master.eqEnabled.load(); },
                        "a drag up on LF BOOST did not raise it and engage the EQ" });
    pushTyped (host, ctx, *steps, "master.eq.hfBoostFreq.value", "10k");
    steps->push_back ({ 0, [] {}, [&master] { return closeTo (master.eqHfBoostFreq.load(), 10000.0f, 0.5f); },
                        "typing 10k into + FREQ did not set 10 kHz" });
    pushMenuPick (host, ctx, *steps, "master.eq.editor", true, "Reset EQ", "Reset EQ");
    steps->push_back ({ 0, [] {}, [&host, &master]
    {
        return host.modalStackEmpty() && closeTo (master.eqLfBoost.load(), 0.0f, 1.0e-3f)
            && closeTo (master.eqHfBoostFreq.load(), 8000.0f, 0.5f) && master.eqEnabled.load();
    }, "Reset EQ did not put the Tube EQ flat and leave it engaged" });
    pushClick (host, ctx, *steps, "master.eq.enabled", [&master] { return ! master.eqEnabled.load(); },
               "the EQ lamp did not bypass the Tube EQ");

    pushClick (host, ctx, *steps, "master.automation", masterShown (host, "master.automation.Read"),
               "the master automation dropdown did not open");
    pushClick (host, ctx, *steps, "master.automation.Read",
               [&master] { return master.automationMode.load() == static_cast<int> (AutomationMode::Read); },
               "picking Read did not put the master in READ");
    steps->push_back ({ 0, [] {}, [&host, &master]
    { return host.modalStackEmpty() && master.automationMode.load() == (int) AutomationMode::Read; },
                        "picking Read did not put the master in READ" });
    pushDrag (host, ctx, *steps, "master.fader", 0.5f, "master.fader", 0.0f);
    steps->push_back ({ 300, [&ctx, &master]
    { ctx.expect (closeTo (master.faderDb.load(), -6.0f), "a drag on the master fader in READ moved it"); } });
    pushClick (host, ctx, *steps, "master.mute", [&master] { return master.mute.load(); },
               "a click on M in READ did not mute the master");
    pushClick (host, ctx, *steps, "master.automation", masterShown (host, "master.automation.Off"),
               "the master automation dropdown did not open");
    pushClick (host, ctx, *steps, "master.automation.Off",
               [&master] { return master.automationMode.load() == static_cast<int> (AutomationMode::Off); },
               "picking Off did not take the master out of READ");
    steps->push_back ({ 0, [] {}, [&host, &master]
    { return host.modalStackEmpty() && master.automationMode.load() == (int) AutomationMode::Off; },
                        "picking Off did not take the master out of READ" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// The TAPE pill's lamp; the controls open from the start, the "-" folding them
// away under SWISS | AMERICAN, the deck picked while they are folded and the "+"
// opening them again; INPUT turned, AUTO BIAS off and BIAS typed, the gain link,
// the speed from its list, then the pill's label opening Tape Machine 2's editor
// and Escape closing it.
std::optional<ScenarioResult> runNativeConsoleMasterTape (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI || ! DUSKSTUDIO_HAS_DUSK_DSP
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI and Tape Machine 2");
   #else
    if (! host.canEmbedPluginEditors())
        return ScenarioResult::skip ("requires a window that embeds editors");
    if (auto early = beginMasterCase (host, ctx)) return early;
    auto& master = ctx.session().master();
    auto& tape = master.tape;
    const EditorRef editor { EditorKind::masterTape, 0 };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, masterShown (host, "master.tape.input"),
                        "the console never showed the TAPE module with its controls open", {}, kBoundMs });
    pushClick (host, ctx, *steps, "master.tape.enabled", [&master] { return master.tapeEnabled.load(); },
               "the TAPE lamp did not engage the tape");
    pushClick (host, ctx, *steps, "master.tape.enabled", [&master] { return ! master.tapeEnabled.load(); },
               "a second click on the TAPE lamp left the tape in");
    pushClick (host, ctx, *steps, "master.tape.expand",
               [&host] { return ! shows (host, "master.tape.input") && shows (host, "master.tape.american"); },
               "the - did not fold the tape controls away under SWISS | AMERICAN");

    pushClick (host, ctx, *steps, "master.tape.american",
               [&master, &tape] { return tape.machine.load() == 1 && master.tapeEnabled.load(); },
               "AMERICAN did not pick the American deck and engage the tape with the controls folded");
    pushClick (host, ctx, *steps, "master.tape.expand", [&host] { return shows (host, "master.tape.input"); },
               "the + did not open the tape controls again");
    pushDrag (host, ctx, *steps, "master.tape.input", 0.5f, "master.tape.american", 0.5f);
    steps->push_back ({ 0, [] {}, [&tape] { return tape.inputGainDb.load() > 1.0f; },
                        "a drag up on INPUT did not raise the tape's input" });
    pushClick (host, ctx, *steps, "master.tape.autoBias", [&tape] { return ! tape.autoCal.load(); },
               "AUTO BIAS did not let go of the bias");
    pushTyped (host, ctx, *steps, "master.tape.bias.value", "+10");
    steps->push_back ({ 0, [] {}, [&tape] { return closeTo (tape.bias.load(), 60.0f, 0.05f); },
                        "typing +10 into BIAS did not set it 10 above its default" });
    pushClick (host, ctx, *steps, "master.tape.link", [&tape] { return ! tape.autoComp.load(); },
               "the lock did not unlink the tape's gains");
    pushMenuPick (host, ctx, *steps, "master.tape.speed", false, "3.75", "30");
    steps->push_back ({ 0, [] {}, [&host, &tape] { return host.modalStackEmpty() && tape.speed.load() == 2; },
                        "picking 30 did not run the tape at 30 IPS" });

    pushClick (host, ctx, *steps, "master.tape.editor", [&host, editor] { return host.consoleEditorOpen (editor); },
               "the TAPE label did not open Tape Machine 2's editor");
    steps->push_back ({ 300, [&host, &ctx]
    {
        ctx.expect (host.panelShown ("console") == 1, "the console stepped aside for the tape editor");
        ctx.expect (host.pressPeerKey ("escape"), "the window did not handle Escape");
    } });
    steps->push_back ({ 0, [] {}, [&host, editor] { return ! host.consoleEditorOpen (editor) && consoleUp (host); },
                        "Escape did not close Tape Machine 2's editor" });
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.consoleCover() < 1.0e-3f, "the console kept its dim after the tape editor closed"); } });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// The master fader dragged, READ picked from the automation menu, and the American
// deck picked in the TAPE header, all with the window system's own pointer. Runs
// only with a driver sending the input, which DUSKSTUDIO_REAL_INPUT_DRIVER names.
std::optional<ScenarioResult> runNativeConsoleMasterRealInput (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI || ! DUSKSTUDIO_HAS_DUSK_DSP
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI and Tape Machine 2");
   #else
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    if (auto early = beginMasterCase (host, ctx)) return early;
    auto& master = ctx.session().master();
    auto& tape = master.tape;

    const auto at = [&host] (std::string name) { return [&host, name] { return host.consoleControlPoint (name); }; };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, masterShown (host, "master.tape.american"), "the console never showed the master",
                        {}, kBoundMs });
    // Under native Wayland the shell window never sees the pointer over the console's
    // child, so the driver lines up on the transport row.
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);
    pushRealInput (ctx, *steps, "down", at ("master.fader"), "the master fader",
                   [&master] { return master.faderTouched.load(); }, kBoundMs);
    pushRealInput (ctx, *steps, "up", at ("master.eq.lfBoost"), "up past the top of the fader's travel",
                   [&master] { return ! master.faderTouched.load() && closeTo (master.faderDb.load(), 12.0f); },
                   kBoundMs);
    pushRealInput (ctx, *steps, "click", at ("master.automation"), "open the master's automation dropdown",
                   [&host] { return host.modalStackEmpty() && shows (host, "master.automation.Touch"); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", at ("master.automation.Read"), "put the master in READ",
                   [&host, &master]
    { return host.modalStackEmpty() && master.automationMode.load() == (int) AutomationMode::Read; }, kBoundMs);
    pushRealInput (ctx, *steps, "click", at ("master.tape.american"), "pick the American deck",
                   [&master, &tape] { return tape.machine.load() == 1 && master.tapeEnabled.load(); }, kBoundMs);
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar nativeConsoleMaster { Scenario {
    "gui.native_console_master", { "gui", "console", "master" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleMaster (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleMasterTape { Scenario {
    "gui.native_console_master_tape", { "gui", "console", "master", "tape" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleMasterTape (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleMasterRealInput { Scenario {
    "gui.native_console_master_real_input", { "gui", "console", "master" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleMasterRealInput (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
