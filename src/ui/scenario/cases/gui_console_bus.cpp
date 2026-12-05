#include "../GuiScenarioSupport.h"
#include "../../console/ConsoleMenus.h"
#include "../../console/ShellServices.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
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

constexpr int kBus = 1;
constexpr int kBoundMs = 30000;
constexpr float kEditorDim = 0.82f;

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

std::string control (const char* name)
{
    return "bus." + std::to_string (kBus) + "." + name;
}

std::uint32_t presetColour (const char* name)
{
    int count = 0;
    const auto* colours = console::menus::trackColours (count);
    for (int i = 0; i < count; ++i)
        if (std::strcmp (colours[i].name, name) == 0) return colours[i].argb;
    return 0;
}

// Bus 2 flat, centred, at unity, unmuted and unsoloed with automation off, in the
// mixing stage at full screen; the cleanup puts all of it back.
std::optional<ScenarioResult> beginBusCase (GuiHost& host, ScenarioContext& ctx)
{
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");
    auto& session = ctx.session();
    auto& bus = session.bus (kBus);
    auto& strip = bus.strip;
    for (auto* value : { &strip.faderDb, &strip.pan, &strip.eqLfGainDb, &strip.eqMidGainDb, &strip.eqHfGainDb,
                         &strip.hpfFreq })
        ctx.keep (*value);
    for (auto* flag : { &strip.mute, &strip.eqEnabled, &strip.hpfEnabled })
        ctx.keep (*flag);
    ctx.keep (strip.automationMode);
    ctx.cleanup ([&session, &engine = ctx.engine(), soloed = strip.solo.load(), colour = bus.colour]
    {
        session.setBusSoloed (kBus, soloed);
        session.bus (kBus).colour = colour;
        engine.getUndoManager().clearUndoHistory();
    });
    strip.faderDb.store (0.0f);
    strip.pan.store (0.0f);
    strip.mute.store (false);
    session.setBusSoloed (kBus, false);
    strip.automationMode.store ((int) AutomationMode::Off);
    strip.eqEnabled.store (false);
    strip.hpfEnabled.store (false);
    strip.hpfFreq.store (BusParams::kHpfOffHz);
    for (auto* gain : { &strip.eqLfGainDb, &strip.eqMidGainDb, &strip.eqHfGainDb })
        gain->store (0.0f);

    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");
    ctx.cleanup ([&host, size, tapeTrack = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip()]
    {
        drainModals (host);
        if (host.consoleEditorOpen ({ EditorKind::busEq, kBus })) host.toggleConsoleEditor ({ EditorKind::busEq, kBus });
        host.restoreTrackFocus (tapeTrack, focused);
        if (host.fullScreen()) host.pressKey ("F11");
        host.resizeMainWindow (size[0], size[1]);
    });
    keepStage (host, ctx);
    host.switchToStage (GuiHost::Stage::Mixing);
    if (! host.fullScreen()) host.pressKey ("F11");
    return std::nullopt;
}

std::function<bool()> busShown (GuiHost& host, const std::string& what)
{
    return [&host, what] { return host.fullScreen() && consoleUp (host) && ! host.consoleControlPoint (what).empty(); };
}

// A press at `from` down a control and a drag to `to` down another, released there.
void pushDrag (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& panel,
               const std::string& from, float fromAt, const std::string& to, float toAt)
{
    steps.push_back ({ 100, [&host, &ctx, panel, from, fromAt]
    { ctx.expect (host.panelPointer (panel, from, fromAt, true), "the " + panel + " has no " + from); } });
    steps.push_back ({ 100, [&host, &ctx, panel, to, toAt]
    { ctx.expect (host.panelPointer (panel, to, toAt, true), "the " + panel + " has no " + to); } });
    steps.push_back ({ 100, [&host, &ctx, panel, to, toAt]
    { ctx.expect (host.panelPointer (panel, to, toAt, false), "the drag on the " + panel + " did not let go"); } });
}

