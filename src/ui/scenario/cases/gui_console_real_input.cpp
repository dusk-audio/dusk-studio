#include "../GuiScenarioSupport.h"
#include "../../console/ConsoleMenus.h"
#include "../../../engine/CompModeMap.h"
#include "../../../session/MidiBindings.h"
#include "../../../session/TakeComp.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// The native console worked with the window system's own pointer and keyboard. Every
// press, drag, wheel turn and key in these cases is a [real-input] request the
// regress driver answers (RemoteDesktop under GNOME, XTest on a bare X server);
// what a case does itself is the setup, the reads and the restore, plus the alert
// raised in gui.console_real_input_record, which nothing on the console can raise.
// Each runs only with a driver, which DUSKSTUDIO_REAL_INPUT_DRIVER names.
namespace duskstudio::scenario::gui
{
namespace
{
using console::EditorKind;
using console::EditorRef;
using EqMode = ChannelStripParams::EqMode;

constexpr int kBoundMs = 30000;
constexpr int kDragPixels = 40;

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

std::uint32_t presetColour (const char* name)
{
    int count = 0;
    const auto* colours = console::menus::trackColours (count);
    for (int i = 0; i < count; ++i)
        if (std::strcmp (colours[i].name, name) == 0) return colours[i].argb;
    return 0;
}

std::optional<ScenarioResult> realInputPreconditions (GuiHost& host)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    return ScenarioResult::skip ("requires the native UI");
   #else
    if (std::getenv ("DUSKSTUDIO_REAL_INPUT_DRIVER") == nullptr)
        return ScenarioResult::skip ("requires a driver sending real pointer input");
    if (std::abs (host.uiScale() - 1.0) > 1.0e-6) return ScenarioResult::skip ("the driver clicks at a UI scale of 1");
    if (! host.modalStackEmpty() || host.startupDialogOpen())
        return ScenarioResult::skip ("requires a window with no modal");
    return std::nullopt;
   #endif
}

// Track 1 flat, at unity, centred, unmuted and unsoloed, unassigned and with
// automation off, in E-Type with the EQ and both filters off and both shelves; the
// cleanup puts all of it back, with the window, the stage and the focus.
void keepTrackOne (GuiHost& host, ScenarioContext& ctx)
{
    auto& session = ctx.session();
    auto& track = session.track (0);
    auto& strip = track.strip;
    for (auto* flag : { &strip.eqEnabled, &strip.eqLfBell, &strip.eqHfBell, &strip.eqDigitalMode, &strip.eqBlackMode,
                        &strip.hpfEnabled, &strip.lpfEnabled, &strip.mute, &strip.phaseInvert })
        ctx.keep (*flag);
    for (auto* value : { &strip.faderDb, &strip.pan, &strip.hpfFreq, &strip.lpfFreq, &strip.lfGainDb, &strip.lfFreq,
                         &strip.lmGainDb, &strip.lmFreq, &strip.lmQ, &strip.hmGainDb, &strip.hmFreq, &strip.hmQ,
                         &strip.hfGainDb, &strip.hfFreq })
        ctx.keep (*value);
    for (auto& value : strip.digitalEq.values)
        ctx.keep (value);
    for (auto& assign : strip.busAssign)
        ctx.keep (assign);
    ctx.keep (strip.faderGroupId);
    ctx.keep (track.automationMode);
    ctx.keep (track.inputMonitor);
    ctx.keep (track.recordArmed);
    ctx.keep (track.printEffects);
    ctx.cleanup ([&host, &session, &engine = ctx.engine(), soloed = strip.solo.load(), colour = track.colour,
                  tapeTrack = host.tapeSelectedTrack(), focused = host.consoleFocusedStrip()]
    {
        drainModals (host);
        if (host.consoleCapturesKeyboard()) host.panelInput ("console", "escape");
        if (host.consoleEditorOpen ({ EditorKind::channelEq, 0 })) host.toggleConsoleEditor ({ EditorKind::channelEq, 0 });
        session.setTrackSoloed (0, soloed);
        session.track (0).colour = colour;
        engine.getUndoManager().clearUndoHistory();
        host.restoreTrackFocus (tapeTrack, focused);
    });

    strip.faderDb.store (0.0f);
    strip.pan.store (0.0f);
    strip.mute.store (false);
    session.setTrackSoloed (0, false);
    track.automationMode.store ((int) AutomationMode::Off);
    for (auto& assign : strip.busAssign)
        assign.store (false);
    strip.setEqMode (EqMode::EType);
    strip.eqEnabled.store (false);
    strip.hpfEnabled.store (false);
    strip.lpfEnabled.store (false);
    strip.eqLfBell.store (false);
    strip.eqHfBell.store (false);
    strip.hfGainDb.store (0.0f);
}

// Mixing at full screen, where the strip shows its whole EQ.
std::optional<ScenarioResult> beginMixingCase (GuiHost& host, ScenarioContext& ctx)
{
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");
    ctx.cleanup ([&host, size]
    {
        if (host.fullScreen()) host.pressKey ("F11");
        host.resizeMainWindow (size[0], size[1]);
    });
    keepStage (host, ctx);
    keepTrackOne (host, ctx);
    host.switchToStage (GuiHost::Stage::Mixing);
    if (! host.fullScreen()) host.pressKey ("F11");
    return std::nullopt;
}

std::function<std::vector<int>()> at (GuiHost& host, std::string control)
{
    return [&host, control] { return host.consoleControlPoint (control); };
}

std::function<std::vector<int>()> above (GuiHost& host, std::string control, int pixels)
{
    return [&host, control, pixels]
    {
        auto point = host.consoleControlPoint (control);
        if (point.size() >= 2) point[1] -= pixels;
        return point;
    };
}

std::function<std::vector<int>()> row (GuiHost& host, std::string text)
{
    return [&host, text] { return host.contextMenuItemPoint (text); };
}

void alignOnTransport (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps)
{
    // Under native Wayland the shell window never sees the pointer over the console's
    // child, so the driver lines up on the transport row.
    pushRealPointerAlignment (host, ctx, steps, [&host]
    {
        const auto bounds = host.mainWindowBounds();
        return bounds.size() >= 4 ? std::vector<int> { bounds[2] - 200, 60 } : std::vector<int> {};
    }, kBoundMs);
}

// The EQ's switches, its HF gain knob dragged, dragged fine with Shift, reset by a
// double-click and by an Alt-click and turned by the wheel, the fader dragged to the
// top of its travel, its readout typed into twice, -INF the second time, then M, S
// and two bus assigns.
std::optional<ScenarioResult> runConsoleRealInputStrip (GuiHost& host, ScenarioContext& ctx)
{
    if (auto early = realInputPreconditions (host)) return early;
    if (auto early = beginMixingCase (host, ctx)) return early;
    auto& session = ctx.session();
    auto& strip = session.track (0).strip;
    const auto hf = [&strip] { return strip.hfGainDb.load(); };
    const auto hpfFreq = strip.hpfFreq.load();
    auto coarse = std::make_shared<float> (0.0f);
    const auto typing = [&host] { return host.consoleCapturesKeyboard(); };
    auto& threshold = strip.comp.atom (CompParamId::VcaThreshold);
    ctx.keep (threshold);
    ctx.keep (strip.compMode);
    ctx.keep (strip.compModePicked);
    ctx.keep (strip.compEnabled);
    threshold.store (-27.0f);
    strip.compMode.store (comp::kVcaMode);
    strip.compModePicked.store (true);
    strip.compEnabled.store (false);
    auto pressedThreshold = std::make_shared<float> (0.0f);

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, [&host]
    {
        return host.fullScreen() && consoleUp (host) && ! host.consoleControlPoint ("track.0.eq.hf.gain").empty()
            && ! host.consoleControlPoint ("track.0.eq.hpf.enabled").empty();
    }, "the console never showed track 1's whole EQ at full screen", {}, kBoundMs });
    alignOnTransport (host, ctx, *steps);

    pushRealInput (ctx, *steps, "click", at (host, "track.0.eq.gType"), "track 1's G-Type button",
                   [&strip] { return strip.eqMode() == EqMode::GType; }, kBoundMs);
    steps->push_back ({ 300, [&ctx, &strip]
    { ctx.expect (! strip.eqEnabled.load(), "picking G-Type engaged the bypassed EQ"); } });
    pushRealInput (ctx, *steps, "click", at (host, "track.0.eq.hpf.enabled"), "track 1's HP switch", [&strip]
    { return strip.hpfEnabled.load() && strip.eqEnabled.load(); }, kBoundMs);
    steps->push_back ({ 0, [&ctx, &strip, hpfFreq]
    { ctx.expect (closeTo (strip.hpfFreq.load(), hpfFreq, 0.5f), "the HP switch moved the cutoff"); } });
    pushRealInput (ctx, *steps, "click", at (host, "track.0.eq.lpf.enabled"), "track 1's LP switch",
                   [&strip] { return strip.lpfEnabled.load(); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", at (host, "track.0.eq.lf.shape"), "track 1's LF shelf/bell switch",
                   [&strip] { return strip.eqLfBell.load(); }, kBoundMs);

    pushRealInput (ctx, *steps, "down", at (host, "track.0.eq.hf.gain"), "track 1's HF gain knob",
                   [] { return true; }, kBoundMs);
    pushRealInput (ctx, *steps, "up", above (host, "track.0.eq.hf.gain", kDragPixels), "40 pixels up",
                   [hf] { return hf() > 5.0f; }, kBoundMs);
    steps->push_back ({ 300, [hf, coarse] { *coarse = hf(); } });
    pushRealInput (ctx, *steps, "dclick", at (host, "track.0.eq.hf.gain"), "reset the HF gain knob",
                   [hf] { return closeTo (hf(), 0.0f); }, kBoundMs);
    pushRealInput (ctx, *steps, "shift+down", at (host, "track.0.eq.hf.gain"), "the HF gain knob with Shift held",
                   [] { return true; }, kBoundMs);
    pushRealInput (ctx, *steps, "up", above (host, "track.0.eq.hf.gain", kDragPixels), "40 pixels up, fine",
                   [hf, coarse] { return hf() > 0.5f && hf() < *coarse * 0.5f; }, kBoundMs);
    pushRealInput (ctx, *steps, "alt+click", at (host, "track.0.eq.hf.gain"), "reset the HF gain knob with Alt",
                   [hf] { return closeTo (hf(), 0.0f); }, kBoundMs);
    pushRealInput (ctx, *steps, "wheel", at (host, "track.0.eq.hf.gain"), "-3 track 1's HF gain knob",
                   [hf] { return hf() > 0.5f; }, kBoundMs);

    steps->push_back ({ 0, [&threshold, pressedThreshold] { *pressedThreshold = threshold.load(); } });
    pushRealInput (ctx, *steps, "down", at (host, "track.0.comp.vcaThreshold"), "track 1's compressor threshold knob",
                   [] { return true; }, kBoundMs);
    pushRealInput (ctx, *steps, "up", above (host, "track.0.comp.vcaThreshold", kDragPixels), "drag the threshold knob up",
                   [&strip, &threshold, pressedThreshold]
                   { return strip.compEnabled.load() && threshold.load() > *pressedThreshold + 2.0f; }, kBoundMs);

    pushRealInput (ctx, *steps, "down", at (host, "track.0.fader"), "track 1's fader",
                   [&strip] { return strip.faderTouched.load(); }, kBoundMs);
    pushRealInput (ctx, *steps, "up", at (host, "track.0.pan"), "up past the top of the fader's travel",
                   [&strip] { return ! strip.faderTouched.load() && closeTo (strip.faderDb.load(), 12.0f); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", at (host, "track.0.fader.value"), "track 1's fader readout", typing, kBoundMs);
    pushRealInput (ctx, *steps, "type", {}, "-6", typing, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "Return",
                   [&host, &strip] { return ! host.consoleCapturesKeyboard() && closeTo (strip.faderDb.load(), -6.0f); },
                   kBoundMs);
    pushRealInput (ctx, *steps, "click", at (host, "track.0.fader.value"), "track 1's fader readout again", typing,
                   kBoundMs);
    pushRealInput (ctx, *steps, "type", {}, "-INF", typing, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "Return", [&host, &strip]
    {
        return ! host.consoleCapturesKeyboard() && strip.faderDb.load() <= ChannelStripParams::kFaderMinDb + 1.0e-3f;
    }, kBoundMs);

    pushRealInput (ctx, *steps, "click", at (host, "track.0.mute"), "track 1's M", [&strip] { return strip.mute.load(); },
                   kBoundMs);
    pushRealInput (ctx, *steps, "click", at (host, "track.0.solo"), "track 1's S",
                   [&strip] { return strip.solo.load(); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", at (host, "track.0.bus1"), "track 1's bus 1 assign",
                   [&strip] { return strip.busAssign[0].load(); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", at (host, "track.0.bus3"), "track 1's bus 3 assign",
                   [&strip] { return strip.busAssign[2].load() && strip.busAssign[0].load(); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", at (host, "track.0.bus1"), "track 1's bus 1 assign again",
                   [&strip] { return ! strip.busAssign[0].load() && strip.busAssign[2].load(); }, kBoundMs);

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

// Track 1 holding one take that was printed through the gate, with PRINT on.
void seedPrintedTake (ScenarioContext& ctx)
{
    auto& track = ctx.session().track (0);
    const auto id = addLevelTake (ctx, track, "Printed", 0, kTakeCaseLength, 0.1f);
    auto region = id ? regionFromTake (track.takes.front(), 0, kTakeCaseLength) : std::nullopt;
    if (! ctx.expect (region.has_value(), "could not write the printed take")) return;
    region->provenance.printed = true;
    region->provenance.stripSettings = track.recordingSettingsId();
    track.takes.front().provenance = region->provenance;
    track.strip.gateEnabled.store (true);
    track.printEffects.store (true);
    track.regions = { *region };
}

// The button and the settings the strip shows: with ARM and PRINT lit the ones the
// take was printed through, which hold the gate, and otherwise the ones to mix with.
std::function<bool()> stripShows (GuiHost& host, ScenarioContext& ctx, std::string button, bool recording)
{
    return [&host, &ctx, button = std::move (button), recording]
    {
        const auto& track = ctx.session().track (0);
        const auto* strip = host.strip (0);
        return strip != nullptr && strip->printButton() == button && track.settingsAside
            && track.recordingSettingsOnStrip == recording && track.strip.gateEnabled.load() == recording;
    };
}

// In RECORDING, in a window too narrow for one page with the timeline shown: IN, ARM
// and PRINT, on an empty track and then on one with a printed take, whose settings
// change with them, the I/O button, the compact EQ pill's lamp against its label, digits and
// Left/Right taken by the shell after a press on the console, and an alert the
// console steps aside for, closed by a press on its button.
std::optional<ScenarioResult> runConsoleRealInputRecord (GuiHost& host, ScenarioContext& ctx)
{
    if (auto early = realInputPreconditions (host)) return early;
    if (auto early = beginTakeCase (host, ctx)) return early;
    const auto size = host.mainWindowSize();
    if (size.size() < 4) return ScenarioResult::fail ("the window size is unavailable");
    auto& session = ctx.session();
    auto& track = session.track (0);
    auto& strip = track.strip;
    ctx.cleanup ([&host, size] { host.resizeMainWindow (size[0], size[1]); });
    keepStage (host, ctx);
    keepTrackOne (host, ctx);
    const auto timeline = std::make_shared<std::optional<bool>>();
    ctx.cleanup ([&host, timeline]
    {
        if (*timeline) host.setTimelineShown (**timeline);
    });
    track.inputMonitor.store (false);
    track.recordArmed.store (false);
    track.printEffects.store (false);
    host.switchToStage (GuiHost::Stage::Recording);
    const EditorRef eq { EditorKind::channelEq, 0 };

    static constexpr int kWidth = 1280;
    static constexpr int kHeight = 860;
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host]
    {
        if (host.fullScreen()) host.pressKey ("F11");
    } });
    steps->push_back ({ 0, [&host, &ctx, timeline]
    {
        ctx.expect (host.resizeMainWindow (kWidth, kHeight), "the main window did not take 1280 x 860");
        *timeline = host.setTimelineShown (true);
    }, [&host] { return ! host.fullScreen(); }, "the window did not leave full screen", {}, kBoundMs });
    steps->push_back ({ 0, [] {}, [&host]
    {
        return consoleUp (host) && host.consolePageCount() > 1 && host.consoleBank() == 0
            && ! host.consoleControlPoint ("track.0.monitor").empty()
            && ! host.consoleControlPoint ("track.0.eq.enabled").empty()
            && host.consoleControlPoint ("track.0.eq.hf.gain").empty();
    }, "the console never showed the first of several pages of compact strips",
       [&host] { host.resizeMainWindow (kWidth, kHeight); }, kBoundMs });
    alignOnTransport (host, ctx, *steps);

    pushRealInput (ctx, *steps, "click", at (host, "track.0.monitor"), "track 1's IN",
                   [&track] { return track.inputMonitor.load(); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", at (host, "track.0.arm"), "track 1's ARM",
                   [&host, &track] { return track.recordArmed.load() && host.modalStackEmpty(); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", at (host, "track.0.print"), "track 1's PRINT",
                   [&track] { return track.printEffects.load(); }, kBoundMs);
    steps->push_back ({ 0, [&ctx] { seedPrintedTake (ctx); } });
    steps->push_back ({ 0, [] {}, stripShows (host, ctx, "PRINT (lit)", true),
                        "a printed take did not give the armed track settings of its own to be mixed with", {}, kBoundMs });
    pushRealInput (ctx, *steps, "click", at (host, "track.0.print"), "track 1's PRINT, off",
                   stripShows (host, ctx, "PRINT", false), kBoundMs);
    pushRealInput (ctx, *steps, "click", at (host, "track.0.print"), "track 1's PRINT, on again",
                   stripShows (host, ctx, "PRINT (lit)", true), kBoundMs);
    pushRealInput (ctx, *steps, "click", at (host, "track.0.arm"), "track 1's ARM, off",
                   stripShows (host, ctx, "FREEZE", false), kBoundMs);
    pushRealInput (ctx, *steps, "click", at (host, "track.0.arm"), "track 1's ARM, on again",
                   stripShows (host, ctx, "PRINT (lit)", true), kBoundMs);
    pushRealInput (ctx, *steps, "click", at (host, "track.0.io"), "track 1's I/O button",
                   [&host] { return ! host.ioControlPoint (0, "mode").empty(); }, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "Escape",
                   [&host] { return host.modalStackEmpty() && host.ioControlPoint (0, "mode").empty(); }, kBoundMs);

    pushRealInput (ctx, *steps, "click", at (host, "track.0.eq.enabled"), "the lamp of track 1's EQ pill",
                   [&strip] { return strip.eqEnabled.load(); }, kBoundMs);
    steps->push_back ({ 300, [&host, &ctx, eq]
    { ctx.expect (! host.consoleEditorOpen (eq), "the EQ pill's lamp opened the channel EQ"); } });
    pushRealInput (ctx, *steps, "click", at (host, "track.0.eq.editor"), "the label of track 1's EQ pill",
                   [&host, eq] { return host.consoleEditorOpen (eq); }, kBoundMs);
    steps->push_back ({ 300, [&ctx, &strip]
    { ctx.expect (strip.eqEnabled.load(), "the EQ pill's label bypassed the EQ"); } });
    pushRealInput (ctx, *steps, "click", at (host, "track.0.name"), "track 1's name, beside the channel EQ",
                   [&host, eq] { return ! host.consoleEditorOpen (eq) && consoleUp (host); }, kBoundMs);

    steps->push_back ({ 300, [&host] { host.restoreTrackFocus (host.tapeSelectedTrack(), 2); } });
    steps->push_back ({ 0, [] {}, [&host] { return host.consoleFocusedStrip() == 2; },
                        "the focus ring did not move to track 3", {}, kBoundMs });
    pushRealInput (ctx, *steps, "click", at (host, "track.0.name"), "track 1's name",
                   [&host] { return host.consoleFocusedStrip() == 0; }, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "2", [&host] { return host.consoleBank() == 1; }, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "1", [&host] { return host.consoleBank() == 0; }, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "Right", [&host] { return host.consoleFocusedStrip() == 1; }, kBoundMs);
    pushRealInput (ctx, *steps, "key", {}, "Left", [&host] { return host.consoleFocusedStrip() == 0; }, kBoundMs);

    steps->push_back ({ 300, [&host] { host.raiseAlert ("Audio device lost", "The audio device went away."); } });
    steps->push_back ({ 0, [] {}, [&host]
    {
        return host.modalText().rfind ("Audio device lost", 0) == 0 && host.panelShown ("console") != 1;
    }, "the console did not step aside for the alert", {}, kBoundMs });
    pushRealInput (ctx, *steps, "click", [&host] { return host.alertControlPoint ("OK"); }, "the alert's OK",
                   [&host] { return host.modalStackEmpty() && consoleUp (host); }, kBoundMs);

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

// ARM, PRINT and the stage change a track with a printed take over between the
// settings it records with and the ones it is mixed with.
std::optional<ScenarioResult> runPrintButtonSettings (GuiHost& host, ScenarioContext& ctx)
{
    if (auto early = beginTakeCase (host, ctx)) return early;
    keepStage (host, ctx);
    auto& session = ctx.session();
    auto& track = session.track (0);
    ctx.keep (track.recordArmed);
    // ARM is refused on a device without the track's input.
    ctx.keep (session.deviceCaptureChannels);
    session.deviceCaptureChannels.store (1);
    session.setTrackArmed (0, false);
    host.switchToStage (GuiHost::Stage::Recording);

    auto steps = std::make_shared<std::vector<Step>>();
    const auto then = [&] (std::function<bool()> press, const std::string& what, const char* button, bool recording)
    {
        steps->push_back ({ 100, [&ctx, press = std::move (press), what]
                            { ctx.expect (press(), "could not " + what); } });
        steps->push_back ({ 0, [] {}, stripShows (host, ctx, button, recording),
                            what + " did not leave the strip with " + button + " and the settings to "
                                + (recording ? "record" : "mix") + " with" });
    };
    const auto arm = [&host] { return host.strip (0) != nullptr && host.strip (0)->clickArm(); };
    const auto print = [&host] { return host.strip (0) != nullptr && host.strip (0)->clickPrint(); };
    const auto stage = [&host] (GuiHost::Stage to) { return [&host, to] { host.switchToStage (to); return true; }; };

    steps->push_back ({ 0, [&ctx] { seedPrintedTake (ctx); }, [&host] { return consoleUp (host); }, "the console never showed" });
    then ([] { return true; }, "seed a printed take", "FREEZE", false);
    then (arm, "arm the track", "PRINT (lit)", true);
    then (print, "switch PRINT off", "PRINT", false);
    then (print, "switch PRINT on again", "PRINT (lit)", true);
    steps->push_back ({ 100, stage (GuiHost::Stage::Mixing), [] { return true; }, "" });
    steps->push_back ({ 0, [] {}, [&track] { return ! track.recordingSettingsOnStrip && ! track.strip.gateEnabled.load(); },
                        "MIXING left the settings to record with on the strip" });
    then (stage (GuiHost::Stage::Recording), "go back to RECORDING", "PRINT (lit)", true);
    then (arm, "disarm the track", "FREEZE", false);
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

// The strip menu's colour, Clone to track... and Fader group... picks, and MIDI Learn
// picked from M's menu.
std::optional<ScenarioResult> runConsoleRealInputMenus (GuiHost& host, ScenarioContext& ctx)
{
    if (auto early = realInputPreconditions (host)) return early;
    if (! ctx.engine().getTransport().isStopped()) return ScenarioResult::skip ("requires the transport stopped");
    auto& session = ctx.session();
    if (session.track (0).frozen.load() || session.track (1).frozen.load())
        return ScenarioResult::skip ("requires the first two tracks unfrozen");
    if (session.midiLearnPending.load() >= 0) return ScenarioResult::skip ("requires no MIDI Learn waiting");
    if (auto early = beginMixingCase (host, ctx)) return early;
    ctx.cleanup ([&session]
    {
        session.midiLearnPending.store (-1);
        session.midiLearnCapture.store (0);
    });
    auto& engine = ctx.engine();
    auto& strip = session.track (0).strip;
    const auto cyan = presetColour ("Cyan");
    const auto sourceName = session.track (0).name;
    const auto destination = session.track (1).name;
    const auto destinationRow = console::menus::trackMenuLabel (session, 1);
    const auto stripMenu = [&host] { return host.contextMenuNative() && menuHas (host, "Rename track..."); };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [] {}, [&host]
    {
        return host.fullScreen() && consoleUp (host) && ! host.consoleControlPoint ("track.0.name").empty();
    }, "the console never showed track 1 at full screen", {}, kBoundMs });
    alignOnTransport (host, ctx, *steps);

    pushRealInput (ctx, *steps, "rclick", at (host, "track.0.name"), "open track 1's strip menu", stripMenu, kBoundMs);
    pushRealInput (ctx, *steps, "click", row (host, "Cyan"), "colour track 1 cyan",
                   [&host, &session, cyan] { return host.modalStackEmpty() && session.track (0).colour == cyan; },
                   kBoundMs);

    pushRealInput (ctx, *steps, "rclick", at (host, "track.0.name"), "open track 1's strip menu again", stripMenu,
                   kBoundMs);
    pushRealInput (ctx, *steps, "click", row (host, "Clone to track..."), "open Clone to track...",
                   [&host, destinationRow] { return menuHas (host, destinationRow); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", row (host, destinationRow), "clone track 1 onto track 2",
                   [&host, &session, sourceName]
    { return host.modalStackEmpty() && session.track (1).name == sourceName + " (copy)"; }, kBoundMs);
    steps->push_back ({ 300, [&ctx, &engine, &session, destination]
    {
        ctx.expect (engine.getUndoManager().undo() && session.track (1).name == destination,
                    "undo did not put track 2 back after the clone");
    } });

    pushRealInput (ctx, *steps, "rclick", at (host, "track.0.name"), "open track 1's strip menu for its group",
                   stripMenu, kBoundMs);
    pushRealInput (ctx, *steps, "click", row (host, "Fader group..."), "open Fader group...",
                   [&host] { return menuHas (host, "Group 2"); }, kBoundMs);
    pushRealInput (ctx, *steps, "click", row (host, "Group 2"), "put track 1 in group 2",
                   [&host, &strip] { return host.modalStackEmpty() && strip.faderGroupId.load() == 2; }, kBoundMs);

    pushRealInput (ctx, *steps, "rclick", at (host, "track.0.mute"), "open M's MIDI Learn menu",
                   [&host] { return host.contextMenuNative() && menuHas (host, "MIDI Learn (this track)..."); },
                   kBoundMs);
    pushRealInput (ctx, *steps, "click", row (host, "MIDI Learn (this track)..."), "wait for a control for M",
                   [&host, &session]
    {
        return host.modalStackEmpty()
            && session.midiLearnPending.load() == packLearnTarget (MidiBindingTarget::TrackMute, 0);
    }, kBoundMs);

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar consoleRealInputStrip { Scenario {
    "gui.console_real_input_strip", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 150000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runConsoleRealInputStrip (host, ctx); }
} };

const ScenarioRegistrar printButtonSettings { Scenario {
    "gui.print_button_settings", { "gui", "console", "record", "print" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runPrintButtonSettings (host, ctx); }
} };

const ScenarioRegistrar consoleRealInputRecord { Scenario {
    "gui.console_real_input_record", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 150000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runConsoleRealInputRecord (host, ctx); }
} };

const ScenarioRegistrar consoleRealInputMenus { Scenario {
    "gui.console_real_input_menus", { "gui", "console" }, Needs::Engine | Needs::Gui,
    {}, {}, 150000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runConsoleRealInputMenus (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
