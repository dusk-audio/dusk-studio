#include "../GuiScenarioSupport.h"
#include "../../../foundation/Base64.h"
#include "../../../foundation/Fs.h"
#include "../../../foundation/Json.h"
#include "../../../engine/builtin/BuiltinRegistry.h"
#include "../../../engine/PluginSlot.h"
#include "../../../engine/scenario/cases/OopStubHarness.h"
#include "../../../dsp/ChannelStrip.h"
#include "../../../session/RegionEditActions.h"
#include "../../../session/SessionSerializer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace duskstudio::scenario::gui
{
namespace
{
// Replaces what the picker's filter holds with `text`: a press on the field, then,
// once the field keeps the keys, select-all, Backspace and the text.
void pushPickerFilter (GuiHost& host, std::vector<Step>& steps, const std::string& text)
{
    steps.push_back ({ 150, [] {}, [&host] { return host.panelClick ("plugin-picker", "filter"); },
                       "the picker filter took no click", {}, kSettleBoundMs });
    steps.push_back ({ 0, [&host, text]
    {
        host.panelInput ("plugin-picker", commandChord ('A'));
        host.panelInput ("plugin-picker", "Backspace");
        if (! text.empty()) host.panelType ("plugin-picker", text);
    }, [&host] { return host.panelCapturesKeyboard ("plugin-picker"); }, "the picker filter did not take the keys" });
}

std::optional<ScenarioResult> runBuiltinMidiLearn (GuiHost& host, ScenarioContext& ctx, const std::string& unitId,
                                                   const std::string& control, float position, bool ownEditor = false)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    return ScenarioResult::skip ("requires native UI");
   #endif
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& strip = engine.getChannelStrip (0);
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty() || session.midiLearnPending.load() >= 0)
        return ScenarioResult::skip ("requires stopped transport, no modal and no pending learn");
    if (engine.getMidiInputDevices().empty()) return ScenarioResult::skip ("requires an enumerated MIDI input for injection");
    if (strip.getPluginSlot().isLoaded() || strip.isBuiltinLoaded() || strip.isNativeClapLoaded()
        || strip.isNativeLv2Loaded() || strip.isNativeVst3Loaded() || strip.isNativeAuLoaded()
        || strip.isNativeMultisampleLoaded() || strip.builtinReloadFailed())
        return ScenarioResult::skip ("requires an empty first insert");
    ctx.cleanup (host.preserveKeyboardFocus());
    const bool hardwareInputs = engine.setHardwareMidiInputsEnabledForScenario (false);
    ctx.cleanup ([&engine, hardwareInputs] { engine.setHardwareMidiInputsEnabledForScenario (hardwareInputs); });
    keepCarriedInsert (ctx, session.track (0));
    const auto bindings = session.midiBindings.current();
    const auto capture = session.midiLearnCapture.load();
    const auto mode = strip.insertMode.load();
    const auto stage = engine.getStage();
    ctx.cleanup ([&host, &engine, &session, &strip, bindings, capture, mode, stage]
    {
        drainModals (host);
        host.closeBuiltin (0);
        engine.suspendProcessing();
        strip.unloadBuiltin();
        strip.insertMode.store (mode);
        engine.resumeProcessing();
        session.midiBindings.publish (std::make_unique<std::vector<MidiBinding>> (bindings));
        session.midiLearnPending.store (-1);
        session.midiLearnCapture.store (capture);
        if (auto* handle = host.strip (0)) handle->refreshInsertButton();
        host.switchToStage (stage == AudioEngine::Stage::Recording ? GuiHost::Stage::Recording
                            : stage == AudioEngine::Stage::Mixing ? GuiHost::Stage::Mixing
                            : stage == AudioEngine::Stage::Aux ? GuiHost::Stage::Aux : GuiHost::Stage::Mastering);
    });
    session.midiBindings.publish (std::make_unique<std::vector<MidiBinding>>());
    host.switchToStage (GuiHost::Stage::Mixing);
    std::string error;
    engine.suspendProcessing();
    const bool loaded = strip.loadBuiltin (unitId, error);
    if (loaded) strip.insertMode.store (ChannelStrip::kInsertPlugin);
    engine.resumeProcessing();
    if (! loaded) return ScenarioResult::fail ("could not load " + unitId + ": " + error);
    if (ownEditor && ! strip.getBuiltinSlot().hasPluginEditor())
        return ScenarioResult::fail (unitId + " brought no editor of its own");
    int paramIndex = -1;
    for (int i = 0; i < strip.getBuiltinSlot().paramCount(); ++i)
        if (const auto* info = strip.getBuiltinSlot().paramInfo (i);
            info != nullptr && info->id != nullptr && control == info->id) paramIndex = i;
    if (paramIndex < 0) return ScenarioResult::fail (unitId + " has no " + control + " parameter");
    const float before = strip.getBuiltinSlot().getParamValue (paramIndex);
    if (auto* handle = host.strip (0)) handle->refreshInsertButton();
    ctx.expect (strip.insertLastTouchedParamIndex() == -1, "fresh unit already has a touched parameter");
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 250, [] {}, [&host] { return host.clickInsert (0, false); },
                        "insert button unavailable", {}, kSettleBoundMs });
    steps->push_back ({ 600, [&host, &ctx, control, position]
    { ctx.expect (host.builtinPointer (0, control, position, true), "native " + control + " pointer down failed"); } });
    steps->push_back ({ 150, [&host, &ctx, control, position]
    { ctx.expect (host.builtinPointer (0, control, position, false), "native " + control + " pointer up failed"); } });
    steps->push_back ({ 150, [&host, &ctx, &strip, control, paramIndex, before]
    {
        ctx.expect (std::abs (strip.getBuiltinSlot().getParamValue (paramIndex) - before) > 0.05f,
                    control + " control did not change parameter");
        ctx.expect (strip.insertLastTouchedParamIndex() == paramIndex, control + " was not tracked as last touched");
        host.closeBuiltin (0);
    } });
    const auto learnParameter = [&] (MidiBindingTarget target, std::string label, std::uint8_t number)
    {
        steps->push_back ({ 0, [&host, &ctx]
        { ctx.expect (host.clickInsert (0, true), "insert context menu unavailable"); },
            [&host] { return host.hoverConsoleControl ("track.0.insert"); },
            "the insert did not accept pointer input after the built-in editor closed" });
        steps->push_back ({ 0, [] {}, [&host] { return host.clickContextMenuItem ("MIDI Learn last-touched parameter"); },
                           "last-touched Learn action unavailable", {}, kSettleBoundMs });
        steps->push_back ({ 0, [] {}, [&host, label] { return host.clickContextMenuItem (label); },
                           "Learn action unavailable: " + label, {}, kSettleBoundMs });
        steps->push_back ({ 150, [&engine, &session, &ctx, target, number]
        {
            const auto pending = session.midiLearnPending.load();
            ctx.expect (pending >= 0 && unpackLearnTargetKind (pending) == target
                        && unpackLearnTargetIndex (pending) == 0, "Learn did not target the first insert");
            if (target == MidiBindingTarget::TrackPluginParamBank) session.activeBank.store (1);
            dusk::MidiBuffer midi;
            const std::uint8_t cc[] = { 0xb2, number, 96 };
            midi.addEvent (cc, 3, 0);
            engine.stageTestMidiInjection (0, std::move (midi));
        } });
        steps->push_back ({ 0, [&ctx, &session, control, paramIndex, target, number, label]
        {
            const auto& bindingsNow = session.midiBindings.current();
            ctx.expect (std::any_of (bindingsNow.begin(), bindingsNow.end(), [=] (const MidiBinding& binding)
            {
                return binding.channel == 3 && binding.dataNumber == number && binding.trigger == MidiBindingTrigger::CC
                    && binding.target == target && binding.targetIndex == 0 && binding.paramIndex == paramIndex;
            }), label + " did not bind the last-touched " + control + " parameter");
        }, [&session] { return session.midiLearnPending.load() < 0; }, "MIDI Learn did not consume the injected CC", {}, 3000 });
    };
    learnParameter (MidiBindingTarget::TrackPluginParam, "MIDI Learn (this track)...", 74);
    if (unitId == "dusk.builtin.utility")
    {
        ctx.keep (session.activeBank);
        ctx.expect (paramIndex > 0, "banked Learn needs a non-default parameter index");
        learnParameter (MidiBindingTarget::TrackPluginParamBank, "MIDI Learn (follow bank, position 1)...", 75);
    }
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar builtinMidiLearn { Scenario {
    "gui.builtin_midi_learn", { "gui", "midi" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runBuiltinMidiLearn (host, ctx, "dusk.builtin.utility", "width", 0.25f); }
} };

// DuskVerb 2 brings an editor of its own, so the touch comes through the
// callbacks that editor was handed rather than the knob panel's.
const ScenarioRegistrar duskverbMidiLearn { Scenario {
    "gui.duskverb_midi_learn", { "gui", "midi" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) -> std::optional<ScenarioResult>
    {
        if (! host.canEmbedPluginEditors())
            return ScenarioResult::skip ("requires a window the unit's editor can embed into");
        return runBuiltinMidiLearn (host, ctx, "dusk.builtin.reverb", "mix", 0.8f, true);
    }
} };

// Sunset is an instrument, and its editor is the plug-in's own too.
const ScenarioRegistrar sunsetMidiLearn { Scenario {
    "gui.sunset_midi_learn", { "gui", "midi" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) -> std::optional<ScenarioResult>
    {
        if (! host.canEmbedPluginEditors())
            return ScenarioResult::skip ("requires a window the unit's editor can embed into");
        return runBuiltinMidiLearn (host, ctx, "dusk.builtin.synth", "filterCutoff", 0.25f, true);
    }
} };

// ------------------------------------------- MIDI Learn on a native host

// The manual promises "MIDI Learn last-touched parameter" for every native
// host, and the touch has to come from the plug-in side: a CLAP announces it on
// its output event queue, a VST3 through IComponentHandler::performEdit, an LV2
// through its UI's write function. Each fixture raises the real event, so what
// runs here is the host's own resolve path - the slot's last-touched tracker,
// the strip's precedence between hosts, and the transport bar's timer turning
// the next control moved into a binding that names the parameter.
struct NativeLearnSpec
{
    Format format;
    const char* fixture;
    const char* pluginId;
    // Deliberately not the plug-in's first parameter: a host that reports index
    // 0 for every touch would otherwise pass.
    const char* paramName;
};

int nativeParamIndex (ChannelStrip& strip, Format format, const std::string& name)
{
    const auto find = [&name] (const auto& slot)
    {
        for (int i = 0; i < slot.paramCount(); ++i)
            if (const auto* info = slot.paramInfo (i); info != nullptr && info->name == name)
                return i;
        return -1;
    };
    switch (format)
    {
        case Format::Clap:
           #if DUSKSTUDIO_HAS_NATIVE_CLAP
            return find (strip.getNativeClapSlot());
           #else
            break;
           #endif
        case Format::Lv2:
           #if DUSKSTUDIO_HAS_NATIVE_LV2
            return find (strip.getNativeLv2Slot());
           #else
            break;
           #endif
        case Format::Vst3:
           #if DUSKSTUDIO_HAS_NATIVE_VST3
            return find (strip.getNativeVst3Slot());
           #else
            break;
           #endif
    }
    (void) strip;
    return -1;
}

bool loadNativeSpec (StripHandle& handle, const NativeLearnSpec& spec,
                     const std::filesystem::path& file, std::string& errorOut)
{
    switch (spec.format)
    {
        case Format::Clap: return handle.loadNativeClap (file, spec.pluginId, errorOut);
        case Format::Lv2:  return handle.loadNativeLv2  (file, spec.pluginId, errorOut);
        case Format::Vst3: return handle.loadNativeVst3 (file, spec.pluginId, errorOut);
    }
    return false;
}