// A click on a console or panel control, then a wait for what it should do.
void pushClick (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& panel,
                const std::string& target, std::function<bool()> done, const std::string& timeout)
{
    steps.push_back ({ 100, [&host, &ctx, panel, target]
    { ctx.expect (host.panelClick (panel, target), "the " + panel + " has no " + target); } });
    steps.push_back ({ 0, [] {}, std::move (done), timeout });
}

// A right-click that opens a native menu showing `shows`, then a pick from it.
void pushMenuPick (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& target,
                   const std::string& shows, const std::string& item)
{
    steps.push_back ({ 100, [&host, &ctx, target]
    { ctx.expect (host.panelRightClick ("console", target), "the console has no " + target); } });
    steps.push_back ({ 0, [&host, &ctx, item]
    {
        ctx.expect (host.contextMenuNative(), "the menu was not drawn natively");
        ctx.expect (host.clickContextMenuItem (item), "the menu has no " + item);
    }, [&host, shows] { return menuHas (host, shows); }, "a right-click on " + target + " opened no menu with " + shows });
}

// A typed value into a readout: a click on it, the text, then Return.
void pushTyped (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& readout,
                const std::string& text)
{
    steps.push_back ({ 100, [&host, &ctx, readout]
    { ctx.expect (host.panelClick ("console", readout), "the console has no " + readout); } });
    steps.push_back ({ 100, [&host, &ctx, text]
    {
        ctx.expect (host.panelType ("console", text), "the console took no typing");
        ctx.expect (host.panelInput ("console", "return"), "the console took no Return");
    } });
}

