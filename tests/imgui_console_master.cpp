#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/Transport.h"
#include "foundation/MenuModel.h"
#include "session/Session.h"
#include "ui/console/ConsoleController.h"
#include "ui/console/ConsoleEditors.h"
#include "ui/console/ConsoleMenus.h"
#include "ui/console/ConsoleModel.h"
#include "ui/console/ConsoleParameters.h"
#include "ui/console/MasterStripView.h"
#include "ui/console/StripLayout.h"
#include "ui/console/TapeModule.h"
#include "ui/console/ValueText.h"
#include "TestConsoleTape.h"
#include "ui/imgui/DuskTheme.h"

#if DUSKSTUDIO_HAS_DUSK_DSP
 #include "dsp/MasterTape.h"
#endif

#include <DuskWidgets.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The native master strip and its TAPE module drawn headlessly: no window and no GL.
// Pointer and keys go through Dear ImGui's own input queue; what is asserted is what
// reaches the session through the console controller, which menus and editors the
// strip asks for, and where it says its controls are.

namespace dw = DuskWidgets;
using namespace duskstudio;
using namespace duskstudio::console;
using namespace duskstudio::console::testing;
using Catch::Matchers::WithinAbs;

namespace
{
using Kind = Parameter::Kind;

struct ShownMenu
{
    dusk::MenuModel menu;
    float x = 0.0f, y = 0.0f;
};

class ImGuiRig
{
public:
    ImGuiRig()
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.DisplaySize = ImVec2 (1600.0f, 900.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.Fonts->AddFontDefault();
        io.Fonts->Build();
        io.Fonts->SetTexID (static_cast<ImTextureID> (1));
        ImFont* const font = io.Fonts->Fonts.front();
        fonts.caption = fonts.label = fonts.pill = fonts.band = font;
        fonts.title = fonts.value = fonts.valueLarge = fonts.textEntry = font;
        fonts.captionBold = fonts.labelBold = fonts.pillBold = fonts.titleBold = fonts.valueBold = font;
    }
    virtual ~ImGuiRig() { ImGui::DestroyContext (context); }

    void frame()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos (ImVec2 (0.0f, 0.0f));
        ImGui::SetNextWindowSize (ImGui::GetIO().DisplaySize);
        ImGui::Begin ("##rig", nullptr,
                      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                          | ImGuiWindowFlags_NoScrollbar);
        dw::Context ctx;
        ctx.dl = ImGui::GetWindowDrawList();
        ctx.theme = &imgui::consolePalette().widgets;
        ctx.fonts = &fonts;
        ctx.drag = &dragState;
        ctx.entry = &entry;
        draw (ctx);
        vertices = ctx.dl->VtxBuffer.Size;
        ImGui::End();
        ImGui::Render();
    }

    void frames (int count)
    {
        for (int i = 0; i < count; ++i) frame();
    }

    void moveTo (ImVec2 at)
    {
        ImGui::GetIO().AddMousePosEvent (at.x, at.y);
        frames (2);
    }

    void click (ImVec2 at, ImGuiMouseButton button = ImGuiMouseButton_Left)
    {
        moveTo (at);
        ImGui::GetIO().AddMouseButtonEvent (button, true);
        frame();
        ImGui::GetIO().AddMouseButtonEvent (button, false);
        frames (2);
    }

    // Presses at `at`, moves up by `rise` pixels in steps, and lets go.
    void drag (ImVec2 at, float rise)
    {
        moveTo (at);
        ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, true);
        frame();
        for (int step = 1; step <= 8; ++step)
        {
            ImGui::GetIO().AddMousePosEvent (at.x, at.y - rise * static_cast<float> (step) / 8.0f);
            frame();
        }
        ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, false);
        frames (2);
    }

    // Into a field that has just opened, with all of its text selected.
    void type (const char* text)
    {
        frames (2);
        ImGui::GetIO().AddInputCharactersUTF8 (text);
        frame();
        tap (ImGuiKey_Enter);
    }

    void tap (ImGuiKey key)
    {
        auto& io = ImGui::GetIO();
        io.AddKeyEvent (key, true);
        frame();
        io.AddKeyEvent (key, false);
        frames (2);
    }

    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState dragState;
    dw::EntryState entry;
    int vertices = 0;

protected:
    virtual void draw (dw::Context& ctx) = 0;
};

class MasterRig final : public ImGuiRig
{
public:
    explicit MasterRig (bool compact = false, bool withTape = true)
    {
        controller.emplace (*session, model, transport, [] { return 48000.0; });
        ConsoleHooks hooks;
        hooks.tape = tape.binding;
        controller->setHooks (std::move (hooks));
        model.userCompact = compact;
        services.toggleEditor = [this] (EditorRef editor) { editors.push_back (editor); };
        ConsoleFramesInput input;
        input.width = 1600;
        input.height = 900;
        area = layoutConsoleFrames (input).master;
        if (withTape) view.setSection (MasterSlot::tape, std::make_unique<TapeModule>());
    }

    Rect bound (const std::string& control) const
    {
        const auto it = bounds.find ("master." + control);
        REQUIRE (it != bounds.end());
        return it->second;
    }

