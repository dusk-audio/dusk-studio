#include "../GuiScenarioSupport.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../engine/builtin/NativeBuiltinSlot.h"
#include "../../../session/TakeComp.h"

#include <chrono>
#include <cstring>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
// The donor's DAF editors draw on their own (DuskRestingEditor.hpp): at rest a
// safety frame every 250 ms, after a change or input for at least a second. The
// host cannot turn the safety frame off, so rest is a rate no higher than it, and
// busy is more frames than it could draw. A software renderer can draw the largest
// faces at six frames a second, too close to the safety frame's four to tell in one
// second, so busy may take up to kBusyWindows of them.
constexpr int kRestWindowMs = 2000;
constexpr int kSafetyFrameMs = 250;
constexpr int kBusyWindowMs = 1000;
constexpr int kBusyWindows = 3;
constexpr int kEditorBoundMs = 10000;

using Clock = std::chrono::steady_clock;
using Kind = GuiHost::StripKind;

struct Count
{
    std::uint64_t base = 0;
    Clock::time_point at {};
};

std::int64_t msSince (Clock::time_point at)
{
    return std::chrono::duration_cast<std::chrono::milliseconds> (Clock::now() - at).count();
}

// The most the safety frame draws in `ms`, with one for each end of the window.
std::uint64_t safetyFramesIn (std::int64_t ms)
{
    return static_cast<std::uint64_t> (ms / kSafetyFrameMs + 2);
}

std::uint64_t framesOf (GuiHost& host, const std::string& tag)
{
    return host.dafEditorFrames (tag).value_or (0);
}

std::function<bool()> settled (GuiHost& host, const std::string& tag, int quietWindowMs = kBusyWindowMs)
{
    auto count = std::make_shared<Count>();
    return [&host, tag, count, quietWindowMs]
    {
        const auto now = Clock::now();
        const auto frames = framesOf (host, tag);
        if (count->at == Clock::time_point {} || frames < count->base)
        {
            *count = { frames, now };
            return false;
        }
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds> (now - count->at).count();
        if (elapsedMs < quietWindowMs) return false;
        const bool quiet = frames - count->base <= static_cast<std::uint64_t> (elapsedMs / kSafetyFrameMs + 1);
        *count = { frames, now };
        return quiet;
    };
}

void pushRests (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& tag,
                const std::string& what, int quietWindowMs = kBusyWindowMs)
{
    auto count = std::make_shared<Count>();
    steps.push_back ({ 0, [&host, tag, count] { *count = { framesOf (host, tag), Clock::now() }; },
                       settled (host, tag, quietWindowMs), what + " never came to rest", {},
                       kEditorBoundMs + 2 * (quietWindowMs - kBusyWindowMs) });
    steps.push_back ({ 0, [&host, &ctx, tag, what, count]
    {
        const auto ms = msSince (count->at);
        const auto drawn = framesOf (host, tag) - count->base;
        const auto most = safetyFramesIn (ms);
        ctx.expect (drawn <= most, what + " drew " + std::to_string (drawn) + " frames in " + std::to_string (ms)
                                       + " ms with nothing changing, more than the safety frame's " + std::to_string (most));
    }, [count] { return Clock::now() - count->at >= std::chrono::milliseconds (kRestWindowMs); },
       what + " did not finish the idle measurement" });
}

// Waits until the editor has drawn more than the safety frame could since `count`,
// judged after each window. `again` runs between two windows; `done` runs before
// the verdict.
void pushBusy (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& tag,
               const std::string& what, std::shared_ptr<Count> count, std::function<void()> again,
               std::function<void()> done)
{
    struct Seen
    {
        int windows = 1;
        std::uint64_t drawn = 0;
        std::int64_t ms = 0;
    };
    auto seen = std::make_shared<Seen>();
    steps.push_back ({ 0, [&ctx, what, seen, done]
    {
        done();
        ctx.expect (seen->drawn > safetyFramesIn (seen->ms),
                    what + " drew only " + std::to_string (seen->drawn) + " frames in " + std::to_string (seen->ms)
                        + " ms, no more than the safety frame could");
    }, [&host, tag, count, seen, again]
    {
        seen->ms = msSince (count->at);
        if (seen->ms < static_cast<std::int64_t> (seen->windows) * kBusyWindowMs) return false;
        seen->drawn = framesOf (host, tag) - count->base;
        if (seen->drawn > safetyFramesIn (seen->ms) || seen->windows >= kBusyWindows) return true;
        ++seen->windows;
        again();
        return false;
    }, what + " did not finish its measurement" });
}