std::optional<ScenarioResult> runNativeMidiLearn (GuiHost& host, ScenarioContext& ctx,
                                                  const NativeLearnSpec& spec)
{
    // Static so the lambdas below can name them without a capture; MSVC
    // rejects an uncaptured block-scope constant even when it is not odr-used.
    static constexpr std::uint8_t kLearnStatus = 0xb4;   // CC, channel 5
    static constexpr std::uint8_t kLearnCc     = 22;
    static constexpr std::uint8_t kOtherCc     = 23;

    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& strip = engine.getChannelStrip (kStripIndex);

    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty()
        || session.midiLearnPending.load() >= 0)
        return ScenarioResult::skip ("requires stopped transport, no modal and no pending learn");
    if (session.track (kStripIndex).frozen.load())
        return ScenarioResult::skip ("requires an unfrozen track");
    if (engine.getMidiInputDevices().empty())
        return ScenarioResult::skip ("requires an enumerated MIDI input for injection");

    const auto fixture = ctx.fixture (spec.fixture);
    if (! fixture)
        return ScenarioResult::skip (std::string ("missing fixture: ") + spec.fixture);

    ctx.cleanup (host.preserveKeyboardFocus());
    auto* handle = readyStrip (host, ctx);
    if (handle == nullptr)
        return ScenarioResult::skip ("the console has no strip to drive");

    const bool hardwareInputs = engine.setHardwareMidiInputsEnabledForScenario (false);
    ctx.cleanup ([&engine, hardwareInputs] { engine.setHardwareMidiInputsEnabledForScenario (hardwareInputs); });
    const auto bindings = session.midiBindings.current();
    const auto capture  = session.midiLearnCapture.load();
    const auto mode     = session.track (kStripIndex).mode.load();
    ctx.cleanup ([&host, &session, handle, bindings, capture, mode]
    {
        drainModals (host);
        handle->closeEditor();
        handle->unloadNativePlugins();
        handle->refreshInsertButton();
        handle->restoreTrackMode (mode);
        session.midiBindings.publish (std::make_unique<std::vector<MidiBinding>> (bindings));
        session.midiLearnPending.store (-1);
        session.midiLearnCapture.store (capture);
    });

    session.midiBindings.publish (std::make_unique<std::vector<MidiBinding>>());
    // A MIDI track runs its insert every block whatever the input routing is,
    // which is what the CLAP fixture needs to get its announcement out.
    session.track (kStripIndex).mode.store ((int) Track::Mode::Midi);

    std::string error;
    if (! loadNativeSpec (*handle, spec, *fixture, error))
        return ScenarioResult::fail ("the fixture did not load: " + error);
    handle->refreshInsertButton();
    ctx.expect (strip.insertLastTouchedParamIndex() == -1,
                "a freshly loaded slot already reports a touched parameter");

    auto expected = std::make_shared<int> (-1);
    auto steps = std::make_shared<std::vector<Step>>();

    steps->push_back ({ 250, [&ctx, &host, &strip, handle, spec, expected]
    {
        *expected = nativeParamIndex (strip, spec.format, spec.paramName);
        if (! ctx.expect (*expected >= 0,
                          std::string ("the fixture exposes no parameter named ") + spec.paramName))
            return;

        if (spec.format == Format::Lv2)
        {
            // The LV2 touch is the plug-in's own UI announcing a property the
            // moment it comes up, so opening the editor is the gesture.
            if (! handle->openEditor())
            {
                dismissAlert (host);
                ctx.complete (ScenarioResult::skip (
                    "the LV2 fixture UI could not be embedded on this display"));
                return;
            }
            return;
        }

       #if DUSKSTUDIO_HAS_NATIVE_CLAP
        if (spec.format == Format::Clap)
        {
            auto& slot = strip.getNativeClapSlot();
            if (const auto* info = slot.paramInfo (*expected)) slot.setParamValue (info->id, 0.8);
        }
       #endif
       #if DUSKSTUDIO_HAS_NATIVE_VST3
        if (spec.format == Format::Vst3)
        {
            auto& slot = strip.getNativeVst3Slot();
            if (const auto* info = slot.paramInfo (*expected)) slot.setParamValue (info->id, 0.8);
        }
       #endif
    } });

    steps->push_back ({ 400, [&ctx, &host, &strip, handle, spec, expected]
    {
        ctx.expect (strip.insertLastTouchedParamIndex() == *expected,
                    std::string ("the host did not track ") + spec.paramName
                        + " as the last touched parameter");
        if (spec.format == Format::Lv2) handle->closeEditor();
        drainModals (host);
    } });

    steps->push_back ({ 250, [] {}, [&host] { return host.clickInsert (kStripIndex, true); },
                        "insert context menu unavailable", {}, kSettleBoundMs });
    steps->push_back ({ 0, [] {}, [&host] { return host.clickContextMenuItem ("MIDI Learn last-touched parameter"); },
                       "last-touched Learn action unavailable", {}, kSettleBoundMs });
    steps->push_back ({ 0, [] {}, [&host] { return host.clickContextMenuItem ("MIDI Learn (this track)..."); },
                       "track Learn action unavailable", {}, kSettleBoundMs });
    steps->push_back ({ 150, [&engine, &session, &ctx]
    {
        const auto pending = session.midiLearnPending.load();
        ctx.expect (pending >= 0 && unpackLearnTargetKind (pending) == MidiBindingTarget::TrackPluginParam
                    && unpackLearnTargetIndex (pending) == kStripIndex,
                    "Learn did not target this track's insert");
        dusk::MidiBuffer midi;
        const std::uint8_t cc[] = { kLearnStatus, kLearnCc, 96 };
        midi.addEvent (cc, 3, 0);
        engine.stageTestMidiInjection (0, std::move (midi));
    } });

    runSteps (ctx, steps, [&ctx, &engine, &session, expected]
    {
        ctx.waitUntil ([&session] { return session.midiLearnPending.load() < 0; }, 5000,
            [&ctx, &engine, &session, expected]
            {
                const auto& bound = session.midiBindings.current();
                const auto matches = [expected] (const MidiBinding& b)
                {
                    return b.channel == 5 && b.dataNumber == kLearnCc
                        && b.trigger == MidiBindingTrigger::CC
                        && b.target == MidiBindingTarget::TrackPluginParam
                        && b.targetIndex == kStripIndex && b.paramIndex == *expected;
                };
                if (! ctx.expect (std::any_of (bound.begin(), bound.end(), matches),
                                  "the captured CC did not bind the last-touched parameter"))
                {
                    ctx.complete (ctx.verdict());
                    return;
                }

                // Learn is one-shot: the next controller moved drives whatever
                // it is already bound to and writes nothing new.
                dusk::MidiBuffer midi;
                const std::uint8_t cc[] = { kLearnStatus, kOtherCc, 40 };
                midi.addEvent (cc, 3, 0);
                engine.stageTestMidiInjection (0, std::move (midi));
                ctx.later (500, [&ctx, &session]
                {
                    const auto& after = session.midiBindings.current();
                    ctx.expect (after.size() == 1
                                && ! std::any_of (after.begin(), after.end(),
                                                  [] (const MidiBinding& b)
                                                  { return b.dataNumber == kOtherCc; }),
                                "a second control re-armed Learn instead of being ignored");
                    ctx.complete (ctx.verdict());
                });
            }, "MIDI Learn did not consume the injected CC");
    });
    return std::nullopt;
}

const ScenarioRegistrar clapMidiLearn { Scenario {
    "gui.clap_midi_learn", { "gui", "midi", "plugins" }, Needs::Engine | Needs::Gui,
    { "param_touch.clap" }, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) -> std::optional<ScenarioResult>
    {
       #if ! DUSKSTUDIO_HAS_NATIVE_CLAP
        (void) host; (void) ctx;
        return ScenarioResult::skip ("built without native CLAP hosting");
       #else
        return runNativeMidiLearn (host, ctx, { Format::Clap, "param_touch.clap",
                                                "studio.dusk.test.param-touch", "Beta" });
       #endif
    }
} };

const ScenarioRegistrar lv2MidiLearn { Scenario {
    "gui.lv2_midi_learn", { "gui", "midi", "plugins", "lv2" }, Needs::Engine | Needs::Gui,
    { "file_state.lv2" }, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) -> std::optional<ScenarioResult>
    {
       #if ! DUSKSTUDIO_HAS_NATIVE_LV2
        (void) host; (void) ctx;
        return ScenarioResult::skip ("built without native LV2 hosting");
       #else
        // A patch property, which is how a JUCE-built LV2 exposes every one of
        // its parameters - the case the manual calls out by name.
        return runNativeMidiLearn (host, ctx, { Format::Lv2, "file_state.lv2",
                                                "urn:duskstudio:test:file-state", "mu" });
       #endif
    }
} };

const ScenarioRegistrar vst3MidiLearn { Scenario {
    "gui.vst3_midi_learn", { "gui", "midi", "plugins", "vst3" }, Needs::Engine | Needs::Gui,
    { "relayout.vst3" }, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) -> std::optional<ScenarioResult>
    {
       #if ! DUSKSTUDIO_HAS_NATIVE_VST3
        (void) host; (void) ctx;
        return ScenarioResult::skip ("built without native VST3 hosting");
       #else
        return runNativeMidiLearn (host, ctx, { Format::Vst3, "relayout.vst3", "",
                                                "Touch Report" });
       #endif
    }
} };

#if DUSKSTUDIO_HAS_MULTISAMPLE
// From the first strip's insert button to the soundfont browser, with `file` typed in as
// the name to open.
void pushSoundfontPath (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps, const std::filesystem::path& file)
{
    steps.push_back ({ 150, [] {}, [&host] { return host.clickInsert (0); },
                       "insert button did not receive a click", {}, kSettleBoundMs });
   #if DUSKSTUDIO_HAS_NATIVE_UI
    steps.push_back ({ 150, [&host, &ctx]
    {
        ctx.expect (! host.clickModalButton ("Soundfont (.sfz / .sf2 / .bank.xml)"),
                    "insert chooser retained the redundant Soundfont option");
        ctx.expect (host.clickModalButton ("SFZ Manager..."), "SFZ Manager did not open");
    }, [&host] { return ! host.modalStackEmpty(); }, "the insert chooser did not open", {}, kSettleBoundMs });
    steps.push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.sfzLibraryPointer (0, "local-folders", 0.5f, true), "local folder button press failed"); },
    [&host] { return host.sfzLibraryPointer (0, "local-folders", 0.5f, false); },
    "SFZ Manager did not offer local folders" });
    steps.push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.sfzLibraryPointer (0, "local-folders", 0.5f, false), "local folder button release failed"); } });
    steps.push_back ({ 0, [] {}, [&host] { return host.clickModalButton ("Open local file..."); },
                       "local library did not offer a file browser" });
   #else
    steps.push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Soundfont (.sfz / .sf2 / .bank.xml)"); },
                       "soundfont chooser did not open", {}, kSettleBoundMs });
   #endif
    steps.push_back ({ 150, [&host, &ctx, file]
    {
        expectBrowserInHome (host, ctx, "the soundfont browser");
        ctx.expect (host.focusFileName(), "soundfont filename entry was not available");
       #if defined (__APPLE__)
        host.pressPeerKey ("command + A", 'a');
       #else
        host.pressPeerKey ("ctrl + A", 'a');
       #endif
        for (const char ch : file.string())
            host.pressPeerKey (ch == ' ' ? "Space" : std::string (1, ch), ch);
    } });
}
#endif