    bool has (const std::string& control) const { return bounds.count ("master." + control) != 0; }

    ImVec2 centreOf (const std::string& control, float fromTop = 0.5f) const
    {
        const auto r = bound (control);
        return { static_cast<float> (r.x) + static_cast<float> (r.w) * 0.5f,
                 static_cast<float> (r.y) + static_cast<float> (r.h) * fromTop };
    }

    MasterLayout layout() const { return view.layoutFor (model, *controller, area); }

    // The model follows the session as the controller's tick does, the live fader
    // standing in for what the audio thread plays.
    void sync()
    {
        master().liveFaderDb.store (master().faderDb.load());
        model.sample (*session, Clock::now(), 1.0f / 60.0f);
    }

    MasterBusParams& master() { return session->master(); }
    // The binding the controller holds, which the strip's writes go through.
    float tapeValue (int index) const { return controller->tape().read (session->master(), index); }
    void setTape (int index, float value) { controller->tape().write (session->master(), index, value); }

    std::unique_ptr<Session> session = std::make_unique<Session>();
    Transport transport;
    ConsoleModel model;
    std::optional<ConsoleController> controller;
    FakeTape tape;
    StripServices services;
    MasterStripView view;
    ControlBounds bounds;
    Rect area;
    bool interactive = true;

    std::vector<ShownMenu> menus;
    std::vector<EditorRef> editors;

private:
    void draw (dw::Context& ctx) override
    {
        sync();
        bounds.clear();
        ConsoleFrame console { ctx, *session, model, *controller, services,
                               [this] (dusk::MenuModel menu, float x, float y) { menus.push_back ({ std::move (menu), x, y }); },
                               bounds, ImVec2 (0.0f, 0.0f), 1.0f, interactive, {} };
        view.draw (console, area);
    }
};

class FilledComp final : public MasterSection
{
public:
    void draw (MasterContext& master) override
    {
        ++draws;
        master.note ("comp", master.layout.compArea.isEmpty() ? master.layout.compCompactPill : master.layout.compArea);
    }
    int draws = 0;
};

std::vector<std::string> texts (const std::vector<dusk::MenuItem>& items)
{
    std::vector<std::string> out;
    for (const auto& item : items)
        if (item.kind != dusk::MenuItem::Kind::separator) out.push_back (item.text);
    return out;
}

void showTape (MasterRig& rig)
{
    rig.frame();
    REQUIRE (rig.layout().tapeExpandEnabled);
    REQUIRE (rig.has ("tape.input"));
}
} // namespace

TEST_CASE ("Console parameters: the master's mute, Tube EQ and tape switch", "[console][master]")
{
    Session session;
    auto& master = session.master();

    SECTION ("mute and tape are plain switches")
    {
        CHECK (applyParameter (session, { Kind::masterMute }, 1.0f));
        CHECK (master.mute.load());
        CHECK_THAT (readParameter (session, { Kind::masterMute }), WithinAbs (1.0f, 1.0e-6));
        CHECK (applyParameter (session, { Kind::masterTapeEnabled }, 1.0f));
        CHECK (master.tapeEnabled.load());
        CHECK (applyParameter (session, { Kind::masterTapeEnabled }, 0.0f));
        CHECK_FALSE (master.tapeEnabled.load());
    }
    SECTION ("a Tube EQ move engages the EQ; a frequency lands on a step, a gain stays in 0 to 10")
    {
        REQUIRE_FALSE (master.eqEnabled.load());
        CHECK (applyParameter (session, { Kind::masterEqControl, 0, (int) MasterEqControl::hfBoostFreq }, 11000.0f));
        CHECK_THAT (master.eqHfBoostFreq.load(), WithinAbs (10000.0f, 1.0e-3));
        CHECK (master.eqEnabled.load());
        CHECK (applyParameter (session, { Kind::masterEqControl, 0, (int) MasterEqControl::lfFreq }, 1.0f));
        CHECK_THAT (master.eqLfFreq.load(), WithinAbs (20.0f, 1.0e-3));
        CHECK (applyParameter (session, { Kind::masterEqControl, 0, (int) MasterEqControl::lfBoost }, 14.0f));
        CHECK_THAT (master.eqLfBoost.load(), WithinAbs (10.0f, 1.0e-6));
        CHECK_THAT (readParameter (session, { Kind::masterEqControl, 0, (int) MasterEqControl::lfBoost }),
                    WithinAbs (10.0f, 1.0e-6));
        CHECK_FALSE (applyParameter (session, { Kind::masterEqControl, 0, (int) MasterEqControl::count }, 1.0f));
        CHECK_FALSE (applyParameter (session, { Kind::masterEqControl, 0, -1 }, 1.0f));
    }
    SECTION ("Reset EQ puts every Tube EQ control back, the midrange too, and leaves the EQ as it was")
    {
        master.eqLfBoost.store (6.0f);
        master.eqHfAttenFreq.store (20000.0f);
        master.eqHfBoostBandwidth.store (0.9f);
        master.eqOutputGainDb.store (3.0f);
        master.eqMidEnabled.store (true);
        master.eqMidIn.store (false);
        master.eqMidDip.store (4.0f);
        master.eqMidHighFreq.store (5000.0f);
        master.eqEnabled.store (true);
        CHECK (applyParameter (session, { Kind::masterEqReset }, 1.0f));
        const MasterBusParams defaults;
        CHECK_THAT (master.eqLfBoost.load(), WithinAbs (defaults.eqLfBoost.load(), 1.0e-6));
        CHECK_THAT (master.eqHfAttenFreq.load(), WithinAbs (defaults.eqHfAttenFreq.load(), 1.0e-6));
        CHECK_THAT (master.eqHfBoostBandwidth.load(), WithinAbs (defaults.eqHfBoostBandwidth.load(), 1.0e-6));
        CHECK_THAT (master.eqOutputGainDb.load(), WithinAbs (0.0f, 1.0e-6));
        CHECK (master.eqMidEnabled.load() == defaults.eqMidEnabled.load());
        CHECK (master.eqMidIn.load() == defaults.eqMidIn.load());
        CHECK_THAT (master.eqMidDip.load(), WithinAbs (defaults.eqMidDip.load(), 1.0e-6));
        CHECK_THAT (master.eqMidHighFreq.load(), WithinAbs (defaults.eqMidHighFreq.load(), 1.0e-6));
        CHECK (master.eqEnabled.load());
        master.eqEnabled.store (false);
        CHECK (applyParameter (session, { Kind::masterEqReset }, 1.0f));
        CHECK_FALSE (master.eqEnabled.load());
    }
}

