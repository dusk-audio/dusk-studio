#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "engine/Transport.h"
#include "foundation/MenuModel.h"
#include "session/Session.h"
#include "ui/console/BusStripView.h"
#include "ui/console/ConsoleController.h"
#include "ui/console/ConsoleEditors.h"
#include "ui/console/ConsoleMenus.h"
#include "ui/console/ConsoleModel.h"
#include "ui/console/ConsoleParameters.h"
#include "ui/console/StripLayout.h"
#include "ui/imgui/BusEqView.h"
#include "ui/imgui/DuskTheme.h"
#include "ui/imgui/PanelText.h"

#include <DuskWidgets.hpp>
#include <src/Resources.hpp>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// One native bus strip and the bus EQ panel drawn headlessly: no window and no GL.
// Pointer and keys go through Dear ImGui's own input queue; what is asserted is what
// reaches the session through the console controller, which menus and editors the
// strip asks for, and where it says its controls are.

namespace dw = DuskWidgets;
using namespace duskstudio;
using namespace duskstudio::console;
using Catch::Matchers::WithinAbs;

namespace
{
constexpr int kBus = 2;

// How far from the middle of `r` the opaque vertices reddish enough to be the pan
// dial's body reach.
float redReach (const Rect& r)
{
    const ImVec2 centre { static_cast<float> (r.x) + static_cast<float> (r.w) * 0.5f,
                          static_cast<float> (r.y) + static_cast<float> (r.h) * 0.5f };
    const auto channel = [] (ImU32 c, int shift) { return static_cast<int> ((c >> shift) & 0xff); };
    float reach = 0.0f;
    const auto* data = ImGui::GetDrawData();
    for (int list = 0; list < data->CmdListsCount; ++list)
        for (const auto& v : data->CmdLists[list]->VtxBuffer)
        {
            if (v.pos.x < static_cast<float> (r.x) || v.pos.x > static_cast<float> (r.right())
                || v.pos.y < static_cast<float> (r.y) || v.pos.y > static_cast<float> (r.bottom())
                || channel (v.col, IM_COL32_A_SHIFT) != 255)
                continue;
            const int red = channel (v.col, IM_COL32_R_SHIFT);
            if (red > channel (v.col, IM_COL32_G_SHIFT) + 40 && red > channel (v.col, IM_COL32_B_SHIFT) + 40)
                reach = std::max (reach, std::hypot (v.pos.x - centre.x, v.pos.y - centre.y));
        }
    return reach;
}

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
        io.Fonts->Flags |= ImFontAtlasFlags_NoBakedLines;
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
        ctx.theme = &imgui::consolePalette (light).widgets;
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

    void doubleClick (ImVec2 at)
    {
        moveTo (at);
        frames (30);
        for (int i = 0; i < 2; ++i)
        {
            ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, true);
            frame();
            ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, false);
            frame();
        }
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
    bool light = false;

protected:
    virtual void draw (dw::Context& ctx) = 0;
};

class BusRig final : public ImGuiRig
{
public:
    explicit BusRig (bool compact = false)
    {
        controller.emplace (*session, model, transport, [] { return 48000.0; });
        model.userCompact = compact;
        services.toggleEditor = [this] (EditorRef editor) { editors.push_back (editor); };
        services.renameBus = [this] (int bus, const std::string& name) { renames.emplace_back (bus, name); };
        services.busColour = [this] (int bus, std::uint32_t argb) { colours.emplace_back (bus, argb); };
        ConsoleFramesInput input;
        input.width = 1600;
        input.height = 900;
        area = layoutConsoleFrames (input).bus[(size_t) kBus];
    }

    Rect bound (const std::string& control) const
    {
        const auto it = bounds.find ("bus." + std::to_string (kBus) + "." + control);
        REQUIRE (it != bounds.end());
        return it->second;
    }

    bool has (const std::string& control) const
    {
        return bounds.count ("bus." + std::to_string (kBus) + "." + control) != 0;
    }

    ImVec2 centreOf (const std::string& control, float fromTop = 0.5f) const
    {
        const auto r = bound (control);
        return { static_cast<float> (r.x) + static_cast<float> (r.w) * 0.5f,
                 static_cast<float> (r.y) + static_cast<float> (r.h) * fromTop };
    }