std::optional<ScenarioResult> runSoundfontConversion (GuiHost& host, ScenarioContext& ctx,
                                                    bool replaceWithHardware = false)
{
   #if ! DUSKSTUDIO_HAS_MULTISAMPLE
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("built without multisample instruments");
   #else
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& track = session.track (0);
    auto& strip = engine.getChannelStrip (0);
    if (! engine.getTransport().isStopped()) return ScenarioResult::skip ("requires stopped transport");
    if (track.mode.load() == (int) Track::Mode::Midi || track.midiInputIndex.load() >= 0)
        return ScenarioResult::skip ("requires an audio track with no MIDI input");
    if (strip.getPluginSlot().isLoaded()) return ScenarioResult::skip ("requires an empty standard plugin slot");
    const auto originalDir = currentSessionDirectory (session);
    const auto originalStage = engine.getStage();
    const auto originalMode = track.mode.load();
    const auto originalMidiInput = track.midiInputIndex.load();
    const auto originalMonitor = track.inputMonitor.load();
    const auto rendering = std::make_shared<bool> (false);
    const auto restore = ctx.tempDir() / "restore.json";
    const auto soundfont = ctx.tempDir() / "Conversion fixture.sfz";
    const auto second = ctx.tempDir() / "Second program.sfz";
    const auto bank = ctx.tempDir() / "Conversion fixture.bank.xml";
    const auto skin = ctx.tempDir() / "Fixture GUI.xml";
    // A 20 by 40 PNG with two solid colour frames.
    static constexpr char filmstripPng[] =
        "iVBORw0KGgoAAAANSUhEUgAAABQAAAAoCAIAAABxU02MAAAAKklEQVR4nGMISKogGzGMah7VPK"
        "p5VPMAa96V5Eo2GtU8qnlU86jmAdYMAFTU+V5dLacGAAAAAElFTkSuQmCC";
    const auto pixels = dusk::base64::decode (filmstripPng, sizeof (filmstripPng) - 1);
    const std::string_view filmstrip (reinterpret_cast<const char*> (pixels.data()), pixels.size());
    if (! SessionSerializer::save (session, restore)
        || ! dusk::fs::writeStringToFile (soundfont, "<region> key=60 sample=*sine\n")
        || ! dusk::fs::writeStringToFile (second, "<region> key=64 sample=*sine\n")
        || ! dusk::fs::writeStringToFile (ctx.tempDir() / "Knob.png", filmstrip)
        || ! dusk::fs::writeStringToFile (skin, u8R"(<GUI w="600" h="180">
            <StaticImage x="0" y="0" w="124" h="180" image="Knob.png"/>
            <StaticText x="12" y="12" w="100" h="24" text="Tone 音色"/>
            <Knob x="40" y="40" w="44" h="44" image="Knob.png" frames="2" param="20"/>
            <Slider x="150" y="20" w="32" h="140" image_handle="Knob.png" param="21"/>
            <Slider x="210" y="20" w="32" h="140" image_bg="Knob.png" param="22"/>
            <OptionMenu x="280" y="40" w="160" h="28" param="23">
                <OptionItem name="Natural" value="0"/>
                <OptionItem name="Bright" value="1"/>
            </OptionMenu>
            </GUI>)")
        || ! dusk::fs::writeStringToFile (bank, R"(<AriaBank name="Conversion">
            <AriaProgram name="Sine" gui="Fixture GUI.xml">
                <AriaElement path="Conversion fixture.sfz"/>
            </AriaProgram>
            <AriaProgram name="Sine alias"><AriaElement path="./Conversion fixture.sfz"/></AriaProgram>
            <AriaProgram name="Second">
                <AriaElement path="Second program.sfz"/>
            </AriaProgram>
            </AriaBank>)"))
        return ScenarioResult::fail ("could not prepare the soundfont fixture");
    ctx.cleanup ([&host, &engine, &session, originalDir, originalStage, restore, rendering]
    {
        host.closeSfzLibrary (0);
        if (auto* component = host.strip (0)) component->closeEditor();
        drainModals (host);
        if (*rendering) { engine.setAssetRenderActive (false); *rendering = false; }
        host.openSession (restore);
        applySessionDirectory (session, originalDir);
        host.switchToStage (guiStage (originalStage));
    });
    if (readyStrip (host, ctx) == nullptr) return ScenarioResult::fail ("channel strip is unavailable");
    auto steps = std::make_shared<std::vector<Step>>();
    pushSoundfontPath (host, ctx, *steps, bank);
    steps->push_back ({ 200, [&host, &ctx, &engine, rendering, replaceWithHardware]
    {
        if (replaceWithHardware) { engine.setAssetRenderActive (true); *rendering = true; }
        ctx.expect (host.clickModalButton ("Open"), "Open did not accept the soundfont path");
    } });
    if (replaceWithHardware)
    {
        steps->push_back ({ 0, [&host, &ctx, &engine]
        {
            ctx.expect (engine.hasPendingMultisampleLoad (0), "the SFZ request was not pending before replacement");
            host.closeSfzLibrary (0);
        }, [&host]
        {
            const auto* component = host.strip (0);
            const auto label = component != nullptr ? component->insertLabel() : std::string {};
            return label.rfind ("Conversion fixture", 0) == 0 && label.find ("(loading)") != std::string::npos;
        }, "the pending soundfont was not labelled with its own name" });
        steps->push_back ({ 0, [&host, &ctx, &engine, &strip]
        {
            const double rate = engine.getCurrentSampleRate();
            const int block = engine.getCurrentBlockSize();
            auto* component = host.strip (0);
            if (! ctx.expect (component != nullptr && rate > 0.0 && block > 0, "no prepared strip to restore")) return;
            strip.resetPreparationForScenario();
            component->loadBuiltin ("no.such.unit");
            const bool pending = engine.hasPendingMultisampleLoad (0);
            engine.prepareForSelfTest (rate, block);
            ctx.expect (pending, "an unprepared strip cancelled the pending soundfont");
        }, [&host] { return ! host.sfzLibraryOpen (0) && host.modalStackEmpty(); },
            "closing SFZ Manager did not restore the strip controls" });
        steps->push_back ({ 0, [&host, &ctx]
        {
            ctx.expect (host.modalText().find ("channel strip not prepared") != std::string::npos,
                        "wrong reason for the refused pick: " + host.modalText());
            ctx.expect (host.clickModalButton ("OK"), "could not dismiss the refused pick");
        }, [&host] { return ! host.modalStackEmpty(); }, "the unprepared strip did not refuse the pick" });
        steps->push_back ({ 0, [&host, &ctx]
        { ctx.expect (host.clickInsert (0), "the pending SFZ load blocked the insert chooser"); },
        [&host] { return host.modalStackEmpty(); }, "the refused pick left an alert up" });
        steps->push_back ({ 0, [&host, &ctx]
        { ctx.expect (host.clickModalButton ("Hardware Insert"), "the insert chooser did not offer hardware"); },
        [&host] { return ! host.modalStackEmpty(); }, "the insert chooser did not open" });
        steps->push_back ({ 0, [&ctx, &engine, &strip, rendering]
        {
            ctx.expect (strip.insertMode.load() == ChannelStrip::kInsertHardware,
                        "the hardware selection did not change the insert mode");
            engine.setAssetRenderActive (false); *rendering = false;
        } });
        steps->push_back ({ 0, [&ctx, &track, &strip, originalMode, originalMidiInput, originalMonitor]
        {
            ctx.expect (strip.insertMode.load() == ChannelStrip::kInsertHardware,
                        "the cancelled SFZ completion replaced the hardware insert");
            ctx.expect (! strip.isNativeMultisampleLoaded() && track.nativeMultisamplePath.isEmpty()
                        && ! track.nativeMultisampleLocator,
                        "the cancelled SFZ completion installed its instrument");
            ctx.expect (track.mode.load() == originalMode && track.midiInputIndex.load() == originalMidiInput
                        && track.inputMonitor.load() == originalMonitor,
                        "the cancelled SFZ completion converted the audio track to MIDI");
        }, [&engine]
        {
            engine.serviceMultisampleLoads();
            return ! engine.hasPendingMultisampleLoads();
        }, "the superseded SFZ worker request did not drain" });
        runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
        return std::nullopt;
    }
    steps->push_back ({ 0, [&ctx, &engine, &track, &strip, soundfont]
    {
        ctx.expect (strip.isNativeMultisampleLoaded(), "soundfont was not loaded");
        ctx.expect (! strip.nativeMultisampleReloadFailed(), "soundfont reported a load failure");
        ctx.expect (strip.getNativeMultisampleSlot().getLoadedSoundfontPath() == soundfont.string(),
                    "loaded soundfont path differs from the chosen file");
        ctx.expect (track.nativeMultisamplePath.toStdString() == soundfont.string(),
                    "session did not retain the soundfont path");
        ctx.expect (track.mode.load() == (int) Track::Mode::Midi, "audio track did not convert to MIDI");
        ctx.expect (engine.getVirtualKeyboardInputIndex() >= 0
                    && track.midiInputIndex.load() == engine.getVirtualKeyboardInputIndex(),
                    "converted track did not select the virtual keyboard");
        ctx.expect (track.inputMonitor.load(), "converted track did not enable input monitoring");
    }, [&strip] { return strip.isNativeMultisampleLoaded() || strip.nativeMultisampleReloadFailed(); },
    "the chosen soundfont did not finish loading" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.panelShown ("console") == 1, "opening the Soundfont editor hid the console");
        ctx.expect (host.consoleCover() > 0.0f, "the console is visible without the Soundfont modal dim");
    }, [&host]
    {
        const auto* component = host.strip (0);
        return component != nullptr && component->hasOpenEditor() && host.panelShown ("soundfont-editor") == 1;
    }, "the chosen soundfont did not open its native editor" });
    steps->push_back ({ 0, [] {}, [&host] { return host.panelDrag ("soundfont-editor", "cc:20", 28); },
                       "ARIA filmstrip knob did not accept a drag" });
    steps->push_back ({ 0, [] {}, [&strip]
    {
        const auto* instance = strip.getNativeMultisampleSlot().getInstance();
        return instance != nullptr && instance->getHDCC (20) > 0.5f;
    }, "ARIA filmstrip knob did not set its extended CC" });
    if (const auto* dir = std::getenv ("DUSKSTUDIO_SCENARIO_CAPTURE_DIR"); dir != nullptr && *dir != '\0')
        steps->push_back ({ 0, [&host, &ctx, path = std::filesystem::path (dir) / "aria-skin.ppm"]
        {
            ctx.expect (host.capturePanel ("soundfont-editor", path), "could not capture the ARIA controls");
        } });
    steps->push_back ({ 0, [] {}, [&host] { return host.panelClick ("soundfont-editor", "program"); },
                       "ARIA Program switcher did not open" });
    steps->push_back ({ 0, [&engine, rendering]
    {
        engine.setAssetRenderActive (true);
        *rendering = true;
    } });
    steps->push_back ({ 0, [] {}, [&host] { return host.panelClick ("soundfont-editor", "program:1"); },
                       "ARIA Program switcher did not offer the other instrument" });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (! host.panelClick ("soundfont-editor", "program"),
                    "the pending program change still offered a Program target");
        if (auto* component = host.strip (0))
        {
            component->closeEditor();
            ctx.expect (component->openEditor(), "Soundfont did not reopen during the pending program change");
        }
    }, [&engine] { return engine.hasPendingMultisampleLoad (0); }, "the program change did not queue" });
    steps->push_back ({ 0, [&host, &ctx, &engine, rendering]
    {
        ctx.expect (! host.panelClick ("soundfont-editor", "browse")
                    && ! host.panelClick ("soundfont-editor", "clear")
                    && ! host.panelClick ("soundfont-editor", "program"),
                    "reopening Soundfont enabled controls during its own pending replacement");
        engine.setAssetRenderActive (false);
        *rendering = false;
    }, [&host] { return host.panelFrames ("soundfont-editor").value_or (0) >= 2; },
       "the reopened Soundfont editor did not draw" });
    steps->push_back ({ 0, [&host, &ctx, &strip]
    {
        const auto* instance = strip.getNativeMultisampleSlot().getInstance();
        ctx.expect (instance != nullptr && instance->getHDCC (20) > 0.5f,
                    "changing programs lost the Soundfont controls");
        ctx.expect (host.panelShown ("console") == 1 && host.consoleCover() > 0.0f,
                    "the Soundfont program change lost the dimmed console");
    }, [&host, &strip, second]
    {
        return strip.getNativeMultisampleSlot().getLoadedSoundfontPath() == second.u8string()
            && host.panelShown ("soundfont-editor") == 1
            && host.panelFrames ("soundfont-editor").value_or (0) >= 2;
    }, "the ARIA program did not load and reopen the native editor", {}, kSettleBoundMs });
    steps->push_back ({ 0, [] {}, [&host] { return host.panelClick ("soundfont-editor", "program"); },
                       "the unskinned program lost its Program switcher", {}, kSettleBoundMs });
    steps->push_back ({ 0, [] {}, [&host] { return host.panelClick ("soundfont-editor", "program:0"); },
                       "the unskinned program could not select the original instrument", {}, kSettleBoundMs });
    steps->push_back ({ 0, [] {}, [&host, &strip, soundfont]
    {
        return strip.getNativeMultisampleSlot().getLoadedSoundfontPath() == soundfont.u8string()
            && host.panelShown ("soundfont-editor") == 1;
    }, "the original ARIA program did not reopen", {}, kSettleBoundMs });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar soundfontConversion { Scenario {
    "gui.soundfont_conversion", { "gui", "plugins", "midi" }, Needs::Engine | Needs::Gui,
    {}, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runSoundfontConversion (host, ctx); }
} };

const ScenarioRegistrar soundfontInsertSuperseded { Scenario {
    "gui.soundfont_insert_superseded", { "gui", "plugins", "midi", "multisample" }, Needs::Engine | Needs::Gui,
    {}, {}, 20000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runSoundfontConversion (host, ctx, true); }
} };

// What fails to load says so over the whole window, whichever strip or lane asked for it and
// whichever stage is showing: a unit on a channel strip, a soundfont and a bank opened from
// the browser, and a unit on an aux lane while the AUX stage is not up.
std::optional<ScenarioResult> runLoadFailureAlerts (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    if (engine.getChannelStrip (0).getPluginSlot().isLoaded())
        return ScenarioResult::skip ("requires an empty standard plugin slot");
    const auto originalDir = currentSessionDirectory (session);
    const auto originalStage = engine.getStage();
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore)) return ScenarioResult::fail ("could not save the session");
    ctx.cleanup ([&host, &session, originalDir, originalStage, restore]
    {
        host.closeSfzLibrary (0);
        drainModals (host);
        host.openSession (restore);
        applySessionDirectory (session, originalDir);
        host.switchToStage (guiStage (originalStage));
    });
    auto* strip = readyStrip (host, ctx);
    if (strip == nullptr) return ScenarioResult::fail ("channel strip is unavailable");

    auto steps = std::make_shared<std::vector<Step>>();
    const auto expectAlert = [&host, &ctx, steps] (std::string what, std::string text)
    {
        steps->push_back ({ 0, [&host, &ctx, what, text]
        {
            ctx.expect (host.modalText() == text, what + " raised '" + host.modalText() + "'");
            ctx.expect (host.modalBodyOnTop(), what + " raised an alert the window does not show");
            ctx.expect (host.clickModalButton ("OK"), what + " raised an alert whose OK took no click");
        }, [&host] { return host.fileBrowserPanels() == 0 && ! host.modalStackEmpty(); }, what + " raised no alert" });
        steps->push_back ({ 0, [] {}, [&host] { return host.modalStackEmpty(); }, "OK left an alert up after " + what });
    };
    const std::string unknownUnit = "Couldn't load built-in unit\nno.such.unit:\nbuilt-in unit: no built-in unit with id 'no.such.unit'";

    steps->push_back ({ 0, [strip] { strip->loadBuiltin ("no.such.unit"); } });
    expectAlert ("a unit missing on a strip", unknownUnit);
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    for (const auto& [name, text] : { std::pair { "Broken.sf2", "Couldn't load soundfont\ncreate: Not a RIFF file" },
                                      std::pair { "Empty.bank.xml", "Bank load failed\nBank manifest had no programs." } })
    {
        const auto file = ctx.tempDir() / name;
        if (! dusk::fs::writeStringToFile (file, "neither a soundfont nor a bank\n"))
            return ScenarioResult::fail ("could not write the files that do not load");
        pushSoundfontPath (host, ctx, *steps, file);
        steps->push_back ({ 200, [] {}, [&host] { return host.clickModalButton ("Open"); },
                            "Open did not accept the soundfont path", {}, kSettleBoundMs });
        expectAlert (name, text);
        steps->push_back ({ 0, [&host] { host.closeSfzLibrary (0); } });
    }
   #endif
    steps->push_back ({ 0, [&host] { host.switchToStage (GuiHost::Stage::Aux); } });
    steps->push_back ({ 0, [&host, &ctx]
    {
        host.switchToStage (GuiHost::Stage::Mixing);
        ctx.expect (! host.auxLane (0)->loadBuiltin (0, "no.such.unit"), "the aux lane loaded a unit that does not exist");
    }, [&host] { return host.auxLane (0) != nullptr; }, "the AUX stage did not come up" });
    expectAlert ("a unit missing on an aux lane", unknownUnit);

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar loadFailureAlerts { Scenario {
    "gui.load_failures_show_an_alert", { "gui", "plugins", "messages" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runLoadFailureAlerts (host, ctx); }
} };