TEST_CASE ("Console parameters: Tape Machine 2's strip controls by host index", "[console][master][tape]")
{
    Session session;
    FakeTape tape;

    SECTION ("the binding finds each control by its symbol, outputs and the bypass left out")
    {
        const auto& b = tape.binding;
        CHECK (b.input == kInput);
        CHECK (b.output == kOutput);
        CHECK (b.bias == kBias);
        CHECK (b.autoBias == kAutoCal);
        CHECK (b.link == kAutoComp);
        CHECK (b.machine == kMachine);
        CHECK (b.speed == kSpeed);
        CHECK (b.complete());
        CHECK (b.param (kVuL) != nullptr);
        CHECK (b.param (kTapeCount) == nullptr);
        CHECK (b.param (-1) == nullptr);
    }
    SECTION ("a plug-in missing a control, or with speeds unlabelled, leaves the strip without controls")
    {
        auto params = tapeParams();
        params[kSpeed].enumLabels.pop_back();
        CHECK_FALSE (bindTape (params).complete());
        params = tapeParams();
        params[kBias].symbol = "biasAmount";
        CHECK_FALSE (bindTape (params).complete());
        CHECK_FALSE (TapeBinding {}.complete());
    }
    SECTION ("a move engages the tape; without a binding nothing is written")
    {
        tape[kAutoComp] = 0.0f;
        CHECK_FALSE (applyParameter (session, { Kind::masterTapeParam, 0, kInput }, 3.0f));
        CHECK_FALSE (session.master().tapeEnabled.load());
        CHECK (applyParameter (session, { Kind::masterTapeParam, 0, kInput }, 3.0f, &tape.binding));
        CHECK_THAT (tape[kInput], WithinAbs (3.0f, 1.0e-6));
        CHECK (session.master().tapeEnabled.load());
        CHECK_THAT (readParameter (session, { Kind::masterTapeParam, 0, kInput }, &tape.binding), WithinAbs (3.0f, 1.0e-6));
        CHECK_FALSE (applyParameter (session, { Kind::masterTapeParam, 0, kTapeCount }, 1.0f, &tape.binding));
    }
    SECTION ("linked, OUTPUT moves INPUT the other way and reads as its opposite")
    {
        tape[kAutoComp] = 1.0f;
        tape[kOutput] = 2.0f;
        CHECK (applyParameter (session, { Kind::masterTapeParam, 0, kOutput }, 4.0f, &tape.binding));
        CHECK_THAT (tape[kInput], WithinAbs (-4.0f, 1.0e-6));
        CHECK_THAT (tape[kOutput], WithinAbs (2.0f, 1.0e-6));
        CHECK_THAT (readParameter (session, { Kind::masterTapeParam, 0, kOutput }, &tape.binding), WithinAbs (4.0f, 1.0e-6));
        tape[kAutoComp] = 0.0f;
        CHECK_THAT (readParameter (session, { Kind::masterTapeParam, 0, kOutput }, &tape.binding), WithinAbs (2.0f, 1.0e-6));
    }
    SECTION ("with AUTO BIAS on a hand-set bias is refused")
    {
        tape[kAutoCal] = 1.0f;
        CHECK_FALSE (applyParameter (session, { Kind::masterTapeParam, 0, kBias }, 70.0f, &tape.binding));
        CHECK_THAT (tape[kBias], WithinAbs (50.0f, 1.0e-6));
        CHECK_FALSE (session.master().tapeEnabled.load());
        tape[kAutoCal] = 0.0f;
        CHECK (applyParameter (session, { Kind::masterTapeParam, 0, kBias }, 70.0f, &tape.binding));
        CHECK_THAT (tape[kBias], WithinAbs (70.0f, 1.0e-6));
    }
}