// After `change` the editor draws at its full rate, not at the safety frame's.
void pushDraws (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& tag,
                const std::string& what, std::function<bool()> change)
{
    auto count = std::make_shared<Count>();
    const auto make = [&ctx, what, change] { ctx.expect (change(), what + " could not be made"); };
    steps.push_back ({ 0, [] {}, settled (host, tag), "the editor never came to rest before " + what, {}, kEditorBoundMs });
    steps.push_back ({ 0, [&host, tag, make, count]
    {
        *count = { framesOf (host, tag), Clock::now() };
        make();
    } });
    pushBusy (host, ctx, steps, tag, what, count, make, [] {});
}

// Playing the track's signal through the editor's unit draws at full rate while
// its meters move. The signal moves the console's meters too, and on a software
// renderer those frames can leave the editor fewer than the safety frame's.
void pushDrawsWhileRolling (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& tag,
                            const std::string& what)
{
    auto& engine = ctx.engine();
    auto count = std::make_shared<Count>();
    steps.push_back ({ 0, [] {}, settled (host, tag), "the editor never came to rest before " + what, {}, kEditorBoundMs });
    steps.push_back ({ 0, [&host, &engine, tag, count]
    {
        engine.getTransport().setPlayhead (0);
        host.pausePanelFrames ("console", true);
        *count = { framesOf (host, tag), Clock::now() };
        engine.play();
    } });
    pushBusy (host, ctx, steps, tag, what, count, [] {}, [&host, &ctx, &engine, what]
    {
        const auto rolledTo = engine.getTransport().getPlayhead();
        engine.stop();
        host.pausePanelFrames ("console", false);
        ctx.expect (rolledTo > 0, "the transport did not roll for " + what);
    });
}

// Track 0 holds a steady take that plays through its strip once the transport rolls.
std::optional<ScenarioResult> seedSignal (GuiHost& host, ScenarioContext& ctx)
{
    if (auto early = beginTakeCase (host, ctx)) return early;
    auto& session = ctx.session();
    auto& track = session.track (0);
    if (! addLevelTake (ctx, track, "Signal", 0, kTakeCaseLength * 4, 0.5f))
        return ScenarioResult::fail ("could not write the signal take");
    promoteTakeRange (session, track, track.takes.back(), 0, kTakeCaseLength * 4);
    ctx.cleanup ([&host, &engine = ctx.engine(), playhead = ctx.engine().getTransport().getPlayhead()]
    {
        host.pausePanelFrames ("console", false);
        engine.stop();
        engine.getTransport().setPlayhead (playhead);
    });
    return std::nullopt;
}

void pushOpened (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::string& tag,
                 std::function<bool()> drawn, const std::string& what)
{
    // Repainting sibling panels can expose the editor on Cocoa. Leave the
    // editor's own safety redraw running and stop forcing the shell to draw.
    ctx.cleanup ([&host] { host.panelFramesOnDemand (false, true); });
    steps.push_back ({ 0, [&host] { host.panelFramesOnDemand (true, false); }, [&host, tag, drawn]
    {
        return drawn() && framesOf (host, tag) > 0;
    }, what + " never drew a frame", {}, kEditorBoundMs });
    steps.push_back ({ 0, [&host, &ctx, tag, what]
    { ctx.expect (topmostOrUnknown (host, tag), what + " opened under another window"); } });
}