void pushBrowseFromPicker (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps,
                           const std::filesystem::path& fixture)
{
    steps.push_back ({ 150, [] {}, [&host] { return host.panelClick ("plugin-picker", "browse"); },
                       "picker did not offer Browse file", {}, kSettleBoundMs });
    steps.push_back ({ 150, [&host, &ctx, fixture]
    {
        ctx.expect (host.focusFileName(), "file browser filename entry was not available");
        typeReplacing (host, fixture.string());
    } });
    steps.push_back ({ 200, [] {}, [&host] { return host.clickModalButton ("Open"); },
                       "Open did not accept the fixture path", {}, kSettleBoundMs });
}

void pushPluginBrowse (GuiHost& host, ScenarioContext& ctx, std::vector<Step>& steps,
                       const std::filesystem::path& fixture)
{
    steps.push_back ({ 150, [] {}, [&host] { return host.clickInsert (0); },
                       "insert button did not receive a click", {}, kSettleBoundMs });
    steps.push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Plugin (VST3 / CLAP / LV2 / AU)"); },
                       "insert chooser did not open", {}, kSettleBoundMs });
    pushBrowseFromPicker (host, ctx, steps, fixture);
}

std::optional<ScenarioResult> runPluginBrowseFile (GuiHost& host, ScenarioContext& ctx)
{
    const auto fixture = ctx.fixture ("relayout.vst3");
    if (! fixture) return ScenarioResult::skip ("requires the VST3 fixture");
    auto& engine = ctx.engine();
    if (! engine.getTransport().isStopped()) return ScenarioResult::skip ("requires stopped transport");
    auto& session = ctx.session();
    auto& channel = engine.getChannelStrip (0);
    auto& slot = channel.getPluginSlot();
    if (slot.isLoaded() || channel.isNativeVst3Loaded())
        return ScenarioResult::skip ("requires an empty plugin slot");
    const auto originalDir = currentSessionDirectory (session);
    const auto originalStage = engine.getStage();
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    ctx.cleanup ([&host, &session, originalDir, originalStage, restore]
    {
        if (auto* strip = host.strip (0)) strip->closeEditor();
        drainModals (host);
        host.openSession (restore);
        applySessionDirectory (session, originalDir);
        host.switchToStage (guiStage (originalStage));
    });
    if (readyStrip (host, ctx) == nullptr) return ScenarioResult::fail ("channel strip is unavailable");
    auto steps = std::make_shared<std::vector<Step>>();
    pushPluginBrowse (host, ctx, *steps, *fixture);
    steps->push_back ({ 1200, [&host, &ctx, &slot, &channel, fixture]
    {
        ctx.expect (channel.isNativeVst3Loaded(), "Browse file did not load the VST3 through the native host");
        ctx.expect (! slot.isLoaded(), "Browse file loaded the VST3 into the standard host");
       #if DUSKSTUDIO_HAS_NATIVE_VST3
        const auto& native = channel.getNativeVst3Slot();
        ctx.expect (std::filesystem::u8path (native.getPath()).filename() == fixture->filename()
                        && ! native.getPluginId().empty(),
                    "Browse file loaded a different plugin");
        ctx.expect (! native.isLoadedInstrument(), "effect Browse loaded an instrument");
       #endif
        ctx.expect (! host.focusFileName(), "file browser remained open after accepting the path");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar pluginBrowseFile { Scenario {
    "gui.plugin_browse_file", { "gui", "plugins" }, Needs::Engine | Needs::Gui,
    { "relayout.vst3" }, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runPluginBrowseFile (host, ctx); }
} };

std::optional<ScenarioResult> runPluginPicker (GuiHost& host, ScenarioContext& ctx)
{
    const auto fixture = ctx.fixture ("multi_bus.clap");
    const auto descriptions = ctx.engine().getPluginManager().getClapEffectDescriptions();
    if (! fixture || std::none_of (descriptions.begin(), descriptions.end(), [] (const auto& row)
        { return row.name == "Picker Alpha"; }))
        return ScenarioResult::skip ("requires the seeded plugin-picker cache");
    auto& session = ctx.session();
    auto& engine = ctx.engine();
    const auto originalDir = currentSessionDirectory (session);
    const auto originalStage = engine.getStage();
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    ctx.cleanup ([&host, &session, originalDir, originalStage, restore]
    {
        drainModals (host);
        if (auto* strip = host.strip (0)) { strip->closeEditor(); strip->unloadNativePlugins(); }
        host.openSession (restore);
        applySessionDirectory (session, originalDir);
        host.switchToStage (guiStage (originalStage));
    });
   #if defined (__linux__)
    // tests/gui_plugin_picker.sh seeds the broken bundles on Linux.
    const auto offline = ctx.tempDir() / "offline.json";
    auto seed = dusk::json::Json::parse (dusk::fs::loadFileAsString (restore));
    for (std::size_t index = 0; index < 3; ++index)
    {
        seed["tracks"][index]["native_au_identifier"] = "aufx:Test:Dusk";
        seed["tracks"][index]["native_au_state"] = "QUJD";
    }
    if (! dusk::fs::writeStringToFile (offline, seed.dump()) || ! host.openSession (offline))
        return ScenarioResult::fail ("could not open the session with offline Audio Units");
   #endif
    if (readyStrip (host, ctx) == nullptr) return ScenarioResult::fail ("channel strip is unavailable");
    auto steps = std::make_shared<std::vector<Step>>();
    const auto filter = [&host, steps] (const std::string& value) { pushPickerFilter (host, *steps, value); };
   #if defined (__linux__)
    const auto badPick = [&] (int index, std::string format, std::string row)
    {
        steps->push_back ({ 150, [&session, &ctx, index]
        {
            ctx.expect (session.track (index).nativeAuStateBase64 == "QUJD", "the offline Audio Unit was lost before the pick");
        }, [&host, index] { return host.clickInsert (index); }, "the insert did not take the click", {}, kSettleBoundMs });
        steps->push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Plugin (VST3 / CLAP / LV2 / AU)"); },
                            "insert chooser did not open", {}, kSettleBoundMs });
        filter ("Broken " + format);
        steps->push_back ({ 150, [] {}, [&host, row] { return host.clickPickerRow (row); },
                            "missing row for " + row, {}, kSettleBoundMs });
        steps->push_back ({ 0, [&host, &ctx, &session, index, format]
        {
            ctx.expect (host.modalText().find ("Couldn't load " + format + " plugin") == 0,
                        "wrong load failure alert for " + format);
            ctx.expect (host.clickModalButton ("OK"), "could not dismiss the error for " + format);
            const auto saved = ctx.tempDir() / "after-pick.json";
            if (! ctx.expect (SessionSerializer::save (session, saved), "could not save after the pick")) return;
            const auto model = dusk::json::Json::parse (dusk::fs::loadFileAsString (saved));
            ctx.expect (session.track (index).nativeAuStateBase64.empty()
                        && ! model.at ("tracks").at (static_cast<std::size_t> (index)).contains ("native_au_identifier"),
                        "failed " + format + " pick left an Audio Unit on the track");
        }, [&host] { return ! host.modalText().empty(); }, "no load failure alert for " + format });
        steps->push_back ({ 0, [] {}, [&host] { return host.modalStackEmpty(); }, "OK left an alert up after " + format });
    };
    badPick (0, "CLAP", "Broken CLAP  (CLAP)");
    #if DUSKSTUDIO_HAS_NATIVE_LV2
    badPick (1, "LV2", "Broken LV2  (LV2-Native)");
    #endif
    #if DUSKSTUDIO_HAS_NATIVE_VST3
    badPick (2, "VST3", "Broken VST3  (VST3-Native)");
    #endif
    #if DUSKSTUDIO_HAS_NATIVE_LV2
    const auto lv2 = ctx.fixture ("file_state.lv2");
    if (! lv2) return ScenarioResult::fail ("missing LV2 picker fixture");
    steps->push_back ({ 0, [&host, &ctx, offline]
    {
        ctx.expect (host.openSession (offline), "could not reopen the offline Audio Unit");
        host.switchToStage (GuiHost::Stage::Mixing);
    } });
    pushPluginBrowse (host, ctx, *steps, *lv2);
    steps->push_back ({ 1200, [&host, &ctx, &session, offline]
    {
        ctx.expect (session.track (0).nativeAuStateBase64.empty(), "a standard pick kept the Audio Unit");
        const auto saved = ctx.tempDir() / "after-browse.json";
        if (! ctx.expect (SessionSerializer::save (session, saved), "could not save after Browse file")) return;
        const auto model = dusk::json::Json::parse (dusk::fs::loadFileAsString (saved));
        ctx.expect (! model.at ("tracks").at (0).contains ("native_au_identifier"),
                    "the old Audio Unit is still in the saved session after Browse file");
        if (auto* strip = host.strip (0)) strip->closeEditor();
        drainModals (host);
        ctx.expect (host.openSession (offline), "could not return to the offline Audio Unit");
        host.switchToStage (GuiHost::Stage::Mixing);
    }, [&engine] { return engine.getChannelStrip (0).getPluginSlot().isLoaded(); },
        "Browse file did not load the LV2 into the standard host", {}, kSettleBoundMs });
    #endif
   #endif
    steps->push_back ({ 150, [] {}, [&host] { return host.clickInsert (0); },
                        "insert button did not receive a click", {}, kSettleBoundMs });
    steps->push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Plugin (VST3 / CLAP / LV2 / AU)"); },
                        "insert chooser did not open", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&host, &ctx]
    {
        const auto headers = host.pickerRows (true);
        ctx.expect (! headers.empty() && headers.front() == "BUILT-IN", "built-in group was not first");
    }, [&host] { return ! host.pickerRows (true).empty(); }, "the chooser opened no picker" });
    filter ("picker");
    steps->push_back ({ 150, [&host, &ctx]
    {
        ctx.expect (host.pickerRows (true) == std::vector<std::string> { "SCENARIO MAKER A", "SCENARIO MAKER B" },
                    "manufacturer headings did not group the matching plugins");
       #if DUSKSTUDIO_HAS_NATIVE_LV2
        static constexpr const char* betaRow = "Picker Beta  (LV2-Native)";
       #else
        static constexpr const char* betaRow = "Picker Beta  (CLAP)";
       #endif
        ctx.expect (host.pickerRows (false) == std::vector<std::string> { "Picker Alpha  (CLAP)", betaRow },
                    "filtered plugin rows omitted names or format labels");
    } });
    filter ("pIcKeR aLpHa");
    steps->push_back ({ 150, [&host, &ctx]
    {
        ctx.expect (host.pickerRows (false) == std::vector<std::string> { "Picker Alpha  (CLAP)" },
                    "name filter was not case insensitive");
    } });
    filter ("no-such-picker-plugin");
    steps->push_back ({ 150, [&host, &ctx]
    {
        ctx.expect (host.pickerRows (true).empty() && host.pickerRows (false).empty(),
                    "unmatched filter retained rows or empty groups");
    } });
    filter ("picker");
    steps->push_back ({ 150, [] {}, [&host] { return host.panelClick ("plugin-picker", "group"); },
                        "grouping button was missing", {}, kSettleBoundMs });
    steps->push_back ({ 150, [&host, &ctx]
    {
        ctx.expect (host.pickerRows (true) == std::vector<std::string> { "DELAY", "EQ" },
                    "type grouping did not use plugin categories");
    } });
    filter ("");
    steps->push_back ({ 150, [&host, &ctx]
    {
        const auto headers = host.pickerRows (true);
        ctx.expect (! headers.empty() && headers.front() == "BUILT-IN", "type grouping displaced built-in units");
    } });
    // While the filter types, a key that reaches the shell's body is the filter's: L
    // toggles no loop, and Escape leaves the picker up.
    const bool loopWas = engine.getTransport().isLoopEnabled();
    steps->push_back ({ 150, [&host, &ctx]
    { ctx.expect (host.pressPeerKey ("L", 'l'), "the picker did not take L"); } });
    steps->push_back ({ 150, [&host, &ctx, &engine, loopWas]
    {
        ctx.expect (engine.getTransport().isLoopEnabled() == loopWas, "L typed in the filter toggled the loop");
        ctx.expect (host.pressPeerKey ("escape"), "the picker did not take Escape");
    } });
    steps->push_back ({ 300, [&host, &ctx]
    { ctx.expect (! host.modalStackEmpty() && ! host.pickerRows (true).empty(), "Escape in the filter closed the picker"); } });
    filter ("Picker Alpha");
    steps->push_back ({ 150, [] {}, [&host] { return host.clickPickerRow ("Picker Alpha  (CLAP)"); },
                        "plugin row did not receive a click", {}, kSettleBoundMs });
    steps->push_back ({ 500, [&host, &ctx, &engine, &session, fixture]
    {
        ctx.expect (host.pickerRows (true).empty() && host.pickerRows (false).empty(),
                    "picking a plugin did not dismiss the picker");
        ctx.expect (engine.getChannelStrip (0).isNativeClapLoaded(), "picker did not load the native CLAP instance");
        ctx.expect (session.track (0).nativeClapPath == fixture->u8string()
                    && session.track (0).nativeClapPluginId == "studio.dusk.test.multi-bus",
                    "the picked plugin identity was not saved to the track");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar pluginPicker { Scenario {
    "gui.plugin_picker_filter_and_load", { "gui", "plugins" }, Needs::Engine | Needs::Gui,
   #if defined (__linux__) && DUSKSTUDIO_HAS_NATIVE_LV2
    { "multi_bus.clap", "file_state.lv2" },
   #else
    { "multi_bus.clap" },
   #endif
    {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runPluginPicker (host, ctx); }
} };

#if DUSKSTUDIO_HAS_MULTISAMPLE
// Register before the cleanup that cancels the request. The slot is free
// immediately, but a subsequent render also needs the worker to be idle.
void drainSoundfontsOnCleanup (ScenarioContext& ctx)
{
    ctx.cleanupOnceSettled ([&engine = ctx.engine()]
    {
        engine.serviceMultisampleLoads();
        return ! engine.hasPendingMultisampleLoads();
    }, kSettleBoundMs, "the cancelled soundfont request did not drain");
}
#endif

ScenarioResult runHardwareInsertOverOffline (GuiHost& host, ScenarioContext& ctx)
{
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    const double rate = engine.getCurrentSampleRate();
    const int block = engine.getCurrentBlockSize();
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    const auto offline = ctx.tempDir() / "offline.json";
    const auto saved = ctx.tempDir() / "hardware.json";
    if (rate <= 0.0 || block <= 0 || ! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not preserve the original session and audio settings");
    keepStage (host, ctx);
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    drainSoundfontsOnCleanup (ctx);
   #endif
    ctx.cleanup ([&host, &engine, &session, originalDir, restore, rate, block]
    {
        drainModals (host);
        reopenSavedSession (host, restore);
        engine.prepareForSelfTest (rate, block);
        applySessionDirectory (session, originalDir);
    });

    auto seed = dusk::json::Json::parse (fileBytes (restore));
    seed["tracks"][0]["builtin_id"] = "dusk.builtin.reverb";
    seed["aux_lanes"][0]["plugin_slots"][0]["builtin_id"] = "dusk.builtin.reverb";
    seed["tracks"][2]["builtin_id"] = "dusk.builtin.utility";
    seed["tracks"][2]["hardware_insert"]["selection"] = "hardware";
    seed["tracks"][2]["hardware_insert"]["enabled"] = true;
   #if DUSKSTUDIO_HAS_NATIVE_VST3
    const auto effect = ctx.fixture ("relayout.vst3");
    if (! effect) return ScenarioResult::fail ("the VST3 effect fixture is missing");
    seed["tracks"][3]["native_vst3_path"] = effect->u8string();
    auto& vst = engine.getChannelStrip (3);
    vst.resetPreparationForScenario();
   #endif
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    const auto sfz = ctx.tempDir() / "restore.sfz";
    if (! dusk::fs::writeStringToFile (sfz, "<region> key=60 sample=*sine\n"))
        return ScenarioResult::fail ("could not write the saved soundfont");
    seed["tracks"][4]["track_mode"] = (int) Track::Mode::Midi;
    seed["tracks"][4]["native_multisample_path"] = sfz.u8string();
   #endif
   #if ! DUSKSTUDIO_HAS_NATIVE_LV2 || ! DUSKSTUDIO_HAS_NATIVE_AU
    static constexpr int kPairs = 2;
    for (auto* slot : { &seed["tracks"][1], &seed["aux_lanes"][1]["plugin_slots"][0] })
    {
       #if ! DUSKSTUDIO_HAS_NATIVE_LV2
        (*slot)["native_lv2_path"] = "/missing/effect.lv2";
        (*slot)["native_lv2_state"] = "QUJD";
       #else
        (*slot)["native_au_identifier"] = "aufx:Test:Dusk";
        (*slot)["native_au_state"] = "QUJD";
       #endif
    }
   #else
    static constexpr int kPairs = 1;
   #endif
    auto& strip = engine.getChannelStrip (0);
    auto& lane = engine.getAuxLaneStrip (0);
    auto& audio = engine.getChannelStrip (2);
    audio.resetPreparationForScenario();
    strip.resetPreparationForScenario();
    lane.resetPreparationForScenario();
    if (! dusk::fs::writeStringToFile (offline, seed.dump()) || ! host.openSession (offline)
        || ! strip.hasPendingBuiltinRestore() || ! lane.hasPendingBuiltinRestore (0))
        return ScenarioResult::fail ("the session did not queue both built-ins before audio started");
   #if ! DUSKSTUDIO_HAS_NATIVE_LV2
    ctx.expect (session.track (1).nativeLv2StateBase64 == "QUJD" && session.auxLane (1).nativeLv2StateBase64[0] == "QUJD",
                "the session did not carry both LV2 settings");
   #elif ! DUSKSTUDIO_HAS_NATIVE_AU
    ctx.expect (session.track (1).nativeAuStateBase64 == "QUJD" && session.auxLane (1).nativeAuStateBase64[0] == "QUJD",
                "the session did not carry both Audio Unit settings");
   #endif

    host.switchToStage (GuiHost::Stage::Recording);
    auto* third = host.strip (2);
    if (third == nullptr || ! audio.hasPendingBuiltinRestore() || audio.insertMode.load() != ChannelStrip::kInsertHardware)
        return ScenarioResult::fail ("hardware did not reopen over the queued Utility");
    third->restoreTrackMode ((int) Track::Mode::Midi);
    ctx.expect (session.track (2).mode.load() == (int) Track::Mode::Midi && ! audio.hasPendingBuiltinRestore(),
                "switching to MIDI kept the queued Utility");
   #if DUSKSTUDIO_HAS_NATIVE_VST3
    auto* fourth = host.strip (3);
    if (fourth == nullptr || ! vst.hasPendingNativeVst3Restore())
        return ScenarioResult::fail ("the session did not queue the VST3");
    fourth->restoreTrackMode ((int) Track::Mode::Midi);
    ctx.expect (session.track (3).mode.load() == (int) Track::Mode::Mono && vst.hasPendingNativeVst3Restore(),
                "switching to MIDI did not wait for the VST3 restore");
    ctx.expect (host.modalText().rfind ("Insert still loading", 0) == 0, "no VST3 restore warning");
    dismissAlert (host);
   #endif
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    auto* fifth = host.strip (4);
    if (fifth == nullptr || ! engine.hasPendingMultisampleLoad (4))
        return ScenarioResult::fail ("the session did not queue the soundfont");
    fifth->restoreTrackMode ((int) Track::Mode::Mono);
    ctx.expect (session.track (4).mode.load() == (int) Track::Mode::Midi && engine.hasPendingMultisampleLoad (4),
                "switching to Mono did not wait for the soundfont restore");
    ctx.expect (host.modalText().rfind ("Insert still loading", 0) == 0, "no soundfont restore warning");
    dismissAlert (host);
   #endif
    for (int i = 0; i < kPairs; ++i)
    {
        auto* component = host.strip (i);
        if (component == nullptr || ! component->openHardwareInsert())
            return ScenarioResult::fail ("the hardware insert panel did not open");
        host.closeTopModal();
        ctx.expect (engine.getChannelStrip (i).insertMode.load() == ChannelStrip::kInsertHardware,
                    "the track did not switch to hardware");
    }
    host.switchToStage (GuiHost::Stage::Aux);
    for (int i = 0; i < kPairs; ++i)
    {
        auto* component = host.auxLane (i);
        if (component == nullptr) return ScenarioResult::fail ("aux lane unavailable");
        component->openHardwareInsert (0);
        ctx.expect (engine.getAuxLaneStrip (i).insertMode[0].load() == AuxLaneStrip::kInsertHardware,
                    "the aux slot did not switch to hardware");
    }
    ctx.expect (! strip.hasPendingBuiltinRestore(), "hardware kept the pending track built-in");
    ctx.expect (! lane.hasPendingBuiltinRestore (0), "hardware kept the pending aux built-in");
    if (! engine.publishPluginStateForSave() || ! SessionSerializer::save (session, saved))
        return ScenarioResult::fail ("could not save the hardware inserts");
    const auto result = dusk::json::Json::parse (fileBytes (saved));
    const auto keptPlugin = [] (const dusk::json::Json& slot)
    {
        return slot.contains ("builtin_id") || slot.contains ("native_lv2_path") || slot.contains ("native_au_identifier");
    };
    for (std::size_t i = 0; i < kPairs; ++i)
    {
        ctx.expect (! keptPlugin (result["tracks"][i]), "hardware kept a saved plug-in on track " + std::to_string (i + 1));
        ctx.expect (! keptPlugin (result["aux_lanes"][i]["plugin_slots"][0]),
                    "hardware kept a saved plug-in on aux " + std::to_string (i + 1));
    }
    ctx.expect (! keptPlugin (result["tracks"][2]), "saving MIDI before audio started kept Utility");
   #if DUSKSTUDIO_HAS_NATIVE_VST3
    ctx.expect (result["tracks"][3].value ("native_vst3_path", "") == effect->u8string(), "Save lost the queued VST3");
   #endif
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    ctx.expect (result["tracks"][4].value ("native_multisample_path", "") == sfz.u8string(), "Save lost the queued soundfont");
   #endif
    engine.prepareForSelfTest (rate, block);
    ctx.expect (! audio.isBuiltinLoaded(), "starting audio brought Utility back on the MIDI track");
    return ctx.verdict();
}

const ScenarioRegistrar hardwareInsertOverOffline { Scenario {
    "gui.hardware_insert_over_offline", { "gui", "plugins", "hardware", "aux" }, Needs::Engine | Needs::Gui,
   #if DUSKSTUDIO_HAS_NATIVE_VST3
    { "relayout.vst3" },
   #else
    {},
   #endif
    {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runHardwareInsertOverOffline (host, ctx); }
} };

std::optional<ScenarioResult> runHardwareInsertOverUtility (GuiHost& host, ScenarioContext& ctx)
{
    static constexpr const char* kUnit = "dusk.builtin.utility";
    const auto instrument = ctx.fixture ("panic_probe.vst3");
    if (! instrument) return ScenarioResult::fail ("the instrument fixture is missing");
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& strip = engine.getChannelStrip (0);
    auto& lane = engine.getAuxLaneStrip (0);
    auto& trackHw = session.track (0).hardwareInsert;
    auto& auxHw = session.auxLane (0).hardwareInserts[0];
    const int originalLane = host.activeAuxLane();
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not preserve the original session");
    keepStage (host, ctx);
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    drainSoundfontsOnCleanup (ctx);
   #endif
    ctx.cleanup ([&host, &session, originalDir, originalLane, restore]
    {
        host.closeBuiltin (0);
        drainModals (host);
        if (originalLane >= 0 && host.activeAuxLane() != originalLane)
        {
            host.switchToStage (GuiHost::Stage::Aux);
            host.clickAuxSelector (originalLane);
        }
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
    });
    const auto roundTrip = [&host, &engine, &session, &ctx] (const std::string& name)
    {
        const auto file = ctx.tempDir() / (name + ".json");
        return ctx.expect (engine.publishPluginStateForSave (true) && SessionSerializer::save (session, file)
                           && host.openSession (file), "could not save and reopen " + name);
    };
    const auto pickUtility = [&]
    {
        host.switchToStage (GuiHost::Stage::Recording);
        auto* channel = host.strip (0);
        if (channel == nullptr) return false;
        channel->loadBuiltin (kUnit);
        host.switchToStage (GuiHost::Stage::Aux);
        auto* aux = host.auxLane (0);
        return aux != nullptr && aux->loadBuiltin (0, kUnit) && strip.isBuiltinLoaded()
            && strip.insertMode.load() == ChannelStrip::kInsertPlugin && lane.insertMode[0].load() == AuxLaneStrip::kInsertPlugin;
    };
    const auto pickHardware = [&]
    {
        host.switchToStage (GuiHost::Stage::Aux);
        auto* aux = host.auxLane (0);
        if (aux == nullptr) return false;
        aux->openHardwareInsert (0);
        ctx.expect (aux->slotLabel (0) == "HW: out 1-2 / in 1-2", "the aux label hid the hardware route");
        host.switchToStage (GuiHost::Stage::Recording);
        auto* channel = host.strip (0);
        if (channel == nullptr || ! channel->openHardwareInsert()) return false;
        host.closeTopModal();
        ctx.expect (channel->insertLabel() == "HW: out 1-2 / in 1-2", "the track label hid the hardware route");
        ctx.expect (strip.isBuiltinLoaded() && lane.isBuiltinLoaded (0), "the crossfade lost its live plug-ins");
        return strip.insertMode.load() == ChannelStrip::kInsertHardware && lane.insertMode[0].load() == AuxLaneStrip::kInsertHardware;
    };
   #if DUSKSTUDIO_HAS_MULTISAMPLE
    {
        host.switchToStage (GuiHost::Stage::Recording);
        auto* channel = host.strip (2);
        const auto file = ctx.tempDir() / "frozen.sfz";
        if (channel == nullptr || ! dusk::fs::writeStringToFile (file, "<region> key=60 sample=*sine\n"))
            return ScenarioResult::fail ("could not set up the frozen instrument");
        auto& midi = session.track (2);
        const auto mode = midi.mode.exchange ((int) Track::Mode::Midi);
        midi.frozen.store (true);
        const bool queued = engine.requestNativeMultisampleLoad (2, file, {}, {}, -1, true);
        const bool opened = queued && channel->openHardwareInsert();
        ctx.expect (opened && engine.hasPendingMultisampleLoad (2), "hardware cancelled a frozen soundfont restore");
        if (opened) host.closeTopModal();
        engine.cancelNativeMultisampleLoad (2);
        midi.frozen.store (false);
        midi.mode.store (mode);
        if (! opened) return ScenarioResult::fail ("could not pick hardware while restoring a frozen soundfont");
    }
   #endif
    if (! pickUtility()) return ScenarioResult::fail ("could not pick Utility on both inserts");
    for (auto* params : { &trackHw, &auxHw })
    {
        auto routing = std::make_unique<HardwareInsertRouting>();
        routing->outputChL = routing->inputChL = 0;
        routing->outputChR = routing->inputChR = 1;
        params->routing.publish (std::move (routing));
    }
    if (! pickHardware()) return ScenarioResult::fail ("could not pick hardware on both inserts");
    {
        CloneTrackAction clone (session, engine, 0, 1);
        ctx.expect (clone.perform() && engine.getChannelStrip (1).insertMode.load() == ChannelStrip::kInsertHardware,
                    "the clone did not use hardware");
    }
    if (! roundTrip ("hardware")) return ctx.verdict();
    for (int index : { 0, 1 })
        ctx.expect (engine.getChannelStrip (index).insertMode.load() == ChannelStrip::kInsertHardware,
                    "Utility took hardware routing back on track " + std::to_string (index + 1));
    ctx.expect (lane.insertMode[0].load() == AuxLaneStrip::kInsertHardware, "Utility took the aux routing back");
    if (! pickUtility()) return ScenarioResult::fail ("could not switch from hardware to Utility");
    if (! roundTrip ("utility")) return ctx.verdict();
    ctx.expect (trackHw.routing.current().outputChR == 1 && auxHw.routing.current().inputChR == 1,
                "picking Utility discarded the hardware routing");
    ctx.expect (strip.isBuiltinLoaded() && strip.insertMode.load() == ChannelStrip::kInsertPlugin,
                "the track did not reopen on Utility");
    ctx.expect (lane.isBuiltinLoaded (0) && lane.insertMode[0].load() == AuxLaneStrip::kInsertPlugin,
                "the aux did not reopen on Utility");
    host.switchToStage (GuiHost::Stage::Recording);
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 200, [] {}, [&host] { return host.clickInsert (0, true); },
                        "Utility took no right-click", {}, kSettleBoundMs });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickContextMenuItem ("Remove plugin"); },
                        "Utility did not offer Remove plugin", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&ctx, &strip, &trackHw, roundTrip, pickUtility, pickHardware]
    {
        ctx.expect (trackHw.enabled.load() && trackHw.routing.current().outputChR == 1,
                    "Utility removal did not leave a configured hardware insert to test");
        if (! roundTrip ("without-utility")) return;
        ctx.expect (strip.insertMode.load() != ChannelStrip::kInsertHardware && ! strip.isBuiltinLoaded(),
                    "removing Utility brought back the parked hardware");
        ctx.expect (pickUtility() && pickHardware(), "could not reselect Utility and hardware");
    }, [&strip] { return ! strip.isBuiltinLoaded(); }, "Remove plugin left Utility loaded" });
    const auto refuseInstrument = [&]
    {
        pushBrowseFromPicker (host, ctx, *steps, *instrument);
        steps->push_back ({ 0, [&host, &ctx]
        {
            ctx.expect (host.clickModalButton ("OK"), "could not dismiss the kind mismatch");
        }, [&host] { return host.modalText().rfind ("Plugin kind mismatch", 0) == 0; },
        "the effects picker did not refuse the instrument", {}, kSettleBoundMs });
    };
    steps->push_back ({ 0, [&host, &ctx]
    {
        host.switchToStage (GuiHost::Stage::Aux);
        if (host.activeAuxLane() != 0) ctx.expect (host.clickAuxSelector (0), "could not show the first aux lane");
    } });
    steps->push_back ({ 200, [] {}, [&host]
    {
        return host.activeAuxLane() == 0 && host.clickStripControl (GuiHost::StripKind::Aux, 0, "insert", 1, false);
    }, "the aux hardware insert took no click", {}, kSettleBoundMs });
    refuseInstrument();
    steps->push_back ({ 0, [&host, &ctx, &lane]
    {
        ctx.expect (lane.insertMode[0].load() == AuxLaneStrip::kInsertHardware && lane.isBuiltinLoaded (0),
                    "a refused instrument disturbed the aux hardware insert");
        host.switchToStage (GuiHost::Stage::Recording);
    }, [&host] { return host.modalStackEmpty(); }, "the aux refusal stayed up" });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickInsert (1, true); },
                        "the clone took no right-click", {}, kSettleBoundMs });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickContextMenuItem ("Replace insert..."); },
                        "the clone did not offer Replace insert", {}, kSettleBoundMs });
    steps->push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Plugin (VST3 / CLAP / LV2 / AU)"); },
                        "the cloned track's insert chooser did not open", {}, kSettleBoundMs });
    refuseInstrument();
    steps->push_back ({ 0, [&engine, &ctx]
    {
        const auto& clone = engine.getChannelStrip (1);
        ctx.expect (clone.insertMode.load() == ChannelStrip::kInsertHardware && clone.isBuiltinLoaded(),
                    "a refused instrument disturbed the cloned hardware insert");
    }, [&host] { return host.modalStackEmpty(); }, "the track refusal stayed up" });
    steps->push_back ({ 0, [&session, &ctx]
    {
        auto& audio = session.track (1);
        ctx.expect (audio.mode.load() != (int) Track::Mode::Midi, "the cloned track was not an audio track");
        audio.frozen.store (true);
    } });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickInsert (1, true); },
                        "the frozen clone took no right-click", {}, kSettleBoundMs });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickContextMenuItem ("Remove hardware insert"); },
                        "the frozen clone did not offer hardware removal", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&engine, &ctx]
    {
        engine.unfreezeTrack (1);
        ctx.expect (! engine.getChannelStrip (1).isBuiltinLoaded(), "hardware removal left Utility on frozen audio");
    }, [&engine] { return engine.getChannelStrip (1).insertMode.load() == ChannelStrip::kInsertEmpty; },
    "hardware removal did not empty the frozen slot" });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickInsert (0); },
                        "the hardware insert took no click", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.strip (0)->hardwareInsertOpen(), "the track click opened Utility instead of hardware");
        host.closeBuiltin (0);
        drainModals (host);
    }, [&host]
    {
        const auto* channel = host.strip (0);
        return channel != nullptr && (channel->hardwareInsertOpen() || channel->hasOpenBuiltinEditor());
    },
    "the track click opened no editor", {}, kSettleBoundMs });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickInsert (0, true); },
                        "the hardware insert took no right-click", {}, kSettleBoundMs });
    steps->push_back ({ 200, [] {}, [&host] { return host.clickContextMenuItem ("Remove hardware insert"); },
                        "the hardware insert menu did not offer removal", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&host, &ctx, &strip, &lane, roundTrip]
    {
        ctx.expect (! strip.isBuiltinLoaded(), "hardware removal left Utility loaded on the track");
        if (! roundTrip ("empty")) return;
        const auto saved = dusk::json::Json::parse (fileBytes (ctx.tempDir() / "empty.json"));
        ctx.expect (! saved["tracks"][0].contains ("builtin_id") && ! saved["tracks"][0].contains ("builtin_state"),
                    "the saved empty slot still contained Utility");
        ctx.expect (strip.insertMode.load() == ChannelStrip::kInsertEmpty, "the track brought Utility back after removal");
        ctx.expect (lane.insertMode[0].load() == AuxLaneStrip::kInsertHardware, "track removal changed the aux routing");
        const auto* channel = host.strip (0);
        ctx.expect (channel != nullptr && channel->insertLabel() == "Insert", "the empty track still shows a plug-in");
    }, [&strip] { return strip.insertMode.load() == ChannelStrip::kInsertEmpty; },
    "hardware removal did not empty the slot" });
    PluginDescriptor missing;
    missing.name = "Missing";
    missing.formatName = "VST3";
    missing.location = (ctx.tempDir() / "Missing.vst3").string();
    steps->push_back ({ 0, [&host, &ctx, &session, &engine, roundTrip, missing]
    {
        oopstub::allowStandardVst3 (ctx, engine.getPluginManager());
        for (const int index : { 0, 3 })
        {
            auto* channel = host.strip (index);
            if (! ctx.expect (channel != nullptr, "the audio track has no strip")) return;
            auto& insert = engine.getChannelStrip (index);
            if (index == 0) channel->loadBuiltin (kUnit);
            if (! ctx.expect (insert.isBuiltinLoaded() == (index == 0), "expected one parked Utility")) return;
            if (! ctx.expect (channel->openHardwareInsert(), "could not engage hardware before MIDI")) return;
            host.closeTopModal();
            auto& track = session.track (index);
            track.hardwareInsert.enabled.store (true);
            if (index == 3)
            {
                insert.getPluginSlot().loadFromDescriptorAsync (missing, {});
                ctx.expect (insert.getPluginSlot().isAsyncLoadPending(), "the effect returned before switching to MIDI");
            }
            channel->restoreTrackMode ((int) Track::Mode::Midi);
            ctx.expect (! insert.getPluginSlot().isAsyncLoadPending(), "MIDI left an audio effect load pending");
            ctx.expect (track.mode.load() == (int) Track::Mode::Midi && ! insert.isBuiltinLoaded(),
                        "MIDI did not clear the audio effect");
            ctx.expect (insert.insertMode.load() != ChannelStrip::kInsertHardware && ! track.hardwareInsert.enabled.load(),
                        "MIDI left hardware active on track " + std::to_string (index + 1));
        }
        if (! roundTrip ("midi")) return;
       #if DUSKSTUDIO_HAS_MULTISAMPLE
        engine.setAssetRenderActive (true);
        ctx.expect (engine.requestNativeMultisampleLoad (0, ctx.tempDir() / "frozen.sfz")
                    && engine.hasPendingMultisampleLoad (0), "could not queue a soundfont before switching to Mono");
       #endif
        auto synth = missing;
        synth.isInstrument = true;
        auto& instrumentSlot = engine.getChannelStrip (3).getPluginSlot();
        instrumentSlot.loadFromDescriptorAsync (synth, {});
        ctx.expect (instrumentSlot.isAsyncLoadPending(), "the instrument returned before switching to Mono");
        for (const int index : { 0, 3 })
        {
            ctx.expect (engine.getChannelStrip (index).insertMode.load() != ChannelStrip::kInsertHardware,
                        "MIDI brought hardware back on track " + std::to_string (index + 1));
            if (auto* channel = host.strip (index)) channel->restoreTrackMode ((int) Track::Mode::Mono);
            ctx.expect (session.track (index).mode.load() == (int) Track::Mode::Mono, "the MIDI track did not switch to Mono");
        }
        ctx.expect (! instrumentSlot.isAsyncLoadPending(), "Mono left an instrument load pending");
       #if DUSKSTUDIO_HAS_MULTISAMPLE
        ctx.expect (! engine.hasPendingMultisampleLoad (0), "Mono left a soundfont load pending");
        engine.cancelNativeMultisampleLoad (0);
        engine.setAssetRenderActive (false);
       #endif
    } });
    steps->push_back ({ 0, [&ctx, &strip, &lane, pickUtility, pickHardware, missing]
    {
        if (! ctx.expect (pickUtility() && pickHardware(), "could not set up hardware over Utility")) return;
        // Re-select hardware in the same message turn, before either load can return.
        auto& trackSlot = strip.getPluginSlot();
        auto& auxSlot = lane.getPluginSlot (0);
        trackSlot.loadFromDescriptorAsync (missing, {});
        auxSlot.loadFromDescriptorAsync (missing, {});
        ctx.expect (trackSlot.isAsyncLoadPending() && auxSlot.isAsyncLoadPending(),
                    "the loads returned before hardware could be picked");
        ctx.expect (pickHardware(), "could not reselect hardware on both inserts");
        ctx.expect (! trackSlot.isAsyncLoadPending(), "the track hardware pick left a plug-in load pending");
        ctx.expect (! auxSlot.isAsyncLoadPending(), "the aux hardware pick left a plug-in load pending");
    } });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar hardwareInsertOverUtility { Scenario {
    "gui.hardware_insert_over_utility", { "gui", "plugins", "hardware", "aux" }, Needs::Engine | Needs::Gui,
    { "panic_probe.vst3" }, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runHardwareInsertOverUtility (host, ctx); }
} };