#if DUSKSTUDIO_HAS_DUSK_DSP
TEST_CASE ("Console parameters: the tape binding over the master's real Tape Machine 2", "[console][master][tape]")
{
    MasterTape plugin;
    Session session;
    auto tape = bindTape (plugin.plugin().params());
    REQUIRE (tape.complete());
    tape.read = [&plugin] (const MasterBusParams& master, int index) { return plugin.sessionValue (master, index); };
    tape.write = [&plugin] (MasterBusParams& master, int index, float value)
    { plugin.setSessionValue (master, index, value); };

    const auto& speeds = tape.params[(size_t) tape.speed].enumLabels;
    CHECK (std::find (speeds.begin(), speeds.end(), "3.75 IPS") != speeds.end());
    CHECK (std::find (speeds.begin(), speeds.end(), "15 IPS") != speeds.end());

    auto& params = session.master().tape;
    params.autoComp.store (false);
    CHECK (applyParameter (session, { Kind::masterTapeParam, 0, tape.input }, 4.5f, &tape));
    CHECK_THAT (params.inputGainDb.load(), WithinAbs (4.5f, 1.0e-6));
    CHECK (session.master().tapeEnabled.load());
    CHECK (applyParameter (session, { Kind::masterTapeParam, 0, tape.link }, 1.0f, &tape));
    CHECK (params.autoComp.load());
    CHECK (applyParameter (session, { Kind::masterTapeParam, 0, tape.output }, 3.0f, &tape));
    CHECK_THAT (params.inputGainDb.load(), WithinAbs (-3.0f, 1.0e-6));
    CHECK (applyParameter (session, { Kind::masterTapeParam, 0, tape.machine },
                           tape.params[(size_t) tape.machine].enumValues[1], &tape));
    CHECK (params.machine.load() == 1);
    params.autoCal.store (true);
    CHECK_FALSE (applyParameter (session, { Kind::masterTapeParam, 0, tape.bias }, 80.0f, &tape));
}
#endif

TEST_CASE ("Console model: the tape's record VUs rise with the tape in and rest with it out", "[console][master][tape]")
{
    Session session;
    ConsoleModel model;
    NeedleReadings readings;
    readings.tapeRecord = [] { return std::array<float, 2> { 0.25f, 0.05f }; };
    const auto run = [&]
    {
        for (int i = 0; i < 60; ++i)
            model.sample (session, Clock::now(), 1.0f / 30.0f, readings);
    };

    run();
    CHECK_THAT (model.tape().recordL.position, WithinAbs (-1.0f, 1.0e-3));
    session.master().tapeEnabled.store (true);
    run();
    CHECK (model.tape().recordL.position > model.tape().recordR.position);
    CHECK (model.tape().recordR.position > -0.9f);
    session.master().tapeEnabled.store (false);
    run();
    CHECK_THAT (model.tape().recordL.position, WithinAbs (-1.0f, 1.0e-2));
}

TEST_CASE ("Native master strip: every control is in the registry where the layout puts it", "[console][imgui][master]")
{
    SECTION ("full")
    {
        MasterRig rig;
        rig.frame();
        REQUIRE (rig.vertices > 0);
        const auto layout = rig.layout();
        const auto placed = [&rig] (const Rect& r) { return Rect { rig.area.x + r.x, rig.area.y + r.y, r.w, r.h }; };
        CHECK (rig.bound ("vu") == placed (layout.vu));
        CHECK (rig.bound ("eq") == placed (layout.eqArea));
        CHECK (rig.bound ("comp") == placed (layout.compArea));
        CHECK (rig.bound ("tape") == placed (layout.tapeArea));
        CHECK (rig.bound ("tape.expand") == placed (layout.tapeExpand));
        CHECK (rig.bound ("fader") == placed (layout.fader));
        CHECK (rig.bound ("fader.value") == placed (layout.faderValue));
        CHECK (rig.bound ("mute") == placed (layout.mute));
        CHECK (rig.bound ("automation") == placed (layout.autoMode));
        CHECK (rig.bound ("mono") == placed (layout.monoStereo));
        CHECK (rig.bound ("meter") == placed (layout.meter));
        CHECK (rig.bound ("peak") == placed (layout.peakReadout));
        for (int control = 0; control < (int) MasterEqControl::count; ++control)
        {
            const std::string name = std::string ("eq.") + masterEqName ((MasterEqControl) control);
            INFO (name);
            for (const auto& id : { name, name + ".value" })
            {
                const auto r = rig.bound (id);
                CHECK_FALSE (r.isEmpty());
                CHECK (r.x >= rig.bound ("eq").x);
                CHECK (r.right() <= rig.bound ("eq").right());
                CHECK (r.y >= rig.bound ("eq").y);
                CHECK (r.bottom() <= rig.bound ("eq").bottom());
            }
            // The dial: the square over a 14 px value line.
            CHECK (rig.bound (name).w == 24);
            CHECK (rig.bound (name).h == 24);
            CHECK (rig.bound (name + ".value").h == 14);
            CHECK (rig.bound (name + ".value").y == rig.bound (name).bottom());
        }
        CHECK (rig.bound ("eq.lfBoost").y < rig.bound ("eq.hfBoost").y);
        CHECK (rig.bound ("tape.swiss") == placed (layout.tapeSwiss));
        CHECK (rig.bound ("tape.american") == placed (layout.tapeAmerican));
        CHECK (rig.has ("tape.input"));
        for (const char* control : { "eq.enabled", "eq.editor", "comp.editor", "tape.enabled", "tape.editor" })
        {
            INFO (control);
            const auto r = rig.bound (control);
            CHECK (r.x >= rig.area.x);
            CHECK (r.right() <= rig.area.right());
        }
    }
    SECTION ("compact: the EQ, COMP and TAPE are pills and the knobs are gone")
    {
        MasterRig rig (true);
        rig.frame();
        const auto layout = rig.layout();
        const auto placed = [&rig] (const Rect& r) { return Rect { rig.area.x + r.x, rig.area.y + r.y, r.w, r.h }; };
        CHECK (rig.bound ("eq") == placed (layout.eqCompactPill));
        CHECK (rig.bound ("comp") == placed (layout.compCompactPill));
        CHECK (rig.bound ("tape") == placed (layout.tapeCompactPill));
        CHECK (rig.has ("eq.enabled"));
        CHECK (rig.has ("tape.enabled"));
        CHECK (rig.has ("fader"));
        CHECK_FALSE (rig.has ("eq.lfBoost"));
        CHECK_FALSE (rig.has ("tape.expand"));
        CHECK_FALSE (rig.has ("tape.swiss"));
        CHECK_FALSE (rig.has ("tape.american"));
        CHECK_FALSE (rig.has ("tape.input"));
        CHECK (rig.bound ("vu").h < 80);
    }
    SECTION ("without Tape Machine 2's controls the TAPE header has no +")
    {
        MasterRig rig;
        ConsoleHooks hooks;
        rig.controller->setHooks (std::move (hooks));
        rig.frame();
        CHECK (rig.has ("tape.enabled"));
        CHECK_FALSE (rig.has ("tape.expand"));
        CHECK_FALSE (rig.has ("tape.swiss"));
    }
}