// The bus strip's fader, pan, M and S, an EQ band turned and typed, the highpass
// set and typed back to OFF, the automation mode from its menu with READ locking
// the switches, and a colour from the name's menu.
std::optional<ScenarioResult> runNativeConsoleBus (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! console::nativeConsoleRequested())
        return ScenarioResult::skip ("runs with DUSKSTUDIO_NATIVE_CONSOLE=1");
    if (auto early = beginBusCase (host, ctx)) return early;
    auto& session = ctx.session();
    auto& strip = session.bus (kBus).strip;

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, busShown (host, control ("eq.lf")), "the console never showed bus 2's tone EQ",
                        {}, kBoundMs });

    pushDrag (host, ctx, *steps, "console", control ("fader"), 0.5f, control ("fader"), 0.0f);
    steps->push_back ({ 0, [] {}, [&strip] { return ! strip.faderTouched.load() && closeTo (strip.faderDb.load(), 12.0f); },
                        "a drag to the top of the bus fader did not set +12 dB inside one touch" });
    pushTyped (host, ctx, *steps, control ("fader.value"), "-6");
    steps->push_back ({ 0, [] {}, [&strip] { return closeTo (strip.faderDb.load(), -6.0f); },
                        "typing -6 into the bus fader's readout did not set -6 dB" });

    pushDrag (host, ctx, *steps, "console", control ("pan"), 0.5f, control ("name"), 0.5f);
    steps->push_back ({ 0, [] {}, [&strip] { return ! strip.panTouched.load() && strip.pan.load() > 0.9f; },
                        "a drag up on the bus pan did not turn it hard right" });

    pushClick (host, ctx, *steps, "console", control ("mute"), [&strip] { return strip.mute.load(); },
               "a click on M did not mute the bus");
    pushClick (host, ctx, *steps, "console", control ("solo"),
               [&strip, &session] { return strip.solo.load() && session.anyBusSoloed(); }, "a click on S did not solo the bus");
    pushClick (host, ctx, *steps, "console", control ("solo"),
               [&strip, &session] { return ! strip.solo.load() && ! session.anyBusSoloed(); },
               "a second click on S left the bus soloed");

    pushDrag (host, ctx, *steps, "console", control ("eq.lf"), 0.5f, control ("name"), 0.5f);
    steps->push_back ({ 0, [] {}, [&strip] { return closeTo (strip.eqLfGainDb.load(), 9.0f) && strip.eqEnabled.load(); },
                        "a drag up on the low shelf did not set +9 dB and engage the EQ" });
    pushTyped (host, ctx, *steps, control ("eq.lf.value"), "-3");
    steps->push_back ({ 0, [] {}, [&strip] { return closeTo (strip.eqLfGainDb.load(), -3.0f); },
                        "typing -3 into the low shelf did not set -3 dB" });

    pushTyped (host, ctx, *steps, control ("eq.hpf.value"), "120");
    steps->push_back ({ 0, [] {}, [&strip] { return strip.hpfEnabled.load() && closeTo (strip.hpfFreq.load(), 120.0f, 0.6f); },
                        "typing 120 into the highpass did not set it to 120 Hz" });
    pushTyped (host, ctx, *steps, control ("eq.hpf.value"), "off");
    steps->push_back ({ 0, [] {}, [&strip] { return ! strip.hpfEnabled.load(); }, "typing OFF did not turn the highpass off" });

    pushClick (host, ctx, *steps, "console", control ("eq.enabled"), [&strip] { return ! strip.eqEnabled.load(); },
               "the EQ lamp did not bypass the bus EQ");

    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.panelClick ("console", control ("automation")), "the bus has no automation mode"); } });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.contextMenuNative(), "the automation menu was not drawn natively");
        ctx.expect (host.clickContextMenuItem ("Read"), "the automation menu has no Read");
    }, [&host] { return menuHas (host, "Touch"); }, "a click on the automation mode opened no menu" });
    steps->push_back ({ 0, [] {}, [&host, &strip]
    { return host.modalStackEmpty() && strip.automationMode.load() == (int) AutomationMode::Read; },
                        "picking Read did not put the bus in READ" });
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.panelClick ("console", control ("mute")), "no bus mute"); } });
    steps->push_back ({ 300, [&ctx, &strip] { ctx.expect (strip.mute.load(), "a click on M in READ changed the mute"); } });
    pushMenuPick (host, ctx, *steps, control ("automation"), "Off", "Off");
    steps->push_back ({ 0, [] {}, [&host, &strip]
    { return host.modalStackEmpty() && strip.automationMode.load() == (int) AutomationMode::Off; },
                        "picking Off did not take the bus out of READ" });

    const auto cyan = presetColour ("Cyan");
    pushMenuPick (host, ctx, *steps, control ("name"), "Bus colour", "Cyan");
    steps->push_back ({ 0, [] {}, [&host, &session, cyan]
    { return host.modalStackEmpty() && session.bus (kBus).colour == cyan; }, "picking Cyan did not colour the bus" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// The EQ header's label opens the bus EQ panel over the console, which stays up
// and dims under it; the panel's knob and switch change the bus, and Escape closes it.
std::optional<ScenarioResult> runNativeConsoleBusEq (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! console::nativeConsoleRequested())
        return ScenarioResult::skip ("runs with DUSKSTUDIO_NATIVE_CONSOLE=1");
    if (auto early = beginBusCase (host, ctx)) return early;
    auto& strip = ctx.session().bus (kBus).strip;
    const EditorRef panel { EditorKind::busEq, kBus };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, busShown (host, control ("eq.editor")), "the console never showed bus 2's EQ header",
                        {}, kBoundMs });
    pushClick (host, ctx, *steps, "console", control ("eq.editor"), [&host, panel]
    {
        return host.consoleEditorOpen (panel) && host.panelShown ("bus-eq") == 1
            && host.panelFrames ("bus-eq").value_or (0) > 0;
    }, "the EQ header's label did not open the bus EQ panel");
    steps->push_back ({ 100, [&host, &ctx]
    {
        ctx.expect (host.panelShown ("console") == 1, "the console stepped aside for the bus EQ panel");
        ctx.expect (host.consoleCover() >= kEditorDim - 1.0e-3f, "the console did not dim under the bus EQ panel");
    } });

    pushDrag (host, ctx, *steps, "bus-eq", "mid", 0.5f, "mid", 0.0f);
    steps->push_back ({ 0, [] {}, [&strip] { return strip.eqMidGainDb.load() > 1.0f && strip.eqEnabled.load(); },
                        "a drag up on the panel's MID knob did not raise it and engage the EQ" });
    pushClick (host, ctx, *steps, "bus-eq", "enable", [&strip] { return ! strip.eqEnabled.load(); },
               "the panel's EQ switch did not bypass the bus EQ");
    steps->push_back ({ 100, [&host, &ctx] { ctx.expect (host.panelInput ("bus-eq", "escape"), "the panel took no Escape"); } });
    steps->push_back ({ 0, [] {}, [&host, panel] { return ! host.consoleEditorOpen (panel) && host.panelShown ("bus-eq") < 0; },
                        "Escape did not close the bus EQ panel" });
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.consoleCover() < 1.0e-3f, "the console kept its dim after the panel closed"); } });

    // A press on the dimmed console closes the panel and nothing else, even when the
    // button comes up on the insert slot after the dim has gone.
    pushClick (host, ctx, *steps, "console", control ("eq.editor"), [&host, panel]
    { return host.consoleEditorOpen (panel) && host.panelFrames ("bus-eq").value_or (0) > 0; },
               "the EQ header's label did not open the bus EQ panel again");
    steps->push_back ({ 100, [&host, &ctx]
    { ctx.expect (host.panelPointer ("console", "track.0.insert", 0.5f, true), "the console has no track.0.insert"); } });
    steps->push_back ({ 0, [] {}, [&host, panel]
    { return ! host.consoleEditorOpen (panel) && host.consoleCover() < 1.0e-3f; },
                        "a press on the dimmed console did not close the bus EQ panel" });
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (host.panelPointer ("console", "track.0.insert", 0.5f, false), "the press on the console did not let go"); } });
    steps->push_back ({ 500, [&host, &ctx]
    { ctx.expect (host.modalStackEmpty(), "the press that closed the panel also pressed the insert slot under it"); } });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// With the timeline up the bus strips go compact: the EQ is a pill whose lamp and