    // The model follows the session as the controller's tick does, the live values
    // standing in for what the audio thread plays.
    void sync()
    {
        auto& strip = session->bus (kBus).strip;
        strip.liveFaderDb.store (strip.faderDb.load());
        strip.livePan.store (strip.pan.load());
        strip.liveMute.store (strip.mute.load());
        model.sample (*session, Clock::now(), 1.0f / 60.0f);
    }

    BusParams& strip() { return session->bus (kBus).strip; }

    std::unique_ptr<Session> session = std::make_unique<Session>();
    Transport transport;
    ConsoleModel model;
    std::optional<ConsoleController> controller;
    StripServices services;
    BusStripView view { kBus };
    ControlBounds bounds;
    Rect area;
    bool interactive = true;

    std::vector<ShownMenu> menus;
    std::vector<EditorRef> editors;
    std::vector<std::pair<int, std::string>> renames;
    std::vector<std::pair<int, std::uint32_t>> colours;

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

class FilledComp final : public BusSection
{
public:
    void draw (BusContext& bus) override
    {
        ++draws;
        bus.note ("comp", bus.layout.compArea.isEmpty() ? bus.layout.compCompactPill : bus.layout.compArea);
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
} // namespace

TEST_CASE ("Native bus strip: every control is in the registry where the layout puts it", "[console][imgui][bus]")
{
    SECTION ("full")
    {
        BusRig rig;
        rig.frame();
        REQUIRE (rig.vertices > 0);
        const auto layout = rig.view.layoutFor (rig.model, rig.area);
        const auto placed = [&rig] (const Rect& r) { return Rect { rig.area.x + r.x, rig.area.y + r.y, r.w, r.h }; };
        CHECK (rig.bound ("name") == placed (layout.name));
        CHECK (rig.bound ("vu") == placed (layout.vu));
        CHECK (rig.bound ("eq") == placed (layout.eqArea));
        CHECK (rig.bound ("comp") == placed (layout.compArea));
        CHECK (rig.bound ("fader") == placed (layout.fader));
        CHECK (rig.bound ("fader.value") == placed (layout.faderValue));
        CHECK (rig.bound ("mute") == placed (layout.mute));
        CHECK (rig.bound ("solo") == placed (layout.solo));
        CHECK (rig.bound ("automation") == placed (layout.autoMode));
        CHECK (rig.bound ("meter") == placed (layout.meter));
        CHECK (rig.bound ("peak") == placed (layout.peakReadout));
        for (const char* control : { "eq.enabled", "eq.editor", "eq.hpf", "eq.lf", "eq.mid", "eq.hf", "eq.hpf.value",
                                     "eq.lf.value", "eq.mid.value", "eq.hf.value", "comp.editor", "pan" })
        {
            INFO (control);
            const auto r = rig.bound (control);
            CHECK_FALSE (r.isEmpty());
            CHECK (r.x >= rig.area.x);
            CHECK (r.right() <= rig.area.right());
            CHECK (r.y >= rig.area.y);
            CHECK (r.bottom() <= rig.area.bottom());
        }
        CHECK (rig.bound ("eq.lf").getUnion (rig.bound ("eq.hf")).y >= rig.bound ("eq").y);

        // The dials: the square over a 14 px value line, the well 2 px inside it and
        // the dome 0.94 of the well.
        for (const char* control : { "eq.hpf", "eq.lf", "eq.mid", "eq.hf" })
        {
            INFO (control);
            CHECK (rig.bound (control).w == 28);
            CHECK (rig.bound (control).h == 28);
        }
        CHECK (rig.bound ("pan").w == 26);
        CHECK (rig.bound ("pan").h == 26);
        CHECK (redReach (rig.bound ("pan")) > 9.5f);
        CHECK (redReach (rig.bound ("pan")) < 10.5f);
    }
    SECTION ("compact: the EQ and COMP are pills and the knobs are gone")
    {
        BusRig rig (true);
        rig.frame();
        const auto layout = rig.view.layoutFor (rig.model, rig.area);
        CHECK (rig.bound ("eq") == Rect { rig.area.x + layout.eqCompactPill.x, rig.area.y + layout.eqCompactPill.y,
                                          layout.eqCompactPill.w, layout.eqCompactPill.h });
        CHECK (rig.has ("eq.enabled"));
        CHECK (rig.has ("comp"));
        CHECK (rig.has ("fader"));
        CHECK_FALSE (rig.has ("eq.lf"));
        CHECK_FALSE (rig.has ("eq.hpf"));
        CHECK (rig.bound ("vu").h < 80);
    }
}

TEST_CASE ("Native bus strip: the fader and pan write through the controller, READ locks them", "[console][imgui][bus]")
{
    BusRig rig;
    rig.frame();

    SECTION ("a press near the top of the fader raises it")
    {
        rig.click (rig.centreOf ("fader", 0.02f));
        CHECK (rig.strip().faderDb.load() > 6.0f);
        CHECK_FALSE (rig.strip().faderTouched.load());
    }
    SECTION ("a typed level")
    {
        rig.click (rig.centreOf ("fader.value"));
        CHECK (rig.view.capturesKeyboard());
        rig.type ("-6");
        CHECK_THAT (rig.strip().faderDb.load(), WithinAbs (-6.0f, 1.0e-4));
        CHECK_FALSE (rig.view.capturesKeyboard());
    }
    SECTION ("a drag up turns the pan right")
    {
        rig.drag (rig.centreOf ("pan"), 40.0f);
        CHECK (rig.strip().pan.load() > 0.3f);
        CHECK_FALSE (rig.strip().panTouched.load());
    }
    SECTION ("READ plays the lanes: fader, pan and mute take nothing, solo still does")
    {
        rig.strip().automationMode.store ((int) AutomationMode::Read);
        rig.click (rig.centreOf ("fader", 0.02f));
        rig.drag (rig.centreOf ("pan"), 40.0f);
        rig.click (rig.centreOf ("mute"));
        CHECK_THAT (rig.strip().faderDb.load(), WithinAbs (0.0f, 1.0e-6));
        CHECK_THAT (rig.strip().pan.load(), WithinAbs (0.0f, 1.0e-6));
        CHECK_FALSE (rig.strip().mute.load());
        rig.click (rig.centreOf ("solo"));
        CHECK (rig.strip().solo.load());
    }
    SECTION ("while covered the strip takes no input")
    {
        rig.interactive = false;
        rig.click (rig.centreOf ("fader", 0.02f));
        rig.click (rig.centreOf ("name"), ImGuiMouseButton_Right);
        rig.click (rig.centreOf ("eq.editor"));
        CHECK_THAT (rig.strip().faderDb.load(), WithinAbs (0.0f, 1.0e-6));
        CHECK (rig.menus.empty());
        CHECK (rig.editors.empty());
    }
}

TEST_CASE ("Native bus strip: M and S, the solo through the session's solo count", "[console][imgui][bus]")
{
    BusRig rig;
    rig.frame();
    rig.click (rig.centreOf ("mute"));
    CHECK (rig.strip().mute.load());
    rig.click (rig.centreOf ("solo"));
    CHECK (rig.strip().solo.load());
    CHECK (rig.session->anyBusSoloed());
    rig.click (rig.centreOf ("solo"));
    CHECK_FALSE (rig.strip().solo.load());
    CHECK_FALSE (rig.session->anyBusSoloed());
}

TEST_CASE ("Console parameters: a bus solo keeps the session's solo count", "[console][bus]")
{
    Session session;
    CHECK (applyParameter (session, { Parameter::Kind::busSolo, 1, 0 }, 1.0f));
    CHECK (applyParameter (session, { Parameter::Kind::busSolo, 1, 0 }, 1.0f));
    CHECK (session.anyBusSoloed());
    CHECK (applyParameter (session, { Parameter::Kind::busSolo, 1, 0 }, 0.0f));
    CHECK_FALSE (session.anyBusSoloed());
    CHECK_FALSE (applyParameter (session, { Parameter::Kind::busSolo, SessionLayout::kNumBuses, 0 }, 1.0f));
}

TEST_CASE ("Console parameters: a bus EQ reset flattens the bands and turns the highpass off", "[console][bus]")
{
    Session session;
    auto& strip = session.bus (0).strip;
    strip.moveHpf (240.0f);
    strip.moveEqGain (strip.eqMidGainDb, 4.0f);
    strip.eqLfGainDb.store (-3.0f);
    strip.eqHfGainDb.store (2.0f);
    REQUIRE (strip.eqEnabled.load());
    CHECK (applyParameter (session, { Parameter::Kind::busEqReset, 0, 0 }, 1.0f));
    CHECK_FALSE (strip.hpfEnabled.load());
    CHECK_THAT (strip.hpfFreq.load(), WithinAbs (BusParams::kHpfOffHz, 1.0e-6));
    for (const auto* gain : { &strip.eqLfGainDb, &strip.eqMidGainDb, &strip.eqHfGainDb })
        CHECK_THAT (gain->load(), WithinAbs (0.0f, 1.0e-6));
    CHECK (strip.eqEnabled.load());
    CHECK_FALSE (applyParameter (session, { Parameter::Kind::busEqReset, -1, 0 }, 1.0f));
}

TEST_CASE ("Native bus strip: the tone EQ's knobs, readouts and header", "[console][imgui][bus]")
{
    BusRig rig;
    rig.frame();

    SECTION ("a drag up on a band raises it and engages the EQ")
    {
        rig.drag (rig.centreOf ("eq.mid"), 40.0f);
        CHECK (rig.strip().eqMidGainDb.load() > 2.0f);
        CHECK (rig.strip().eqEnabled.load());
        CHECK_THAT (rig.strip().eqLfGainDb.load(), WithinAbs (0.0f, 1.0e-6));
    }
    SECTION ("a typed gain is clamped to the band's range")
    {
        rig.click (rig.centreOf ("eq.hf.value"));
        rig.type ("+12 dB");
        CHECK_THAT (rig.strip().eqHfGainDb.load(), WithinAbs (9.0f, 1.0e-6));
    }
    SECTION ("the highpass takes a typed corner, and OFF")
    {
        rig.click (rig.centreOf ("eq.hpf.value"));
        rig.type ("1.2k");
        CHECK (rig.strip().hpfEnabled.load());
        CHECK_THAT (rig.strip().hpfFreq.load(), WithinAbs (1200.0f, 1.0e-3));
        CHECK (rig.strip().eqEnabled.load());
        rig.click (rig.centreOf ("eq.hpf.value"));
        rig.type ("off");
        CHECK_FALSE (rig.strip().hpfEnabled.load());
    }
    SECTION ("the header's lamp bypasses and its label opens the editor")
    {
        rig.click (rig.centreOf ("eq.enabled"));
        CHECK (rig.strip().eqEnabled.load());
        rig.click (rig.centreOf ("eq.enabled"));
        CHECK_FALSE (rig.strip().eqEnabled.load());
        rig.click (rig.centreOf ("eq.editor"));
        CHECK (rig.editors == std::vector<EditorRef> { { EditorKind::busEq, kBus } });
    }
    SECTION ("the header's menu resets the EQ and opens the editor")
    {
        rig.strip().moveHpf (300.0f);
        rig.strip().eqLfGainDb.store (5.0f);
        rig.click (rig.centreOf ("eq.editor"), ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 1);
        const auto& menu = rig.menus.front().menu;
        CHECK (texts (menu.items()) == std::vector<std::string> { "Reset EQ", "Open editor..." });
        CHECK (menu.trigger (menus::kEqHeaderReset));
        CHECK_FALSE (rig.strip().hpfEnabled.load());
        CHECK_THAT (rig.strip().eqLfGainDb.load(), WithinAbs (0.0f, 1.0e-6));
        CHECK (rig.strip().eqEnabled.load());
        CHECK (menu.trigger (menus::kEqHeaderEditor));
        CHECK (rig.editors == std::vector<EditorRef> { { EditorKind::busEq, kBus } });
    }
    SECTION ("a band's right-click is its MIDI learn")
    {
        rig.click (rig.centreOf ("eq.lf"), ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 1);
        CHECK (rig.menus.front().menu.findText ("MIDI Learn (this track)...") != nullptr);
    }
}

TEST_CASE ("Native bus strip: the menus of the name, the body, the automation mode and the controls",
           "[console][imgui][bus]")
{
    BusRig rig;
    rig.frame();
    int count = 0;
    const auto* colours = menus::trackColours (count);
    REQUIRE (count == 8);

    SECTION ("the name's colour menu")
    {
        rig.click (rig.centreOf ("name"), ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 1);
        const auto& menu = rig.menus.front().menu;
        CHECK (texts (menu.items())
               == std::vector<std::string> { "Bus colour", "Red", "Orange", "Amber", "Green", "Cyan", "Blue", "Purple",
                                             "Tan" });
        CHECK (menu.trigger (menus::kColourFirst + 4));
        CHECK (rig.colours == std::vector<std::pair<int, std::uint32_t>> { { kBus, colours[4].argb } });
    }
    SECTION ("the body opens the same menu, a control's does not follow it")
    {
        rig.click (rig.centreOf ("peak"), ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 1);
        CHECK (rig.menus.front().menu.findText ("Bus colour") != nullptr);
        rig.click (rig.centreOf ("fader"), ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 2);
        CHECK (rig.menus.back().menu.findText ("MIDI Learn (this track)...") != nullptr);
    }
    SECTION ("the automation mode picks a mode")
    {
        rig.click (rig.centreOf ("automation"));
        CHECK (rig.menus.empty());
        rig.click (rig.centreOf ("automation.Touch"));
        CHECK (rig.strip().automationMode.load() == (int) AutomationMode::Touch);
    }
    SECTION ("M, S and pan learn")
    {
        for (const char* control : { "mute", "solo", "pan" })
        {
            INFO (control);
            rig.menus.clear();
            rig.click (rig.centreOf (control), ImGuiMouseButton_Right);
            REQUIRE (rig.menus.size() == 1);
            CHECK (rig.menus.front().menu.findText ("MIDI Learn (this track)...") != nullptr);
        }
    }
}

TEST_CASE ("Native bus strip: the COMP slot", "[console][imgui][bus]")
{
    SECTION ("empty, its header opens the bus compressor's editor")
    {
        BusRig rig;
        CHECK (rig.view.compSectionView() == nullptr);
        rig.frame();
        rig.click (rig.centreOf ("comp.editor"));
        CHECK (rig.editors == std::vector<EditorRef> { { EditorKind::busComp, kBus } });
    }
    SECTION ("a section draws in place of the placeholder")
    {
        BusRig rig;
        auto section = std::make_unique<FilledComp>();
        auto* filled = section.get();
        rig.view.setCompSection (std::move (section));
        CHECK (rig.view.compSectionView() == filled);
        rig.frame();
        CHECK (filled->draws == 1);
        CHECK (rig.has ("comp"));
        CHECK_FALSE (rig.has ("comp.editor"));
    }
}

TEST_CASE ("Native bus strip: renaming holds the keyboard and commits through the service", "[console][imgui][bus]")
{
    BusRig rig;
    rig.session->bus (kBus).name = "Drums";
    rig.frame();
    CHECK_FALSE (rig.view.capturesKeyboard());

    SECTION ("a double-click on the name opens it, and stays open after the release")
    {
        rig.doubleClick (rig.centreOf ("name"));
        CHECK (rig.view.capturesKeyboard());
        rig.frames (4);
        CHECK (rig.view.capturesKeyboard());
        rig.type ("Room");
        CHECK_FALSE (rig.view.capturesKeyboard());
        CHECK (rig.renames == std::vector<std::pair<int, std::string>> { { kBus, "Room" } });
    }
    SECTION ("Escape keeps the name")
    {
        rig.doubleClick (rig.centreOf ("name"));
        REQUIRE (rig.view.capturesKeyboard());
        rig.tap (ImGuiKey_Escape);
        CHECK_FALSE (rig.view.capturesKeyboard());
        CHECK (rig.renames.empty());
    }
    SECTION ("a rename opened without a press takes Escape and Return")
    {
        rig.view.startRename (*rig.session);
        rig.frames (4);
        REQUIRE (rig.view.capturesKeyboard());
        rig.tap (ImGuiKey_Escape);
        CHECK_FALSE (rig.view.capturesKeyboard());
        CHECK (rig.renames.empty());

        rig.view.startRename (*rig.session);
        rig.type ("Room");
        CHECK_FALSE (rig.view.capturesKeyboard());
        CHECK (rig.renames == std::vector<std::pair<int, std::string>> { { kBus, "Room" } });
    }
    SECTION ("a new session drops the field")
    {
        rig.view.startRename (*rig.session);
        CHECK (rig.view.capturesKeyboard());
        rig.view.sessionReplaced();
        CHECK_FALSE (rig.view.capturesKeyboard());
    }
}

TEST_CASE ("Native bus strip: the stamp follows what it shows", "[console][imgui][bus]")
{
    BusRig rig;
    rig.frame();
    const auto stampOf = [&rig]
    {
        imgui::StampHash hash;
        rig.view.stamp (hash, *rig.session, rig.model);
        return hash.value;
    };
    const auto before = stampOf();
    CHECK (stampOf() == before);
    rig.strip().eqHfGainDb.store (2.0f);
    const auto banded = stampOf();
    CHECK (banded != before);
    rig.session->bus (kBus).colour = 0xff102030u;
    CHECK (stampOf() != banded);
}

TEST_CASE ("Console model: a bus VU's PEAK lamp holds after +4 VU", "[console][bus]")
{
    Session session;
    ConsoleModel model;
    auto& strip = session.bus (0).strip;
    const auto start = Clock::now();
    // +5 VU: 0 VU is the -18 dBFS reference.
    strip.meterPostBusRmsL.store (std::pow (10.0f, (-18.0f + 5.0f) / 20.0f));
    model.sample (session, start, 1.0f / 30.0f);
    CHECK (model.bus (0).vuPeakLit);
    strip.meterPostBusRmsL.store (0.0f);
    model.sample (session, start + std::chrono::milliseconds (400), 1.0f / 30.0f);
    CHECK (model.bus (0).vuPeakLit);
    model.sample (session, start + std::chrono::milliseconds (700), 1.0f / 30.0f);
    CHECK_FALSE (model.bus (0).vuPeakLit);
    CHECK_FALSE (model.bus (1).vuPeakLit);
}

TEST_CASE ("Bus EQ values: text and parsing", "[console][bus]")
{
    CHECK (buseq::text (buseq::hpf, BusParams::kHpfOffHz) == "OFF");
    CHECK (buseq::text (buseq::hpf, 120.0f) == "120");
    CHECK (buseq::text (buseq::hpf, 1200.0f) == "1.2k");
    CHECK (buseq::text (buseq::hpf, 3000.0f) == "3k");
    CHECK (buseq::text (buseq::lf, -1.5f) == "-1.5");
    CHECK (buseq::text (buseq::mid, 3.0f, true) == "3.0 dB");

    float v = 0.0f;
    CHECK (buseq::parse (buseq::hpf, "off", v));
    CHECK_THAT (v, WithinAbs (BusParams::kHpfOffHz, 1.0e-6));
    CHECK (buseq::parse (buseq::hpf, " 1.2k ", v));
    CHECK_THAT (v, WithinAbs (1200.0f, 1.0e-3));
    CHECK (buseq::parse (buseq::hpf, "120 Hz", v));
    CHECK_THAT (v, WithinAbs (120.0f, 1.0e-3));
    CHECK (buseq::parse (buseq::hpf, "9000", v));
    CHECK_THAT (v, WithinAbs (BusParams::kHpfMaxHz, 1.0e-3));
    CHECK_FALSE (buseq::parse (buseq::hpf, "loud", v));
    CHECK (buseq::parse (buseq::lf, "+3 dB", v));
    CHECK_THAT (v, WithinAbs (3.0f, 1.0e-6));
    CHECK (buseq::parse (buseq::hf, "-20", v));
    CHECK_THAT (v, WithinAbs (-9.0f, 1.0e-6));
    CHECK_FALSE (buseq::parse (buseq::mid, "flat", v));

    const auto p = buseq::parameterFor (3, buseq::mid);
    CHECK (p.kind == Parameter::Kind::busEqGain);
    CHECK (p.index == 3);
    CHECK (p.sub == 1);
    CHECK (buseq::parameterFor (1, buseq::hpf).kind == Parameter::Kind::busHpf);
}

namespace
{
class BusEqPanelRig final : public ImGuiRig
{
public:
    BusEqPanelRig()
    {
        imgui::BusEqActions actions;
        actions.set = [this] (const Parameter& parameter, float amount)
        {
            sets.emplace_back (parameter, amount);
            applyParameter (*session, parameter, amount);
        };
        view.emplace (*session, kBus, std::move (actions));
    }