TEST_CASE ("Native master strip: the fader writes through the controller, READ locks it alone",
           "[console][imgui][master]")
{
    MasterRig rig;
    rig.frame();

    SECTION ("a press near the top of the fader raises it")
    {
        rig.click (rig.centreOf ("fader", 0.02f));
        CHECK (rig.master().faderDb.load() > 6.0f);
        CHECK_FALSE (rig.master().faderTouched.load());
    }
    SECTION ("a typed level")
    {
        rig.click (rig.centreOf ("fader.value"));
        CHECK (rig.view.capturesKeyboard());
        rig.type ("-6");
        CHECK_THAT (rig.master().faderDb.load(), WithinAbs (-6.0f, 1.0e-4));
        CHECK_FALSE (rig.view.capturesKeyboard());
    }
    SECTION ("READ plays the fader's lane; M and MONO still switch")
    {
        rig.master().automationMode.store ((int) AutomationMode::Read);
        rig.click (rig.centreOf ("fader", 0.02f));
        CHECK_THAT (rig.master().faderDb.load(), WithinAbs (0.0f, 1.0e-6));
        rig.click (rig.centreOf ("mute"));
        CHECK (rig.master().mute.load());
        rig.click (rig.centreOf ("mono"));
        CHECK (rig.master().monoSum.load());
    }
    SECTION ("while covered the strip takes no input")
    {
        rig.interactive = false;
        rig.click (rig.centreOf ("fader", 0.02f));
        rig.click (rig.centreOf ("mute"));
        rig.click (rig.centreOf ("eq.editor"));
        rig.click (rig.centreOf ("tape.enabled"));
        rig.click (rig.centreOf ("automation"));
        CHECK_THAT (rig.master().faderDb.load(), WithinAbs (0.0f, 1.0e-6));
        CHECK_FALSE (rig.master().mute.load());
        CHECK_FALSE (rig.master().tapeEnabled.load());
        CHECK (rig.menus.empty());
        CHECK (rig.editors.empty());
    }
}

TEST_CASE ("Native master strip: a fader the layout loses mid-drag ends its touch once", "[console][imgui][master]")
{
    MasterRig rig (true);
    rig.frame();
    const auto at = rig.centreOf ("fader", 0.5f);
    rig.moveTo (at);
    ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, true);
    rig.frame();
    REQUIRE (rig.master().faderTouched.load());

    // The window comes down past where compact mode has room for the fader.
    const auto full = rig.area;
    rig.area.h = 200;
    rig.frame();
    REQUIRE (rig.layout().fader.isEmpty());
    CHECK_FALSE (rig.master().faderTouched.load());
    const float dropped = rig.master().faderDb.load();

    rig.area = full;
    ImGui::GetIO().AddMousePosEvent (at.x, at.y - 80.0f);
    rig.frames (2);
    CHECK_FALSE (rig.master().faderTouched.load());
    CHECK_THAT (rig.master().faderDb.load(), WithinAbs (dropped, 1.0e-6));
    ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, false);
    rig.frames (2);
    CHECK_FALSE (rig.master().faderTouched.load());
}