// ------------------------------------------------ a pick opens the editor

bool firstInsertExposed (GuiHost& host)
{
    const int console = host.panelShown ("console");
    return host.consoleCover() <= 0.0f && ! host.insertPoint (kStripIndex).empty()
        && (console < 0 || (console == 1 && host.panelFrames ("console").value_or (0) >= 2));
}

// The chooser is up. A click made while the console settles after a press on its dim,
// or after the session reload a previous case's cleanup made, can be dropped, so with
// no chooser after 1.5 s the insert is clicked again.
std::function<bool()> chooserUp (GuiHost& host)
{
    auto clickedAt = std::make_shared<std::optional<std::chrono::steady_clock::time_point>>();
    return [&host, clickedAt]
    {
        if (! host.modalStackEmpty()) return true;
        const auto now = std::chrono::steady_clock::now();
        if (! clickedAt->has_value())
            *clickedAt = now;
        else if (now - **clickedAt >= std::chrono::milliseconds (1500))
        {
            host.clickInsert (kStripIndex);
            *clickedAt = now;
        }
        return false;
    };
}

// What a user does to get a unit on the insert: the chooser, then a row in the
// picker. The editor has to be up afterwards with no second click, for a
// knob-panel unit, for a unit that brings its own editor picked over it with
// Replace insert..., and not again when the session holding it is reopened.
std::optional<ScenarioResult> runPickOpensBuiltinEditor (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    static constexpr const char* kPanelUnit  = "dusk.builtin.utility";
    static constexpr const char* kEditorUnit = "dusk.builtin.delay";
    static const std::string kPanelRow  = "Utility  (Built-In)";
    static const std::string kEditorRow = "Tape Echo 2  (Built-In)";
    static const std::string kPluginButton = "Plugin (VST3 / CLAP / LV2 / AU)";

    if (builtin::findUnit (kPanelUnit) == nullptr || builtin::findUnit (kEditorUnit) == nullptr)
        return ScenarioResult::skip ("built without Utility and Tape Echo 2");
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    auto& dsp = engine.getChannelStrip (kStripIndex);
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    const auto picked = ctx.tempDir() / "picked" / "session.json";
    std::error_code ec;
    std::filesystem::create_directories (picked.parent_path(), ec);
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    ctx.cleanup (host.preserveKeyboardFocus());
    auto* strip = readyStrip (host, ctx);
    if (strip == nullptr) return ScenarioResult::fail ("channel strip is unavailable");
    if (dsp.getPluginSlot().isLoaded() || dsp.isBuiltinLoaded() || dsp.isNativeClapLoaded()
        || dsp.isNativeLv2Loaded() || dsp.isNativeVst3Loaded() || dsp.isNativeAuLoaded()
        || dsp.isNativeMultisampleLoaded() || dsp.nativeInsertRestoreFailed()
        || dsp.insertMode.load() == ChannelStrip::kInsertHardware)
        return ScenarioResult::skip ("requires an empty first insert");
    ctx.cleanup ([&host, &engine, &session, &dsp, originalDir, restore]
    {
        drainModals (host);
        host.closeBuiltin (kStripIndex);
        engine.suspendProcessing();
        dsp.unloadBuiltin();
        engine.resumeProcessing();
        reopenSavedSession (host, restore);
        applySessionDirectory (session, originalDir);
    });

    const auto editorUp = [&host] { auto* s = host.strip (kStripIndex); return s != nullptr && s->hasOpenBuiltinEditor(); };
    const auto rowShown = [&host] (const std::string& row)
    {
        const auto rows = host.pickerRows (false);
        return std::find (rows.begin(), rows.end(), row) != rows.end();
    };
    const auto holds = [&dsp] (const char* unitId)
    { return dsp.isBuiltinLoaded() && dsp.getBuiltinSlot().getPluginId() == unitId; };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickInsert (kStripIndex), "the empty insert did not take a click"); },
        [&host] { return firstInsertExposed (host); }, "the console did not expose its empty insert", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickModalButton (kPluginButton), "the insert chooser has no Plugin button"); },
                       chooserUp (host), "clicking the empty insert opened no chooser" });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickPickerRow (kPanelRow), "the picker row for Utility took no click"); },
                       [rowShown] { return rowShown (kPanelRow); }, "the picker never listed Utility" });
    steps->push_back ({ 0, [&host, &ctx, holds]
    {
        ctx.expect (holds (kPanelUnit), "picking Utility did not load it");
        ctx.expect (host.pickerRows (false).empty(), "the picker stayed up after the pick");
        host.closeBuiltin (kStripIndex);
    }, editorUp, "picking Utility left its editor closed" });

    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickInsert (kStripIndex, true), "the loaded insert took no right-click"); },
                       [&host, editorUp] { return ! editorUp() && firstInsertExposed (host); },
                       "Utility's editor or its cover did not close", {}, kSettleBoundMs });
    steps->push_back ({ 0, [] {}, [&host] { return host.clickContextMenuItem ("Replace insert..."); },
                       "the insert menu has no Replace insert...", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickModalButton (kPluginButton), "the Replace chooser has no Plugin button"); },
                       [&host] { return ! host.modalStackEmpty(); }, "Replace insert... opened no chooser" });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickPickerRow (kEditorRow), "the picker row for Tape Echo 2 took no click"); },
                       [rowShown] { return rowShown (kEditorRow); }, "the picker never listed Tape Echo 2" });
    steps->push_back ({ 0, [&host, &ctx, &session, holds, picked]
    {
        ctx.expect (holds (kEditorUnit), "Replace did not put Tape Echo 2 in the insert");
        ctx.expect (SessionSerializer::save (session, picked), "could not save the session holding the pick");
        host.closeBuiltin (kStripIndex);
    }, editorUp, "replacing Utility with Tape Echo 2 left its editor closed" });

    // Emptied first, so the reopened unit arriving on the insert marks the
    // moment the reopen has been through the strip.
    steps->push_back ({ 0, [&host, &engine, &dsp]
    {
        engine.suspendProcessing();
        dsp.unloadBuiltin();
        engine.resumeProcessing();
        if (auto* s = host.strip (kStripIndex)) s->refreshInsertButton();
    }, [editorUp] { return ! editorUp(); }, "Tape Echo 2's editor did not close" });
    steps->push_back ({ 0, [&host, picked] { reopenSavedSession (host, picked); },
                       [&host]
                       {
                           auto* s = host.strip (kStripIndex);
                           return s != nullptr && s->insertLabel() == "Insert";
                       }, "the emptied insert never read Insert" });
    steps->push_back ({ 0, [&host, &ctx, editorUp]
    {
        ctx.expect (! editorUp(), "reopening the session opened the unit's editor");
        ctx.expect (! host.strip (kStripIndex)->hasOpenEditor(), "reopening the session opened a plug-in editor");
        ctx.expect (host.modalStackEmpty(), "reopening the session left a modal up");
    },
    [&host, holds]
    {
        auto* s = host.strip (kStripIndex);
        return holds (kEditorUnit) && s != nullptr
            && s->insertLabel().find ("Tape Echo 2") != std::string::npos;
    }, "the reopened session never showed Tape Echo 2 on the insert" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar pickOpensBuiltinEditor { Scenario {
    "gui.pick_opens_builtin_editor", { "gui", "plugins" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runPickOpensBuiltinEditor (host, ctx); }
} };

// The aux lane has no editor to open: the slot's unit draws under its header
// once it is there. Picking one from the lane's picker must still bring it up.
std::optional<ScenarioResult> runAuxPickShowsBuiltinEditor (GuiHost& host, ScenarioContext& ctx)
{
   #if ! DUSKSTUDIO_HAS_NATIVE_UI
    (void) host;
    (void) ctx;
    return ScenarioResult::skip ("requires the native UI");
   #else
    static constexpr const char* kUnit = "dusk.builtin.reverb";
    static const std::string kRow = "DuskVerb 2  (Built-In)";

    if (builtin::findUnit (kUnit) == nullptr)
        return ScenarioResult::skip ("built without DuskVerb 2");
    auto& engine = ctx.engine();
    if (! engine.getTransport().isStopped() || ! host.modalStackEmpty())
        return ScenarioResult::skip ("requires stopped transport and no modal");
    auto& strip = engine.getAuxLaneStrip (kAuxLane);
    if (strip.isBuiltinLoaded (kAuxSlot) || strip.getPluginSlot (kAuxSlot).isLoaded()
        || strip.isNativeClapLoaded (kAuxSlot) || strip.isNativeLv2Loaded (kAuxSlot)
        || strip.isNativeVst3Loaded (kAuxSlot) || strip.isNativeAuLoaded (kAuxSlot)
        || strip.nativeInsertRestoreFailed (kAuxSlot)
        || strip.insertMode[(std::size_t) kAuxSlot].load() == AuxLaneStrip::kInsertHardware)
        return ScenarioResult::skip ("requires an empty first aux insert");

    keepStage (host, ctx);
    ctx.keep (strip.insertMode[(std::size_t) kAuxSlot]);
    host.switchToStage (GuiHost::Stage::Aux);
    const int originalLane = host.activeAuxLane();
    keepCarriedInsert (ctx, ctx.session().auxLane (kAuxLane), kAuxSlot);
    ctx.cleanup ([&host, &engine, &strip, originalLane]
    {
        drainModals (host);
        engine.suspendProcessing();
        strip.unloadBuiltin (kAuxSlot);
        engine.resumeProcessing();
        if (auto* lane = host.auxLane (kAuxLane))
        {
            lane->refreshSlot (kAuxSlot);
            lane->rebuildSlots();
        }
        if (originalLane >= 0) host.clickAuxSelector (originalLane);
    });
    if (host.activeAuxLane() != kAuxLane && ! host.clickAuxSelector (kAuxLane))
        return ScenarioResult::skip ("the aux stage cannot show the first lane");
    auto* lane = host.auxLane (kAuxLane);
    if (lane == nullptr)
        return ScenarioResult::skip ("the aux stage realised no lane to drive");

    const auto rowShown = [&host]
    {
        const auto rows = host.pickerRows (false);
        return std::find (rows.begin(), rows.end(), kRow) != rows.end();
    };

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    {
        ctx.expect (host.clickStripControl (GuiHost::StripKind::Aux, kAuxLane, "insert", 1, false),
                    "the empty aux insert took no click");
    }, [&host] { return host.activeAuxLane() == kAuxLane; }, "the aux stage never showed the first lane" });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickPickerRow (kRow), "the picker row for DuskVerb 2 took no click"); },
                       rowShown, "the aux insert opened no picker listing DuskVerb 2" });
    steps->push_back ({ 0, [&host, &ctx, &strip, lane]
    {
        ctx.expect (strip.isBuiltinLoaded (kAuxSlot) && strip.getBuiltinSlot (kAuxSlot).getPluginId() == kUnit,
                    "picking DuskVerb 2 did not load it on the aux lane");
        ctx.expect (host.pickerRows (false).empty(), "the picker stayed up after the pick");
        ctx.expect (lane->slotLabel (kAuxSlot) == "DuskVerb 2",
                    "the picked slot reads \"" + lane->slotLabel (kAuxSlot) + "\"");
    }, [lane] { return lane->builtinEditorUnit (kAuxSlot) == kUnit; },
    "picking DuskVerb 2 on the aux lane never brought its editor up" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
   #endif
}

const ScenarioRegistrar auxPickShowsBuiltinEditor { Scenario {
    "gui.aux_pick_shows_builtin_editor", { "gui", "aux" }, Needs::Engine | Needs::Gui,
    {}, {}, 30000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runAuxPickShowsBuiltinEditor (host, ctx); }
} };