    ImVec2 centreOf (const std::string& control) const
    {
        ImVec2 min, max;
        REQUIRE (view->controlRectForScenario (control, min, max));
        return { (min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f };
    }

    std::unique_ptr<Session> session = std::make_unique<Session>();
    std::optional<imgui::BusEqView> view;
    std::vector<std::pair<Parameter, float>> sets;

private:
    void draw (dw::Context& ctx) override { view->draw (ctx, { 20.0f, 20.0f }, view->preferredSize()); }
};
} // namespace

TEST_CASE ("Bus EQ panel: the switch and four knobs write the bus's tone EQ", "[imgui][bus]")
{
    BusEqPanelRig rig;
    rig.session->bus (kBus).name = "Drums";
    rig.frame();
    CHECK_THAT (rig.view->dimAlpha(), WithinAbs (0.82f, 1.0e-6));
    CHECK (rig.view->escapeDismisses());
    for (const char* control : { "enable", "hpf", "lf", "mid", "hf", "hpf.value", "hf.value" })
    {
        INFO (control);
        ImVec2 min, max;
        CHECK (rig.view->controlRectForScenario (control, min, max));
    }
    ImVec2 min, max;
    CHECK_FALSE (rig.view->controlRectForScenario ("lpf", min, max));
    CHECK_FALSE (rig.view->controlRectForScenario ("mid.q", min, max));

    SECTION ("a drag up on MID raises it and engages the EQ")
    {
        rig.drag (rig.centreOf ("mid"), 30.0f);
        REQUIRE_FALSE (rig.sets.empty());
        CHECK (rig.sets.front().first.kind == Parameter::Kind::busEqGain);
        CHECK (rig.sets.front().first.sub == 1);
        CHECK (rig.session->bus (kBus).strip.eqMidGainDb.load() > 1.0f);
        CHECK (rig.session->bus (kBus).strip.eqEnabled.load());
    }
    SECTION ("the switch toggles the EQ")
    {
        rig.click (rig.centreOf ("enable"));
        CHECK (rig.session->bus (kBus).strip.eqEnabled.load());
        rig.click (rig.centreOf ("enable"));
        CHECK_FALSE (rig.session->bus (kBus).strip.eqEnabled.load());
    }
    SECTION ("a wide bus name fits between the reserved header areas")
    {
        auto& atlas = *ImGui::GetIO().Fonts;
        atlas.Clear();
        rig.fonts = imgui::buildPanelFonts (atlas, daf_resources::dejavusans_ttf,
                                           static_cast<int> (daf_resources::dejavusans_ttf_size), 1.0f, false,
                                           daf_resources::dejavusans_bold_ttf,
                                           static_cast<int> (daf_resources::dejavusans_bold_ttf_size));
        REQUIRE (atlas.Build());
        atlas.SetTexID (static_cast<ImTextureID> (1));
        auto& name = rig.session->bus (kBus).name;
        name.assign (22, 'W');
        rig.frame();

        REQUIRE (rig.view->controlRectForScenario ("enable", min, max));
        static constexpr float kPanelX = 20.0f;
        const float right = min.x;
        const float left = 2.0f * kPanelX + rig.view->preferredSize().x - right;
        REQUIRE (rig.fonts.title->CalcTextSizeA (12.0f, FLT_MAX, 0.0f, name.c_str()).x < right - left);
        REQUIRE (rig.fonts.titleBold->CalcTextSizeA (12.0f, FLT_MAX, 0.0f, name.c_str()).x > right - left);

        for (ImWchar code : { static_cast<ImWchar> ('W'), static_cast<ImWchar> (0x2026) })
        {
            const auto* glyph = rig.fonts.titleBold->FindGlyphNoFallback (code);
            REQUIRE (glyph != nullptr);
            const auto u0 = WithinAbs (glyph->U0, 1.0e-6);
            const auto v0 = WithinAbs (glyph->V0, 1.0e-6);
            bool seen = false;
            const auto* data = ImGui::GetDrawData();
            for (int list = 0; list < data->CmdListsCount; ++list)
            {
                const auto& vertices = data->CmdLists[list]->VtxBuffer;
                for (int i = 0; i + 3 < vertices.Size; ++i)
                {
                    if (! u0.match (vertices[i].uv.x) || ! v0.match (vertices[i].uv.y)) continue;
                    seen = true;
                    CHECK (vertices[i].pos.x >= left - 0.5f);
                    CHECK (vertices[i + 2].pos.x <= right + 0.5f);
                }
            }
            CHECK (seen);
        }
    }
    SECTION ("the stamp follows a rename and a band")
    {
        const auto before = rig.view->liveStamp();
        rig.session->bus (kBus).name = "Room";
        const auto renamed = rig.view->liveStamp();
        CHECK (renamed != before);
        rig.session->bus (kBus).strip.eqLfGainDb.store (1.0f);
        CHECK (rig.view->liveStamp() != renamed);
    }
    SECTION ("follows Appearance with dark ink and light EQ switch when Light")
    {
        struct RestoreTint
        {
            unsigned int tint = imgui::lightTintRgb();
            ~RestoreTint() { imgui::setLightTintRgb (tint); }
        } restore;
        imgui::setLightTintRgb (imgui::kDefaultLightTint);

        REQUIRE (rig.view->followsAppearance());
        rig.light = true;
        rig.frame();

        const auto& lightWidgets = imgui::consolePalette (true).widgets;
        const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
        bool sawButtonOff = false;
        int maxGlyphLuma = 0;
        const auto* data = ImGui::GetDrawData();
        for (int list = 0; list < data->CmdListsCount; ++list)
            for (const auto& v : data->CmdLists[list]->VtxBuffer)
            {
                if (v.col == lightWidgets.buttonOff)
                    sawButtonOff = true;
                if (v.uv.x < white.x || white.x < v.uv.x || v.uv.y < white.y || white.y < v.uv.y)
                {
                    const int r = static_cast<int> ((v.col >> IM_COL32_R_SHIFT) & 0xff);
                    const int g = static_cast<int> ((v.col >> IM_COL32_G_SHIFT) & 0xff);
                    const int b = static_cast<int> ((v.col >> IM_COL32_B_SHIFT) & 0xff);
                    maxGlyphLuma = std::max (maxGlyphLuma, (r * 299 + g * 587 + b * 114) / 1000);
                }
            }
        CHECK (sawButtonOff);
        CHECK (maxGlyphLuma < 128);
    }
}

TEST_CASE ("Console editors: the native bus EQ closes on Escape and before a modal", "[console][bus]")
{
    std::vector<EditorRef> up;
    bool native = true;
    EditorBackend backend;
    backend.open = [&up] (EditorRef e)
    {
        up.push_back (e);
        return true;
    };
    backend.close = [&up] (EditorRef e) { up.erase (std::remove (up.begin(), up.end(), e), up.end()); };
    backend.isOpen = [&up] (EditorRef e) { return std::find (up.begin(), up.end(), e) != up.end(); };
    backend.busEqNative = [&native] { return native; };
    ConsoleEditors editors (backend);
    const EditorRef busEq { EditorKind::busEq, 1 };

    SECTION ("Escape")
    {
        REQUIRE (editors.open (busEq));
        CHECK (editors.closeTopEditor());
        CHECK_FALSE (editors.isOpen (busEq));
    }
    SECTION ("a modal")
    {
        REQUIRE (editors.open (busEq));
        editors.closeAll();
        CHECK_FALSE (editors.isOpen (busEq));
    }
    SECTION ("the JUCE one is still left to its own Escape and the modal stack")
    {
        native = false;
        REQUIRE (editors.open (busEq));
        CHECK_FALSE (editors.closeTopEditor());
        editors.closeAll();
        CHECK (editors.isOpen (busEq));
    }
}