// Multi-Comp 2's own editor on a channel strip rests while nothing it shows moves,
// and draws when the strip's mode or a control changes from outside it, when the
// pointer moves over it and while the signal moves its meters.
std::optional<ScenarioResult> runCompEditorOnDemand (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    auto& track = ctx.session().track (kStripIndex);
    if (! host.canEmbedPluginEditors())
        return ScenarioResult::skip ("requires a window the compressor editor can embed into");
    if (host.compEditorOpen (Kind::Channel, kStripIndex))
        return ScenarioResult::skip ("requires a closed compressor editor");
    if (track.frozen.load()) return ScenarioResult::skip ("requires an unfrozen first track");
    if (auto early = seedSignal (host, ctx)) return early;
    if (readyStrip (host, ctx) == nullptr) return ScenarioResult::fail ("channel strip is unavailable");
    for (std::size_t i = 0; i < kCompParamCount; ++i)
        ctx.keep (track.strip.comp.atom ((CompParamId) i));
    ctx.keep (track.strip.compEnabled);
    ctx.keep (track.strip.compMode);
    ctx.keep (track.strip.compModePicked);
    ctx.cleanup ([&host] { host.closeCompEditor (Kind::Channel, kStripIndex); drainModals (host); });
    track.strip.compEnabled.store (true);
    track.strip.compMode.store (1);
    if (! host.openCompEditor (Kind::Channel, kStripIndex))
        return ScenarioResult::fail ("the compressor editor did not open");

    static constexpr const char* kTag = "comp-editor";
    auto steps = std::make_shared<std::vector<Step>>();
    pushOpened (host, ctx, *steps, kTag, [&host] { return host.compEditorDrawn (Kind::Channel, kStripIndex); },
                "the compressor editor");
    pushRests (host, ctx, *steps, kTag, "the idle compressor editor");
    pushDraws (host, ctx, *steps, kTag, "the strip's compressor mode changing", [&track]
    {
        track.strip.compMode.store (track.strip.compMode.load() == 1 ? 2 : 1);
        return true;
    });
    steps->push_back ({ 0, [&track] { track.strip.compMode.store (1); } });
    pushDraws (host, ctx, *steps, kTag, "the FET input changing in the session", [&track]
    {
        const float input = track.strip.comp.get (CompParamId::FetInput);
        track.strip.comp.set (CompParamId::FetInput, input > 10.0f ? 4.0f : 16.0f);
        return true;
    });
   #if defined (__linux__)
    if (! host.nativeWaylandWindow())
        pushDraws (host, ctx, *steps, kTag, "the pointer moving over it",
                   [&host] { return host.compEditorPointer (Kind::Channel, kStripIndex, 200.0f, 200.0f, 0); });
   #endif
    // Driven hard enough to compress, so the gain reduction needle the FET face shows moves.
    steps->push_back ({ 0, [&track]
    { track.strip.comp.set (CompParamId::FetInput, compParamSpec (CompParamId::FetInput).hostMax); } });
    pushDrawsWhileRolling (host, ctx, *steps, kTag, "the signal moving its gain reduction needle");
    pushRests (host, ctx, *steps, kTag, "the compressor editor after the changes");
    steps->push_back ({ 0, [&host] { host.closeCompEditor (Kind::Channel, kStripIndex); } });
    runSteps (ctx, steps, [&host, &ctx]
    {
        ctx.waitUntil ([&host] { return ! host.compEditorOpen (Kind::Channel, kStripIndex); }, 3000,
                       [&ctx] { ctx.complete (ctx.verdict()); }, "the compressor editor did not close");
    });
    return std::nullopt;
   #endif
}