// A native CLAP row, which only a seeded picker cache lists: the suite runs it
// through tests/gui_plugin_picker.sh and skips it elsewhere.
std::optional<ScenarioResult> runPickOpensNativeEditor (GuiHost& host, ScenarioContext& ctx)
{
    static const std::string kRow = "Window Pick  (CLAP)";
    const auto fixture = ctx.fixture ("no_window.clap");
    const auto descriptions = ctx.engine().getPluginManager().getClapEffectDescriptions();
    if (! fixture || std::none_of (descriptions.begin(), descriptions.end(), [] (const auto& row)
        { return row.name == "Window Pick"; }))
        return ScenarioResult::skip ("requires the seeded plugin-picker cache");
    if (! host.canEmbedPluginEditors())
        return ScenarioResult::skip ("this display embeds no plug-in editors");
    auto& engine = ctx.engine();
    auto& session = ctx.session();
    const auto originalDir = currentSessionDirectory (session);
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    ctx.cleanup (host.preserveKeyboardFocus());
    auto* strip = readyStrip (host, ctx);
    if (strip == nullptr) return ScenarioResult::fail ("channel strip is unavailable");
    ctx.cleanup ([&host, &session, originalDir, restore]
    {
        drainModals (host);
        if (auto* s = host.strip (kStripIndex)) { s->closeEditor(); s->unloadNativePlugins(); }
        host.openSession (restore);
        applySessionDirectory (session, originalDir);
    });

    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickInsert (kStripIndex), "the empty insert did not take a click"); },
        [&host] { return firstInsertExposed (host); }, "the console did not expose its empty insert", {}, kSettleBoundMs });
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickModalButton ("Plugin (VST3 / CLAP / LV2 / AU)"), "the insert chooser has no Plugin button"); },
                       chooserUp (host), "clicking the empty insert opened no chooser" });
    steps->push_back ({ 0, [] {}, [&host] { return ! host.pickerRows (true).empty(); }, "the chooser opened no picker" });
    pushPickerFilter (host, *steps, "Window Pick");
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.clickPickerRow (kRow), "the picker row for the CLAP fixture took no click"); },
                       [&host]
                       {
                           const auto rows = host.pickerRows (false);
                           return std::find (rows.begin(), rows.end(), kRow) != rows.end();
                       }, "the picker never listed the seeded CLAP row" });
    steps->push_back ({ 0, [&host, &ctx, &engine]
    {
        ctx.expect (engine.getChannelStrip (kStripIndex).isNativeClapLoaded(), "the pick did not load the CLAP fixture");
        ctx.expect (host.pickerRows (false).empty(), "the picker stayed up after the pick");
    },
    [&host] { auto* s = host.strip (kStripIndex); return s != nullptr && s->hasOpenEditor(); },
    "picking the CLAP fixture left its editor closed" });

    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar pickOpensNativeEditor { Scenario {
    "gui.pick_opens_native_editor", { "gui", "plugins" }, Needs::Engine | Needs::Gui,
    { "no_window.clap" }, {}, 15000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runPickOpensNativeEditor (host, ctx); }
} };