TEST_CASE ("Native master strip: M, MONO/STEREO, the automation mode and fader learn", "[console][imgui][master]")
{
    MasterRig rig;
    rig.frame();

    SECTION ("M and MONO toggle")
    {
        rig.click (rig.centreOf ("mute"));
        CHECK (rig.master().mute.load());
        rig.click (rig.centreOf ("mute"));
        CHECK_FALSE (rig.master().mute.load());
        rig.click (rig.centreOf ("mono"));
        CHECK (rig.master().monoSum.load());
        rig.click (rig.centreOf ("mono"));
        CHECK_FALSE (rig.master().monoSum.load());
    }
    SECTION ("the automation mode picks a mode")
    {
        rig.click (rig.centreOf ("automation"));
        REQUIRE (rig.menus.size() == 1);
        CHECK (rig.menus.front().menu.find (1)->ticked);
        CHECK (rig.menus.front().menu.trigger (3));
        CHECK (rig.master().automationMode.load() == (int) AutomationMode::Write);
    }
    SECTION ("the fader's right-click is its MIDI learn")
    {
        rig.click (rig.centreOf ("fader"), ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 1);
        CHECK (rig.menus.front().menu.findText ("MIDI Learn (this track)...") != nullptr);
    }
}

TEST_CASE ("Native master strip: the Tube EQ's knobs, readouts and header", "[console][imgui][master]")
{
    MasterRig rig;
    rig.frame();

    SECTION ("a drag up on LF BOOST raises it and engages the EQ")
    {
        rig.drag (rig.centreOf ("eq.lfBoost"), 40.0f);
        CHECK (rig.master().eqLfBoost.load() > 1.0f);
        CHECK (rig.master().eqEnabled.load());
        CHECK_THAT (rig.master().eqHfBoost.load(), WithinAbs (0.0f, 1.0e-6));
    }
    SECTION ("a stepped frequency turns a step at a time")
    {
        rig.drag (rig.centreOf ("eq.lfFreq"), 60.0f);
        CHECK_THAT (rig.master().eqLfFreq.load(), WithinAbs (100.0f, 1.0e-3));
    }
    SECTION ("typed values: a frequency lands on its step, a gain stays in range")
    {
        rig.click (rig.centreOf ("eq.hfBoostFreq.value"));
        rig.type ("12k");
        CHECK_THAT (rig.master().eqHfBoostFreq.load(), WithinAbs (12000.0f, 1.0e-3));
        rig.click (rig.centreOf ("eq.lfFreq.value"));
        rig.type ("25 Hz");
        CHECK_THAT (rig.master().eqLfFreq.load(), WithinAbs (20.0f, 1.0e-3));
        rig.click (rig.centreOf ("eq.hfAtten.value"));
        rig.type ("+12");
        CHECK_THAT (rig.master().eqHfAtten.load(), WithinAbs (10.0f, 1.0e-6));
    }
    SECTION ("the readouts read as the JUCE strip's")
    {
        CHECK (mastereq::text ((int) MasterEqControl::lfFreq, 2.0f) == "60 Hz");
        CHECK (mastereq::text ((int) MasterEqControl::hfBoostFreq, 3.0f) == "8k");
        CHECK (mastereq::text ((int) MasterEqControl::hfAttenFreq, 2.0f) == "20k");
        CHECK (mastereq::text ((int) MasterEqControl::lfBoost, 2.5f) == "2.5");
        float knob = -1.0f;
        CHECK_FALSE (mastereq::parse ((int) MasterEqControl::lfFreq, "off", knob));
        CHECK_FALSE (mastereq::parse ((int) MasterEqControl::lfBoost, "loud", knob));
    }
    SECTION ("the header's lamp bypasses and its label opens the Tube editor")
    {
        rig.click (rig.centreOf ("eq.enabled"));
        CHECK (rig.master().eqEnabled.load());
        rig.click (rig.centreOf ("eq.enabled"));
        CHECK_FALSE (rig.master().eqEnabled.load());
        rig.click (rig.centreOf ("eq.editor"));
        CHECK (rig.editors == std::vector<EditorRef> { { EditorKind::masterEq, 0 } });
    }
    SECTION ("the header's menu resets the EQ and opens the editor")
    {
        rig.master().eqLfBoost.store (5.0f);
        rig.master().eqMidDip.store (3.0f);
        rig.master().eqEnabled.store (true);
        rig.click (rig.centreOf ("eq.editor"), ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 1);
        const auto& menu = rig.menus.front().menu;
        CHECK (texts (menu.items()) == std::vector<std::string> { "Reset EQ", "Open editor..." });
        CHECK (menu.trigger (menus::kEqHeaderReset));
        CHECK_THAT (rig.master().eqLfBoost.load(), WithinAbs (0.0f, 1.0e-6));
        CHECK_THAT (rig.master().eqMidDip.load(), WithinAbs (0.0f, 1.0e-6));
        CHECK (rig.master().eqEnabled.load());
        CHECK (menu.trigger (menus::kEqHeaderEditor));
        CHECK (rig.editors == std::vector<EditorRef> { { EditorKind::masterEq, 0 } });
    }
    SECTION ("LF BOOST and HF BST take MIDI learn; the knobs no binding reaches open nothing")
    {
        for (const char* control : { "eq.lfBoost", "eq.hfBoost" })
        {
            INFO (control);
            rig.menus.clear();
            rig.click (rig.centreOf (control), ImGuiMouseButton_Right);
            REQUIRE (rig.menus.size() == 1);
            CHECK (rig.menus.front().menu.findText ("MIDI Learn (this track)...") != nullptr);
        }
        rig.menus.clear();
        rig.click (rig.centreOf ("eq.lfAtten"), ImGuiMouseButton_Right);
        CHECK (rig.menus.empty());
    }
}