// Multi-Q 2's editor for the channel EQ rests, and draws when a band changes in the
// session.
std::optional<ScenarioResult> runChannelEqEditorOnDemand (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    auto& strip = ctx.session().track (kStripIndex).strip;
    if (! host.canEmbedPluginEditors() || ! ctx.engine().getTransport().isStopped())
        return ScenarioResult::skip ("requires a stopped transport and a window the EQ editor can embed into");
    ctx.cleanup (host.preserveKeyboardFocus());
    if (auto early = seedSignal (host, ctx)) return early;
    if (readyStrip (host, ctx) == nullptr) return ScenarioResult::fail ("channel strip is unavailable");
    ctx.keep (strip.lmGainDb);
    ctx.keep (strip.eqDigitalMode);
    ctx.keep (strip.eqEnabled);
    strip.eqDigitalMode.store (false);
    strip.eqEnabled.store (true);
    const bool graphWasShown = host.setStripEqGraphShown (kStripIndex, true);
    ctx.cleanup ([&host, graphWasShown]
    {
        host.closeStripModuleEditors (kStripIndex);
        host.setStripEqGraphShown (kStripIndex, graphWasShown);
        drainModals (host);
    });

    static constexpr const char* kTag = "channel-eq-editor";
    const auto previousFrame = host.panelFrames ("console").value_or (0);
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.clickStripModule (kStripIndex, 0, true, false), "the strip's EQ label did not take a click");
    }, [&host, previousFrame]
    {
        const auto frame = host.panelFrames ("console");
        return ! frame || (*frame > previousFrame && *frame >= 2 && host.consoleCover() <= 0.0f
                          && ! host.consoleControlPoint ("track.0.eq.editor").empty());
    }, "the strip's EQ label was not drawn in Mixing", {}, kSettleBoundMs });
    pushOpened (host, ctx, *steps, kTag, [&host] { return host.stripEqEditorDrawn (kStripIndex); }, "the channel EQ editor");
    pushRests (host, ctx, *steps, kTag, "the idle channel EQ editor");
    pushDraws (host, ctx, *steps, kTag, "a band's gain changing in the session", [&strip]
    {
        strip.lmGainDb.store (strip.lmGainDb.load() > 3.0f ? -6.0f : 6.0f);
        return true;
    });
    pushRests (host, ctx, *steps, kTag, "the channel EQ editor after the change");
    pushDrawsWhileRolling (host, ctx, *steps, kTag, "the Brit spectrum during playback");
    pushRests (host, ctx, *steps, kTag, "the channel EQ editor after playback");
    steps->push_back ({ 0, [&host] { host.closeStripModuleEditors (kStripIndex); } });
    runSteps (ctx, steps, [&host, &ctx]
    {
        ctx.waitUntil ([&host] { return ! host.dafEditorFrames (kTag); }, 3000,
                       [&ctx] { ctx.complete (ctx.verdict()); }, "the channel EQ editor did not close");
    });
    return std::nullopt;
   #endif
}

// Tape Machine 2's editor on the master rests, and draws when a control changes in
// the session and while the signal moves its VU meters.
std::optional<ScenarioResult> runMasterTapeEditorOnDemand (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    auto& master = ctx.session().master();
    if (! host.canEmbedPluginEditors())
        return ScenarioResult::skip ("requires a window the tape editor can embed into");
    if (auto early = seedSignal (host, ctx)) return early;
    if (readyStrip (host, ctx) == nullptr) return ScenarioResult::fail ("channel strip is unavailable");
    ctx.keep (master.tapeEnabled);
    ctx.keep (master.tape.inputGainDb);
    ctx.cleanup ([&host] { host.closeMasterTape(); drainModals (host); });
    master.tapeEnabled.store (true);

    static constexpr const char* kTag = "tape-editor";
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 200, [] {}, [&host] { return host.clickMasterTape (true); },
                        "the master TAPE label is not on screen", {}, kSettleBoundMs });
    pushOpened (host, ctx, *steps, kTag, [&host] { return host.masterTapeEditorDrawn(); }, "the master tape editor");
    pushRests (host, ctx, *steps, kTag, "the idle master tape editor");
    pushDraws (host, ctx, *steps, kTag, "the tape's input changing in the session", [&master]
    {
        master.tape.inputGainDb.store (master.tape.inputGainDb.load() > 3.0f ? -3.0f : 6.0f);
        return true;
    });
    pushDrawsWhileRolling (host, ctx, *steps, kTag, "the signal moving its VU meters");
    pushRests (host, ctx, *steps, kTag, "the master tape editor after the changes");
    steps->push_back ({ 0, [&host] { host.closeMasterTape(); } });
    runSteps (ctx, steps, [&host, &ctx]
    {
        ctx.waitUntil ([&host] { return ! host.masterTapeEditorOpen(); }, 3000,
                       [&ctx] { ctx.complete (ctx.verdict()); }, "the master tape editor did not close");
    });
    return std::nullopt;
   #endif
}