// The picker's window hands its view a notch as one unit on every platform, and a
// macOS trackpad point as a twentieth of one, which the list used to truncate to a
// pixel or to nothing.
std::optional<ScenarioResult> runPluginPickerWheel (GuiHost& host, ScenarioContext& ctx)
{
    static constexpr int kRowH = 22;
    static constexpr int kNotchPixels = 2 * kRowH;
    static constexpr int kTrackpadPointsPerUnit = 20;
    static constexpr int kTrackpadPixels = kRowH * kNotchPixels / kTrackpadPointsPerUnit;
    ctx.cleanup ([&host] { drainModals (host); });
    const auto offset = [&host] { return host.pickerScroll()[0]; };
    const auto before = std::make_shared<int> (0);
    const auto wheelOf = [&host, &ctx, offset, before] (float units, int events)
    {
        *before = offset();
        for (int i = 0; i < events; ++i)
            ctx.expect (host.wheelPicker (units), "the picker list did not take the wheel");
    };
    auto steps = std::make_shared<std::vector<Step>>();
    steps->push_back ({ 0, [&host, &ctx]
    { ctx.expect (host.openScrollingPicker (60), "the picker did not open"); } });
    steps->push_back ({ 0, [wheelOf] { wheelOf (-1.0f, 1); },
      [&host] { return host.pickerScroll()[1] > 10 * kRowH; }, "the picker list was not long enough to scroll" });
    steps->push_back ({ 0, [&ctx, offset, before, wheelOf]
    {
        const int moved = offset() - *before;
        ctx.expect (moved == kNotchPixels, "a wheel notch scrolled " + std::to_string (moved) + " px instead of two rows");
        wheelOf (-1.0f / static_cast<float> (kTrackpadPointsPerUnit), kRowH);
    }, [offset, before] { return offset() > *before; }, "a wheel notch did not scroll the picker" });
    steps->push_back ({ 0, [&ctx, offset, before, wheelOf]
    {
        const int moved = offset() - *before;
        ctx.expect (moved == kTrackpadPixels, "single trackpad points scrolled " + std::to_string (moved)
                    + " px, expected " + std::to_string (kTrackpadPixels));
        wheelOf (1.0f, 1);
    }, [offset, before] { return offset() > *before; }, "single trackpad points did not scroll the picker" });
    steps->push_back ({ 0, [&ctx, offset, before]
    { ctx.expect (*before - offset() == kNotchPixels, "a wheel notch up did not scroll the picker by two rows"); },
      [offset, before] { return offset() < *before; }, "a wheel notch up did not scroll the picker" });
    runSteps (ctx, steps, [&ctx] { ctx.complete (ctx.verdict()); });
    return std::nullopt;
}