TEST_CASE ("Native master strip: the COMP slot", "[console][imgui][master]")
{
    SECTION ("empty, its header opens the master compressor's editor")
    {
        MasterRig rig;
        CHECK (rig.view.section (MasterSlot::comp) == nullptr);
        rig.frame();
        rig.click (rig.centreOf ("comp.editor"));
        CHECK (rig.editors == std::vector<EditorRef> { { EditorKind::masterComp, 0 } });
    }
    SECTION ("a section draws in place of the placeholder")
    {
        MasterRig rig;
        auto section = std::make_unique<FilledComp>();
        auto* filled = section.get();
        rig.view.setSection (MasterSlot::comp, std::move (section));
        rig.frame();
        CHECK (filled->draws == 1);
        CHECK (rig.has ("comp"));
        CHECK_FALSE (rig.has ("comp.editor"));
    }
}

TEST_CASE ("Native master strip: the TAPE pill", "[console][imgui][master][tape]")
{
    SECTION ("without the module a plate opens the tape's editor")
    {
        MasterRig rig (false, false);
        rig.frame();
        CHECK_FALSE (rig.has ("tape.expand"));
        rig.click (rig.centreOf ("tape.editor"));
        CHECK (rig.editors == std::vector<EditorRef> { { EditorKind::masterTape, 0 } });
    }
    for (const bool compact : { false, true })
    {
        DYNAMIC_SECTION ((compact ? "compact" : "regular") << ": the lamp engages, the label opens, the menu opens")
        {
            MasterRig rig (compact);
            rig.frame();
            rig.click (rig.centreOf ("tape.enabled"));
            CHECK (rig.master().tapeEnabled.load());
            rig.click (rig.centreOf ("tape.enabled"));
            CHECK_FALSE (rig.master().tapeEnabled.load());
            rig.click (rig.centreOf ("tape.editor"));
            CHECK (rig.editors == std::vector<EditorRef> { { EditorKind::masterTape, 0 } });
            rig.click (rig.centreOf ("tape.editor"), ImGuiMouseButton_Right);
            REQUIRE (rig.menus.size() == 1);
            CHECK (texts (rig.menus.front().menu.items()) == std::vector<std::string> { "Open editor..." });
            CHECK (rig.menus.front().menu.trigger (menus::kTapeEditor));
            CHECK (rig.editors.size() == 2);
        }
    }
}