struct UnitCase
{
    const char* id;
    const char* name;
    const char* control;   // a parameter its face shows
    bool effect;           // an instrument has no signal to meter here
    int quietAfterChangeMs = kBusyWindowMs;
};

// A built-in unit's own editor on a channel strip's insert rests, and draws when a
// control it shows changes and, for an effect, while the signal moves its meters.
std::optional<ScenarioResult> runBuiltinEditorOnDemand (GuiHost& host, ScenarioContext& ctx, UnitCase unit)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    (void) unit;
    return ScenarioResult::skip ("requires the native UI");
   #else
    auto& engine = ctx.engine();
    if (! host.canEmbedPluginEditors())
        return ScenarioResult::skip ("requires a window the unit's editor can embed into");
    if (auto early = seedSignal (host, ctx)) return early;
    auto* handle = readyStrip (host, ctx);
    if (handle == nullptr) return ScenarioResult::fail ("channel strip is unavailable");
    auto& dsp = engine.getChannelStrip (kStripIndex);
    keepCarriedInsert (ctx, ctx.session().track (kStripIndex));
    ctx.cleanup ([&host, &engine, &dsp, mode = dsp.insertMode.load()]
    {
        host.closeBuiltin (kStripIndex);
        drainModals (host);
        engine.suspendProcessing();
        dsp.unloadBuiltin();
        dsp.insertMode.store (mode);
        engine.resumeProcessing();
        if (auto* strip = host.strip (kStripIndex)) strip->refreshInsertButton();
    });
    std::string error;
    engine.suspendProcessing();
    const bool loaded = dsp.loadBuiltin (unit.id, error);
    if (loaded) dsp.insertMode.store (ChannelStrip::kInsertPlugin);
    engine.resumeProcessing();
    if (! loaded) return ScenarioResult::fail (std::string ("could not load ") + unit.name + ": " + error);
    handle->refreshInsertButton();
    auto& slot = dsp.getBuiltinSlot();
    int control = -1;
    for (int i = 0; i < slot.paramCount() && control < 0; ++i)
        if (const auto* info = slot.paramInfo (i); info != nullptr && std::strcmp (info->id, unit.control) == 0)
            control = i;
    if (control < 0) return ScenarioResult::fail (std::string (unit.name) + " has no parameter " + unit.control);

    static constexpr const char* kTag = "builtin-plugin-editor";
    const std::string name = unit.name;
    const auto previousFrame = host.panelFrames ("console").value_or (0);
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.clickInsert (kStripIndex, false), "the strip's insert did not take a click");
    }, [&host, previousFrame]
    {
        const auto frame = host.panelFrames ("console");
        return (! frame || (*frame > previousFrame && *frame >= 2)) && host.consoleCover() <= 0.0f
               && ! host.insertPoint (kStripIndex).empty();
    }, "the strip's insert was not drawn in Mixing", {}, kSettleBoundMs });
    pushOpened (host, ctx, *steps, kTag, [&host]
    {
        auto* strip = host.strip (kStripIndex);
        return strip != nullptr && strip->hasOpenBuiltinEditor();
    }, name + "'s editor");
    pushRests (host, ctx, *steps, kTag, "the idle " + name + " editor");
    pushDraws (host, ctx, *steps, kTag, name + "'s " + unit.control + " changing", [&slot, control]
    {
        const auto* info = slot.paramInfo (control);
        const float low = info->minValue + (info->maxValue - info->minValue) * 0.25f;
        const float high = info->minValue + (info->maxValue - info->minValue) * 0.75f;
        slot.setParamValue (control, slot.getParamValue (control) > 0.5f * (low + high) ? low : high);
        return true;
    });
    if (unit.effect)
        pushDrawsWhileRolling (host, ctx, *steps, kTag, "the signal moving " + name + "'s meters");
    pushRests (host, ctx, *steps, kTag, "the " + name + " editor after the changes", unit.quietAfterChangeMs);
    steps->push_back ({ 0, [&host] { host.closeBuiltin (kStripIndex); } });
    runSteps (ctx, steps, [&host, &ctx]
    {
        ctx.waitUntil ([&host] { return ! host.dafEditorFrames (kTag); }, 3000,
                       [&ctx] { ctx.complete (ctx.verdict()); }, "the unit's editor did not close");
    });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar channelEqEditor { Scenario {
    "gui.idle_channel_eq_editor_draws_on_demand", { "gui", "strip", "eq", "panel" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000, runChannelEqEditorOnDemand
} };

const ScenarioRegistrar masterTapeEditor { Scenario {
    "gui.idle_master_tape_editor_draws_on_demand", { "gui", "master", "tape", "panel" }, Needs::Engine | Needs::Gui,
    {}, {}, 90000, runMasterTapeEditorOnDemand
} };

const ScenarioRegistrar reverbEditor { Scenario {
    "gui.idle_duskverb_editor_draws_on_demand", { "gui", "strip", "builtin", "panel" }, Needs::Engine | Needs::Gui,
    {}, {}, 90000, [] (GuiHost& host, ScenarioContext& ctx)
    {
        // The peak can hold through 15 safety draws before its fall changes the picture. The
        // signal's end can spoil the first quiet window and the fall the second.
        return runBuiltinEditorOnDemand (host, ctx, { "dusk.builtin.reverb", "DuskVerb 2", "decay", true, 6000 });
    }
} };

const ScenarioRegistrar delayEditor { Scenario {
    "gui.idle_tape_echo_editor_draws_on_demand", { "gui", "strip", "builtin", "panel" }, Needs::Engine | Needs::Gui,
    {}, {}, 90000, [] (GuiHost& host, ScenarioContext& ctx)
    { return runBuiltinEditorOnDemand (host, ctx, { "dusk.builtin.delay", "Tape Echo 2", "intensity", true }); }
} };

const ScenarioRegistrar tapeUnitEditor { Scenario {
    "gui.idle_tape_machine_editor_draws_on_demand", { "gui", "strip", "builtin", "panel", "renderer-budget" }, Needs::Engine | Needs::Gui,
    {}, {}, 90000, [] (GuiHost& host, ScenarioContext& ctx)
    { return runBuiltinEditorOnDemand (host, ctx, { "dusk.builtin.tape", "Tape Machine 2", "inputGain", true }); }
} };

const ScenarioRegistrar synthEditor { Scenario {
    "gui.idle_sunset_editor_draws_on_demand", { "gui", "strip", "builtin", "panel", "renderer-budget" }, Needs::Engine | Needs::Gui,
    {}, {}, 60000, [] (GuiHost& host, ScenarioContext& ctx)
    { return runBuiltinEditorOnDemand (host, ctx, { "dusk.builtin.synth", "Sunset", "filterCutoff", false }); }
} };

const ScenarioRegistrar compEditor { Scenario {
    "gui.idle_comp_editor_draws_on_demand", { "gui", "strip", "comp", "panel" }, Needs::Engine | Needs::Gui,
    {}, {}, 90000, runCompEditorOnDemand
} };
} // namespace
} // namespace duskstudio::scenario::gui