const ScenarioRegistrar pluginPickerWheel { Scenario {
    "gui.plugin_picker_wheel", { "gui", "plugins" }, Needs::Engine | Needs::Gui,
    {}, {}, 20000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runPluginPickerWheel (host, ctx); }
} };

std::optional<ScenarioResult> runPluginKindMismatch (GuiHost& host, ScenarioContext& ctx)
{
    const auto instrument = ctx.fixture ("panic_probe.vst3");
    const auto effect = ctx.fixture ("relayout.vst3");
    if (! instrument || ! effect) return ScenarioResult::skip ("requires both VST3 fixtures");
    auto& engine = ctx.engine();
    if (! engine.getTransport().isStopped()) return ScenarioResult::skip ("requires stopped transport");
    auto& session = ctx.session();
    auto& track = session.track (0);
    if (track.frozen.load()) return ScenarioResult::skip ("requires an unfrozen track");
    auto& slot = engine.getChannelStrip (0).getPluginSlot();
    if (slot.isLoaded()) return ScenarioResult::skip ("requires an empty standard plugin slot");
    const auto originalDir = currentSessionDirectory (session);
    const auto originalStage = engine.getStage();
    const auto restore = ctx.tempDir() / "restore.json";
    if (! SessionSerializer::save (session, restore))
        return ScenarioResult::fail ("could not save the initial session");
    ctx.keep (track.mode);
    ctx.cleanup ([&host, &session, originalDir, originalStage, restore]
    {
        if (auto* strip = host.strip (0)) strip->closeEditor();
        drainModals (host);
        host.openSession (restore);
        applySessionDirectory (session, originalDir);
        host.switchToStage (guiStage (originalStage));
    });
    if (readyStrip (host, ctx) == nullptr) return ScenarioResult::fail ("channel strip is unavailable");

   #if DUSKSTUDIO_HAS_MULTISAMPLE
    const auto pending = ctx.tempDir() / "pending.sfz";
    engine.setAssetRenderActive (true);
    drainSoundfontsOnCleanup (ctx);
    ctx.cleanup ([&engine]
    {
        engine.cancelNativeMultisampleLoad (0);
        engine.setAssetRenderActive (false);
    });
    if (! dusk::fs::writeStringToFile (pending, "<region> key=60 sample=*sine\n")
        || ! engine.requestNativeMultisampleLoad (0, pending))
        return ScenarioResult::fail ("could not queue the pending soundfont");
   #endif

    struct Leg
    {
        int trackMode;
        std::filesystem::path file;
        std::string wanted, got;
    };
    // An audio track's insert takes effects, a MIDI track's takes the
    // instrument, so one strip covers the refusal in both directions.
    const std::vector<Leg> legs {
        { (int) Track::Mode::Mono, *instrument, "effect", "instrument" },
        { (int) Track::Mode::Midi, *effect,     "instrument", "effect" },
    };

    auto steps = std::make_shared<std::vector<Step>>();
    for (const auto& leg : legs)
    {
        steps->push_back ({ 150, [&host, &ctx, &track, leg]
        {
            track.mode.store (leg.trackMode);
            if (auto* strip = host.strip (0)) strip->refreshInsertButton();
            ctx.expect (host.clickInsert (0), "insert button did not receive a click");
        } });
        steps->push_back ({ 150, [] {}, [&host] { return host.clickModalButton ("Plugin (VST3 / CLAP / LV2 / AU)"); },
                            "insert chooser did not open", {}, kSettleBoundMs });
        steps->push_back ({ 150, [] {}, [&host] { return host.panelClick ("plugin-picker", "browse"); },
                            "picker did not offer Browse file", {}, kSettleBoundMs });
        steps->push_back ({ 150, [&host, &ctx, leg]
        {
            ctx.expect (host.focusFileName(), "file browser filename entry was not available");
           #if defined (__APPLE__)
            host.pressPeerKey ("command + A", 'a');
           #else
            host.pressPeerKey ("ctrl + A", 'a');
           #endif
            for (const char ch : leg.file.string())
                host.pressPeerKey (ch == ' ' ? "Space" : std::string (1, ch), ch);
        } });
        steps->push_back ({ 200, [] {}, [&host] { return host.clickModalButton ("Open"); },
                            "Open did not accept the fixture path", {}, kSettleBoundMs });
        steps->push_back ({ 200, [&host, &ctx, &slot, leg]
        {
            ctx.expect (host.modalText() ==
                "Plugin kind mismatch\nThis slot expects an " + leg.wanted
                + " plugin but the chosen file is an " + leg.got
                + ". The chosen plugin was not loaded. Use a MIDI track for instrument "
                  "plugins and an audio track for effect plugins.",
                "the refusal did not explain the kind mismatch: " + host.modalText());
            ctx.expect (! slot.isLoaded(), "the refused plugin stayed on the slot");
           #if DUSKSTUDIO_HAS_MULTISAMPLE
            ctx.expect (ctx.engine().hasPendingMultisampleLoad (0), "the kind mismatch cancelled the pending soundfont");
           #endif
            ctx.expect (host.clickModalButton ("OK"), "the refusal has no usable OK button");
        }, [&host] { return host.fileBrowserPanels() == 0 && ! host.modalStackEmpty(); },
           "Open left the file browser up, or it closed without an alert", {}, 5000 });
    }
   #if DUSKSTUDIO_HAS_NATIVE_VST3
    PluginDescriptor offline;
    offline.name = "Missing effect";
    offline.formatName = "LV2";
    offline.location = "urn:dusk:test:missing-effect";
    steps->push_back ({ 0, [&host, &ctx, &engine, &track, &slot, offline]
    {
        track.mode.store ((int) Track::Mode::Mono);
        track.pluginDescriptor = offline;
        engine.consumePluginStateAfterLoad();
        ctx.expect (slot.isOffline() && slot.getDescriptorForSave (0) == offline,
                    "the missing effect did not leave its saved descriptor");
        if (auto* strip = host.strip (0)) strip->refreshInsertButton();
    }, [&host] { return host.modalStackEmpty(); }, "the previous refusal stayed up" });
    pushPluginBrowse (host, ctx, *steps, *instrument);
    steps->push_back ({ 0, [&host, &ctx, &engine, &track, &slot, offline]
    {
        ctx.expect (host.clickModalButton ("OK"), "the offline slot's refusal has no OK button");
        ctx.expect (slot.isOffline() && slot.getDescriptorForSave (0) == offline,
                    "refusing an instrument discarded the offline effect");
        ctx.expect (engine.publishPluginStateForSave (true) && track.pluginDescriptor == offline,
                    "Save lost the offline effect after refusing an instrument");
    }, [&host] { return host.modalText().rfind ("Plugin kind mismatch", 0) == 0; },
    "the offline effect slot did not refuse the instrument", {}, kSettleBoundMs });
   #endif
    runSteps (ctx, steps, [&host, &ctx]
    {
        ctx.waitUntil ([&host] { return host.modalStackEmpty(); }, 3000,
                       [&ctx] { ctx.complete (ctx.verdict()); }, "OK did not dismiss the refusal");
    });
    return std::nullopt;
}

const ScenarioRegistrar pluginKindMismatch { Scenario {
    "gui.plugin_kind_mismatch", { "gui", "plugins", "messages" }, Needs::Engine | Needs::Gui,
    { "panic_probe.vst3", "relayout.vst3" }, {}, 20000,
    [] (GuiHost& host, ScenarioContext& ctx) { return runPluginKindMismatch (host, ctx); }
} };
} // namespace
} // namespace duskstudio::scenario::gui