TEST_CASE ("Native master strip: the tape controls", "[console][imgui][master][tape]")
{
    MasterRig rig;
    showTape (rig);
    const auto tapeArea = rig.bound ("tape");

    SECTION ("open from the start inside the module; - folds them away under SWISS | AMERICAN and + brings them back")
    {
        for (const char* control : { "tape.swiss", "tape.american", "tape.recordL", "tape.recordR", "tape.input",
                                     "tape.input.value", "tape.bias", "tape.bias.value", "tape.output",
                                     "tape.output.value", "tape.speed", "tape.link", "tape.autoBias" })
        {
            INFO (control);
            const auto r = rig.bound (control);
            CHECK_FALSE (r.isEmpty());
            CHECK (r.x >= tapeArea.x);
            CHECK (r.right() <= tapeArea.right());
            CHECK (r.y >= tapeArea.y);
            CHECK (r.bottom() <= tapeArea.bottom());
        }
        const auto header = rig.bound ("tape.enabled").getUnion (rig.bound ("tape.editor"));
        const auto swiss = rig.bound ("tape.swiss"), american = rig.bound ("tape.american");
        CHECK (swiss.centreY() == header.centreY());
        CHECK (swiss.x >= header.right());
        CHECK (american.y == swiss.y);
        CHECK (american.x >= swiss.right());
        CHECK (rig.bound ("tape.recordL").y > swiss.bottom());
        const int faderTop = rig.bound ("fader").y;
        CHECK (faderTop > tapeArea.bottom());

        rig.click (rig.centreOf ("tape.expand"));
        CHECK_FALSE (rig.has ("tape.input"));
        CHECK (rig.bound ("tape.swiss") == swiss);
        CHECK (rig.bound ("tape.american") == american);
        CHECK (rig.bound ("tape").bottom() >= american.bottom());
        CHECK (rig.bound ("fader").y < faderTop);
        rig.click (rig.centreOf ("tape.expand"));
        CHECK (rig.has ("tape.input"));
        CHECK_FALSE (rig.view.section (MasterSlot::tape) == nullptr);
    }
    SECTION ("SWISS and AMERICAN pick the machine and engage the tape, with the controls open or folded")
    {
        rig.click (rig.centreOf ("tape.american"));
        CHECK_THAT (rig.tapeValue (kMachine), WithinAbs (1.0f, 1.0e-6));
        CHECK (rig.master().tapeEnabled.load());
        rig.click (rig.centreOf ("tape.swiss"));
        CHECK_THAT (rig.tapeValue (kMachine), WithinAbs (0.0f, 1.0e-6));
        rig.click (rig.centreOf ("tape.expand"));
        REQUIRE_FALSE (rig.has ("tape.input"));
        rig.click (rig.centreOf ("tape.american"));
        CHECK_THAT (rig.tapeValue (kMachine), WithinAbs (1.0f, 1.0e-6));
    }
    SECTION ("INPUT turns, and OUTPUT linked moves INPUT the other way")
    {
        rig.setTape (kAutoComp, 0.0f);
        rig.drag (rig.centreOf ("tape.input"), 40.0f);
        CHECK (rig.tapeValue (kInput) > 1.0f);
        CHECK (rig.master().tapeEnabled.load());
        rig.setTape (kAutoComp, 1.0f);
        rig.click (rig.centreOf ("tape.output.value"));
        rig.type ("4");
        CHECK_THAT (rig.tapeValue (kInput), WithinAbs (-4.0f, 1.0e-6));
        CHECK_THAT (rig.tapeValue (kOutput), WithinAbs (0.0f, 1.0e-6));
    }
    SECTION ("the lock links the gains")
    {
        rig.setTape (kAutoComp, 0.0f);
        rig.click (rig.centreOf ("tape.link"));
        CHECK_THAT (rig.tapeValue (kAutoComp), WithinAbs (1.0f, 1.0e-6));
        rig.click (rig.centreOf ("tape.link"));
        CHECK_THAT (rig.tapeValue (kAutoComp), WithinAbs (0.0f, 1.0e-6));
    }
    SECTION ("AUTO BIAS holds BIAS; off, BIAS turns and reads as its offset")
    {
        rig.setTape (kAutoCal, 1.0f);
        rig.drag (rig.centreOf ("tape.bias"), 40.0f);
        CHECK_THAT (rig.tapeValue (kBias), WithinAbs (50.0f, 1.0e-6));
        CHECK (valuetext::tapeDial (rig.controller->tape(), kBias, true, 50.0f) == "AUTO");
        rig.click (rig.centreOf ("tape.autoBias"));
        CHECK_THAT (rig.tapeValue (kAutoCal), WithinAbs (0.0f, 1.0e-6));
        rig.click (rig.centreOf ("tape.bias.value"));
        rig.type ("+12");
        CHECK_THAT (rig.tapeValue (kBias), WithinAbs (62.0f, 1.0e-4));
        CHECK (valuetext::tapeDial (rig.controller->tape(), kBias, false, 62.0f) == "+12%");
        CHECK (valuetext::tapeDial (rig.controller->tape(), kBias, false, 41.0f) == "-9%");
    }
    SECTION ("the speed list: 3.75 only on the American deck, and the Swiss deck's 15*")
    {
        rig.click (rig.centreOf ("tape.speed"));
        REQUIRE (rig.menus.size() == 1);
        const auto& menu = rig.menus.front().menu;
        CHECK (texts (menu.items()) == std::vector<std::string> { "7.5", "15", "30", "3.75" });
        CHECK (menu.find (2)->ticked);
        CHECK_FALSE (menu.find (4)->enabled);
        CHECK (menu.trigger (3));
        CHECK_THAT (rig.tapeValue (kSpeed), WithinAbs (2.0f, 1.0e-6));
        CHECK (rig.master().tapeEnabled.load());

        const auto& binding = rig.controller->tape();
        CHECK (valuetext::tapeSpeed (binding, 3.0f, false) == "15*");
        CHECK (valuetext::tapeSpeed (binding, 3.0f, true) == "3.75");
        CHECK (valuetext::tapeSpeed (binding, 0.0f, false) == "7.5");
        CHECK (menus::tapeSpeedMenu (binding, 3.0f, true, {}).find (4)->enabled);
    }
    SECTION ("the dials take no input while the console is covered")
    {
        rig.interactive = false;
        rig.drag (rig.centreOf ("tape.input"), 40.0f);
        rig.click (rig.centreOf ("tape.american"));
        rig.click (rig.centreOf ("tape.speed"));
        CHECK_THAT (rig.tapeValue (kInput), WithinAbs (0.0f, 1.0e-6));
        CHECK_THAT (rig.tapeValue (kMachine), WithinAbs (0.0f, 1.0e-6));
        CHECK (rig.menus.empty());
        CHECK_FALSE (rig.master().tapeEnabled.load());
    }
}

TEST_CASE ("Native master strip: the stamp follows the tape controls", "[console][imgui][master][tape]")
{
    MasterRig rig;
    rig.frame();
    const auto stampOf = [&rig]
    {
        imgui::StampHash hash;
        rig.view.stamp (hash, *rig.session, rig.model, *rig.controller);
        return hash.value;
    };
    const auto before = stampOf();
    rig.setTape (kInput, 3.0f);
    const auto moved = stampOf();
    CHECK (moved != before);
    rig.click (rig.centreOf ("tape.expand"));
    CHECK (stampOf() != moved);
}