// label still work, and the knobs are gone.
std::optional<ScenarioResult> runNativeConsoleBusCompact (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! console::nativeConsoleRequested())
        return ScenarioResult::skip ("runs with DUSKSTUDIO_NATIVE_CONSOLE=1");
    if (auto early = beginBusCase (host, ctx)) return early;
    auto& strip = ctx.session().bus (kBus).strip;
    const EditorRef panel { EditorKind::busEq, kBus };
    const auto timeline = std::make_shared<std::optional<bool>>();
    ctx.cleanup ([&host, timeline]
    {
        if (*timeline) host.setTimelineShown (**timeline);
    });

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, busShown (host, control ("eq.lf")), "the console never showed bus 2's tone EQ",
                        {}, kBoundMs });
    steps->push_back ({ 100, [&host, timeline] { *timeline = host.setTimelineShown (true); } });
    steps->push_back ({ 0, [] {}, [&host]
    {
        return host.consoleControlPoint (control ("eq.lf")).empty()
            && ! host.consoleControlPoint (control ("eq.enabled")).empty();
    }, "the timeline did not make the bus strip compact" });
    steps->push_back ({ 100, [&host, &ctx]
    {
        ctx.expect (! host.consoleControlPoint (control ("fader")).empty(), "the compact bus strip lost its fader");
        ctx.expect (! host.consoleControlPoint (control ("comp")).empty(), "the compact bus strip lost its COMP slot");
    } });
    pushClick (host, ctx, *steps, "console", control ("eq.enabled"), [&strip] { return strip.eqEnabled.load(); },
               "the compact EQ lamp did not engage the EQ");
    pushClick (host, ctx, *steps, "console", control ("eq.editor"),
               [&host, panel] { return host.consoleEditorOpen (panel) && host.panelShown ("bus-eq") == 1; },
               "the compact EQ pill's label did not open the bus EQ panel");
    steps->push_back ({ 100, [&host, &ctx] { ctx.expect (host.panelInput ("bus-eq", "escape"), "the panel took no Escape"); } });
    steps->push_back ({ 0, [] {}, [&host, panel] { return ! host.consoleEditorOpen (panel) && host.panelShown ("bus-eq") < 0; },
                        "Escape did not close the bus EQ panel" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// The bus fader dragged, a colour picked from the name's menu and the bus EQ panel
// opened and turned, all with the window system's own pointer. Runs only with a
// driver sending the input, which DUSKSTUDIO_REAL_INPUT_DRIVER names.
std::optional<ScenarioResult> runNativeConsoleBusRealInput (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! console::nativeConsoleRequested())
        return ScenarioResult::skip ("runs with DUSKSTUDIO_NATIVE_CONSOLE=1");
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    if (auto early = beginBusCase (host, ctx)) return early;
    auto& session = ctx.session();
    auto& strip = session.bus (kBus).strip;
    const EditorRef panel { EditorKind::busEq, kBus };
    const auto cyan = presetColour ("Cyan");

    const auto at = [&host] (std::string name) { return [&host, name] { return host.consoleControlPoint (name); }; };
    const auto onPanel = [&host] (std::string name) { return [&host, name] { return host.consolePanelControlPoint (name); }; };
    const auto row = [&host] (std::string text) { return [&host, text] { return host.contextMenuItemPoint (text); }; };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, busShown (host, control ("eq.lf")), "the console never showed bus 2's tone EQ",
                        {}, kBoundMs });
    // Under native Wayland the shell window never sees the pointer over the console's
    // child, so the driver lines up on the transport row.
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);
    pushRealInput (ctx, *steps, "down", at (control ("fader")), "bus 2's fader",
                   [&strip] { return strip.faderTouched.load(); }, kBoundMs);
    pushRealInput (ctx, *steps, "up", at (control ("eq.mid")), "up past the top of the fader's travel",
                   [&strip] { return ! strip.faderTouched.load() && closeTo (strip.faderDb.load(), 12.0f); }, kBoundMs);
    pushRealInput (ctx, *steps, "rclick", at (control ("name")), "open the bus name's menu",
                   [&host] { return host.contextMenuNative() && menuHas (host, "Bus colour"); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", row ("Cyan"), "colour the bus cyan",
                   [&host, &session, cyan] { return host.modalStackEmpty() && session.bus (kBus).colour == cyan; },
                   kBoundMs);
    pushRealInput (ctx, *steps, "click", at (control ("eq.editor")), "open the bus EQ panel",
                   [&host, panel]
    {
        return host.consoleEditorOpen (panel) && host.panelFrames ("bus-eq").value_or (0) > 0
            && ! host.consolePanelControlPoint ("hf").empty();
    }, kBoundMs);
    pushRealInput (ctx, *steps, "down", onPanel ("hf"), "the panel's HF knob", [] { return true; }, kBoundMs);
    pushRealInput (ctx, *steps, "up", onPanel ("enable"), "up from the HF knob to the EQ switch",
                   [&strip] { return strip.eqHfGainDb.load() > 3.0f && strip.eqEnabled.load(); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", at ("track.0.insert"), "a press on the dim beside the panel",
                   [&host, panel] { return ! host.consoleEditorOpen (panel) && host.panelShown ("bus-eq") < 0; },
                   kBoundMs);
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

// A name opened for typing by something other than a press on it, the strip
// menu's Rename track... and a screen reader's press on a bus name, then real keys:
// Escape keeps the name and Return commits what was typed. Runs only with a driver
// sending the input, which DUSKSTUDIO_REAL_INPUT_DRIVER names.
std::optional<ScenarioResult> runNativeConsoleRenameKeysRealInput (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (! console::nativeConsoleRequested())
        return ScenarioResult::skip ("runs with DUSKSTUDIO_NATIVE_CONSOLE=1");
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    if (auto early = beginBusCase (host, ctx)) return early;
    auto& session = ctx.session();
    ctx.cleanup ([&session, track = session.track (0).name, bus = session.bus (kBus).name]
    {
        session.track (0).name = track;
        session.bus (kBus).name = bus;
    });
    session.track (0).name = "Kick";
    session.bus (kBus).name = "Drums";
    // Drawn as outside a run, so a field that waits for a frame to take the keyboard
    // waits here too.
    ctx.cleanup ([&host] { host.panelFramesOnDemand (false, true); });
    host.panelFramesOnDemand (true, true);

    const auto at = [&host] (std::string name) { return [&host, name] { return host.consoleControlPoint (name); }; };
    const auto row = [&host] (std::string text) { return [&host, text] { return host.contextMenuItemPoint (text); }; };
    const auto typing = [&host] { return host.consoleCapturesKeyboard(); };
    const auto named = [&host] (std::function<const std::string&()> name, std::string expected)
    {
        return [&host, name, expected] { return ! host.consoleCapturesKeyboard() && name() == expected; };
    };
    const auto trackName = [&session]() -> const std::string& { return session.track (0).name; };
    const auto busName = [&session]() -> const std::string& { return session.bus (kBus).name; };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, busShown (host, "track.0.name"), "the console never showed track 1's name", {},
                        kBoundMs });
    pushRealPointerAlignment (host, ctx, *steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);

    const auto fromMenu = [&]
    {
        pushRealInput (ctx, *steps, "rclick", at ("track.0.name"), "open track 1's strip menu",
                       [&host] { return host.contextMenuNative() && menuHas (host, "Rename track..."); }, kBoundMs);
        pushRealInput (ctx, *steps, "click", row ("Rename track..."), "pick Rename track...", typing, kBoundMs);
    };
    fromMenu();
    pushRealInput (ctx, *steps, "type", {}, "snare", typing, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "Escape", named (trackName, "Kick"), kBoundMs);
    fromMenu();
    pushRealInput (ctx, *steps, "type", {}, "snare", typing, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "Return", named (trackName, "snare"), kBoundMs);

    const auto readerRename = [&]
    {
        steps->push_back ({ 300, [&host, &ctx]
        {
            ctx.expect (host.consoleAccessibleAction (control ("name"), "press"),
                        "the console refused a screen reader's press on bus 2's name");
        } });
        steps->push_back ({ 0, [] {}, typing, "a screen reader's press did not open bus 2's name", {}, kBoundMs });
    };
    readerRename();
    pushRealInput (ctx, *steps, "type", {}, "room", typing, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "Escape", named (busName, "Drums"), kBoundMs);
    readerRename();
    pushRealInput (ctx, *steps, "type", {}, "room", typing, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "Return", named (busName, "room"), kBoundMs);
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar nativeConsoleBus { Scenario {
    "gui.native_console_bus", { "gui", "console", "bus" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleBus (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleBusEq { Scenario {
    "gui.native_console_bus_eq", { "gui", "console", "bus" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleBusEq (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleBusCompact { Scenario {
    "gui.native_console_bus_compact", { "gui", "console", "bus" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleBusCompact (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleBusRealInput { Scenario {
    "gui.native_console_bus_real_input", { "gui", "console", "bus" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleBusRealInput (host, ctx); }
} };

const ScenarioRegistrar nativeConsoleRenameKeysRealInput { Scenario {
    "gui.native_console_rename_keys_real_input", { "gui", "console", "bus" }, Needs::Engine | Needs::Gui,
    {}, {}, 120000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runNativeConsoleRenameKeysRealInput (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
