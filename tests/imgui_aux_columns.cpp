#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "dsp/OutputPairRouting.h"
#include "session/MidiBindings.h"
#include "ui/console/AuxReturnView.h"
#include "ui/console/AuxSourcesView.h"
#include "ui/imgui/DuskTheme.h"

#include <DearImGui/imgui_internal.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The AUX stage's return strip and Sources panel drawn headlessly: no window and no
// GL. Pointer and keys go through Dear ImGui's own input queue; what is asserted is
// what reaches the lane, which menus the strip drops and from where, and what the
// panels say they drew.

namespace dw = DuskWidgets;
using namespace duskstudio;
using namespace duskstudio::console;
using Catch::Matchers::WithinAbs;
using Control = AuxReturnView::Control;

namespace
{
constexpr int kLane = 2;
constexpr float kHeight = 600.0f;

struct DroppedMenu
{
    dusk::MenuModel menu;
    int x = 0, top = 0, bottom = 0;
};

class Headless
{
public:
    explicit Headless (ImVec2 panel) : size (panel)
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.DisplaySize = ImVec2 (600.0f, 700.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.Fonts->AddFontDefault();
        io.Fonts->Build();
        io.Fonts->SetTexID (static_cast<ImTextureID> (1));
        ImFont* const font = io.Fonts->Fonts.front();
        fonts.caption = fonts.label = fonts.pill = fonts.band = font;
        fonts.title = fonts.value = fonts.valueLarge = fonts.textEntry = font;
    }

    ~Headless()
    {
        view.reset();
        ImGui::DestroyContext (context);
    }

    void frame()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos (ImVec2 (0.0f, 0.0f));
        ImGui::SetNextWindowSize (ImGui::GetIO().DisplaySize);
        ImGui::Begin ("##panel", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
                                              | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);
        dw::Context ctx;
        ctx.dl = ImGui::GetWindowDrawList();
        ctx.theme = &imgui::consolePalette().widgets;
        ctx.fonts = &fonts;
        ctx.drag = &dragState;
        ctx.scale = 1.0f;
        view->draw (ctx, ImVec2 (0.0f, 0.0f), size);
        ImGui::End();
        ImGui::Render();
    }

    void frames (int count)
    {
        for (int i = 0; i < count; ++i) frame();
    }

    void move (ImVec2 point)
    {
        ImGui::GetIO().AddMousePosEvent (point.x, point.y);
        frames (2);
    }

    void button (bool down, ImGuiMouseButton which = ImGuiMouseButton_Left)
    {
        ImGui::GetIO().AddMouseButtonEvent (which, down);
        frame();
    }

    void clickAt (ImVec2 point, ImGuiMouseButton which = ImGuiMouseButton_Left)
    {
        move (point);
        button (true, which);
        button (false, which);
        frames (2);
    }

    void doubleClickAt (ImVec2 point)
    {
        move (point);
        frames (30);
        for (int i = 0; i < 2; ++i)
        {
            button (true);
            button (false);
        }
        frames (2);
    }

    void drag (ImVec2 from, float rise)
    {
        move (from);
        button (true);
        for (int step = 1; step <= 8; ++step)
        {
            ImGui::GetIO().AddMousePosEvent (from.x, from.y - rise * static_cast<float> (step) / 8.0f);
            frame();
        }
        button (false);
        frames (2);
    }

    void key (ImGuiKey pressed, bool shift = false)
    {
        auto& io = ImGui::GetIO();
        if (shift) io.AddKeyEvent (ImGuiMod_Shift, true);
        io.AddKeyEvent (pressed, true);
        frame();
        io.AddKeyEvent (pressed, false);
        if (shift) io.AddKeyEvent (ImGuiMod_Shift, false);
        frame();
    }

    void type (const char* text)
    {
        frames (2);
        ImGui::GetIO().AddInputCharactersUTF8 (text);
        frame();
        key (ImGuiKey_Enter);
        frames (2);
    }

    ImVec2 point (const std::string& control, float position = 0.5f) const
    {
        ImVec2 at;
        REQUIRE (view->controlPointForScenario (control, at, position));
        return at;
    }

    void click (const std::string& control, ImGuiMouseButton which = ImGuiMouseButton_Left)
    {
        clickAt (point (control), which);
    }

    std::unique_ptr<imgui::DuskPanelView> view;
    ImVec2 size;

private:
    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState dragState;
};

auxlane::OutputChannels fourOutputs()
{
    auxlane::OutputChannels outputs;
    outputs.total = 4;
    outputs.active.setRange (0, 4, true);
    return outputs;
}

struct ReturnRig
{
    ReturnRig() : headless ({ (float) auxlane::kReturnWidth, kHeight })
    {
        auxlane::ReturnHost lane;
        lane.rename = [this] (const std::string& name) { renames.push_back (name); };
        lane.muteClicked = [this] (bool muted) { muteClicks.push_back (muted); };
        lane.outputs = [] { return fourOutputs(); };
        controller = auxlane::ReturnController::create (*session, kLane, lane);
        host.showMenu = [this] (dusk::MenuModel menu, int x, int top, int bottom)
        {
            menus.push_back ({ std::move (menu), x, top, bottom });
        };
        host.tooltip = [this] (const std::string& text, int, int) { tooltips.push_back (text); };
        auto shown = std::make_unique<AuxReturnView> (controller, host);
        view = shown.get();
        headless.view = std::move (shown);
        headless.frame();
    }

    AuxLaneParams& params() { return session->auxLane (kLane).params; }

    // What a window does between frames.
    std::uint64_t stamp() { return *view->liveStamp(); }

    std::unique_ptr<Session> session = std::make_unique<Session>();
    std::shared_ptr<auxlane::ReturnController> controller;
    AuxReturnViewHost host;
    std::vector<std::string> renames;
    std::vector<bool> muteClicks;
    std::vector<DroppedMenu> menus;
    std::vector<std::string> tooltips;
    AuxReturnView* view = nullptr;
    Headless headless;
};

std::vector<std::string> texts (const dusk::MenuModel& menu)
{
    std::vector<std::string> out;
    for (const auto& item : menu.items())
        if (item.kind == dusk::MenuItem::Kind::item) out.push_back (item.text);
    return out;
}
} // namespace

TEST_CASE ("Aux return view: every control is where the layout puts it", "[console][imgui][aux]")
{
    ReturnRig rig;
    const auto laid = auxlane::returnLayout (auxlane::kReturnWidth, (int) kHeight);
    const std::pair<const char*, Rect> expected[] { { "name", laid.name },     { "mute", laid.mute },
                                                    { "automation", laid.automation }, { "output", laid.output },
                                                    { "fader", laid.fader },   { "fader.value", laid.faderValue },
                                                    { "meter", laid.meter } };
    for (const auto& [control, r] : expected)
    {
        INFO (control);
        ImVec2 min, max;
        REQUIRE (rig.view->controlRectForScenario (control, min, max));
        CHECK_THAT (min.x, WithinAbs (r.x, 1.0e-4));
        CHECK_THAT (min.y, WithinAbs (r.y, 1.0e-4));
        CHECK_THAT (max.x, WithinAbs (r.right(), 1.0e-4));
        CHECK_THAT (max.y, WithinAbs (r.bottom(), 1.0e-4));
    }
    ImVec2 min, max;
    CHECK_FALSE (rig.view->controlRectForScenario ("solo", min, max));
    CHECK_THAT (rig.view->preferredSize().x, WithinAbs (auxlane::kReturnWidth, 1.0e-4));
    CHECK_THAT (rig.view->preferredSize().y, WithinAbs (kHeight, 1.0e-4));
}

TEST_CASE ("Aux return view: M mutes, and right-click offers MIDI learn", "[console][imgui][aux]")
{
    ReturnRig rig;
    rig.headless.click ("mute");
    CHECK (rig.params().mute.load());
    CHECK (rig.muteClicks == std::vector<bool> { true });
    rig.headless.click ("mute");
    CHECK_FALSE (rig.params().mute.load());

    rig.headless.click ("mute", ImGuiMouseButton_Right);
    REQUIRE (rig.menus.size() == 1);
    CHECK_FALSE (rig.menus.back().menu.empty());
    const auto at = rig.headless.point ("mute");
    CHECK (rig.menus.back().x == (int) std::lround (at.x));
    CHECK_FALSE (rig.params().mute.load());
}

TEST_CASE ("Aux return view: the fader rides the return level", "[console][imgui][aux]")
{
    ReturnRig rig;
    SECTION ("a drag touches the lane while it lasts")
    {
        rig.headless.move (rig.headless.point ("fader", 0.5f));
        rig.headless.button (true);
        ImGui::GetIO().AddMousePosEvent (rig.headless.point ("fader", 0.5f).x, rig.headless.point ("fader", 0.6f).y);
        rig.headless.frames (2);
        CHECK (rig.params().faderTouched.load());
        rig.headless.button (false);
        rig.headless.frames (2);
        CHECK_FALSE (rig.params().faderTouched.load());
        CHECK (rig.params().returnLevelDb.load() > -12.0f);
    }
    SECTION ("a press near the top raises it, and a double-click puts it back to 0 dB")
    {
        rig.headless.clickAt (rig.headless.point ("fader", 0.98f));
        CHECK (rig.params().returnLevelDb.load() > 6.0f);
        rig.headless.doubleClickAt (rig.headless.point ("fader", 0.98f));
        CHECK_THAT (rig.params().returnLevelDb.load(), WithinAbs (0.0, 1.0e-4));
    }
    SECTION ("a typed level")
    {
        rig.headless.click ("fader.value");
        CHECK (rig.view->capturesKeyboard());
        rig.headless.type ("-6");
        CHECK_THAT (rig.params().returnLevelDb.load(), WithinAbs (-6.0, 1.0e-4));
        CHECK_FALSE (rig.view->capturesKeyboard());
        CHECK_FALSE (rig.params().faderTouched.load());
    }
    SECTION ("right-click offers MIDI learn")
    {
        rig.headless.click ("fader", ImGuiMouseButton_Right);
        REQUIRE (rig.menus.size() == 1);
        CHECK_THAT (rig.params().returnLevelDb.load(), WithinAbs (0.0, 1.0e-6));
    }
    SECTION ("READ locks the fader, the readout and M, but not learn")
    {
        rig.params().automationMode.store ((int) AutomationMode::Read);
        rig.headless.frame();
        rig.headless.clickAt (rig.headless.point ("fader", 0.98f));
        rig.headless.drag (rig.headless.point ("fader", 0.5f), 60.0f);
        rig.headless.click ("fader.value");
        CHECK_FALSE (rig.view->capturesKeyboard());
        rig.headless.click ("mute");
        CHECK_THAT (rig.params().returnLevelDb.load(), WithinAbs (0.0, 1.0e-6));
        CHECK_FALSE (rig.params().faderTouched.load());
        CHECK_FALSE (rig.params().mute.load());
        rig.headless.click ("fader", ImGuiMouseButton_Right);
        CHECK (rig.menus.size() == 1);
    }
    SECTION ("the live level moves it between frames, and the stamp with it")
    {
        const auto before = rig.stamp();
        CHECK (rig.stamp() == before);
        rig.params().liveReturnLevelDb.store (-20.0f);
        CHECK (rig.stamp() != before);
        CHECK_THAT (rig.controller->faderDb(), WithinAbs (-20.0, 1.0e-6));
    }
}

TEST_CASE ("Aux return view: the automation mode and the output drop their menus", "[console][imgui][aux]")
{
    ReturnRig rig;
    SECTION ("automation")
    {
        rig.headless.click ("automation");
        REQUIRE (rig.menus.size() == 1);
        const auto laid = auxlane::returnLayout (auxlane::kReturnWidth, (int) kHeight);
        CHECK (rig.menus.back().x == laid.automation.x);
        CHECK (rig.menus.back().top == laid.automation.y);
        CHECK (rig.menus.back().bottom == laid.automation.bottom());
        const auto& menu = rig.menus.back().menu;
        CHECK (texts (menu) == std::vector<std::string> { "Off", "Read", "Write", "Touch" });
        CHECK (menu.trigger (menu.findText ("Touch")->id));
        CHECK (rig.params().automationMode.load() == (int) AutomationMode::Touch);
        CHECK (auxlane::automationLabel (rig.controller->automationMode()) == std::string ("T"));
    }
    SECTION ("output")
    {
        rig.headless.click ("output");
        REQUIRE (rig.menus.size() == 1);
        const auto& menu = rig.menus.back().menu;
        CHECK (texts (menu) == std::vector<std::string> { "Master only", "Out 1-2", "Out 3-4" });
        CHECK (menu.trigger (menu.findText ("Out 1-2")->id));
        CHECK (rig.params().outputPair.load() == outputpair::encodePair (0, 1));
        CHECK (rig.controller->outputLabel() == "Out 1-2");
    }
    SECTION ("a hover long enough shows the control's help, and leaving hides it")
    {
        rig.headless.move (rig.headless.point ("output"));
        rig.headless.frames (90);
        REQUIRE_FALSE (rig.tooltips.empty());
        CHECK (rig.tooltips.back().find ("hardware output pair") != std::string::npos);
        rig.headless.move ({ 2.0f, kHeight - 2.0f });
        CHECK (rig.tooltips.back().empty());
    }
}

TEST_CASE ("Aux return view: a double-click on the name renames the lane", "[console][imgui][aux]")
{
    ReturnRig rig;
    rig.session->auxLane (kLane).name = "Plate";
    rig.headless.frame();
    SECTION ("typed, trimmed and cut to twelve characters")
    {
        rig.headless.doubleClickAt (rig.headless.point ("name"));
        CHECK (rig.view->capturesKeyboard());
        rig.headless.frames (4);
        CHECK (rig.view->capturesKeyboard());
        rig.headless.type ("  Long plate reverb ");
        CHECK_FALSE (rig.view->capturesKeyboard());
        CHECK (rig.renames == std::vector<std::string> { "Long plate r" });
    }
    SECTION ("Escape keeps the name")
    {
        rig.headless.doubleClickAt (rig.headless.point ("name"));
        REQUIRE (rig.view->capturesKeyboard());
        rig.headless.key (ImGuiKey_Escape);
        CHECK_FALSE (rig.view->capturesKeyboard());
        CHECK (rig.renames.empty());
    }
    SECTION ("a new session drops the field")
    {
        rig.view->startRename();
        CHECK (rig.view->capturesKeyboard());
        rig.view->sessionReplaced();
        CHECK_FALSE (rig.view->capturesKeyboard());
    }
}

TEST_CASE ("Aux return view: Tab rings each control, and the keys press the ringed one", "[console][imgui][aux]")
{
    ReturnRig rig;
    CHECK_FALSE (rig.view->focused().has_value());
    CHECK_FALSE (rig.view->claimsShortcut (imgui::ShellShortcut::playStop));
    CHECK (rig.view->keepsKey ({ ImGuiKey_Tab }));
    CHECK_FALSE (rig.view->keepsKey ({ ImGuiKey_Space }));

    std::vector<std::optional<Control>> seen;
    for (int i = 0; i < 6; ++i)
    {
        rig.headless.key (ImGuiKey_Tab);
        seen.push_back (rig.view->focused());
    }
    CHECK (seen == std::vector<std::optional<Control>> { Control::name, Control::mute, Control::automation,
                                                         Control::output, Control::fader, Control::name });

    rig.headless.key (ImGuiKey_Tab);
    REQUIRE (rig.view->focused() == Control::mute);
    CHECK (rig.view->claimsShortcut (imgui::ShellShortcut::playStop));
    CHECK (rig.view->keepsKey ({ ImGuiKey_Space }));
    rig.headless.key (ImGuiKey_Space);
    CHECK (rig.params().mute.load());
    rig.headless.key (ImGuiKey_Enter);
    CHECK_FALSE (rig.params().mute.load());

    rig.headless.key (ImGuiKey_Tab);
    rig.headless.key (ImGuiKey_Enter);
    REQUIRE (rig.menus.size() == 1);
    CHECK (texts (rig.menus.back().menu).front() == "Off");

    rig.headless.key (ImGuiKey_Tab);
    rig.headless.key (ImGuiKey_Tab);
    REQUIRE (rig.view->focused() == Control::fader);
    CHECK_FALSE (rig.view->claimsShortcut (imgui::ShellShortcut::playStop));
    CHECK_FALSE (rig.view->keepsKey ({ ImGuiKey_Space }));
    CHECK (rig.view->keepsKey ({ ImGuiKey_UpArrow }));
    rig.headless.key (ImGuiKey_UpArrow);
    CHECK_THAT (rig.params().returnLevelDb.load(), WithinAbs (0.5, 1.0e-4));
    CHECK (rig.view->focused() == Control::fader);
    rig.headless.key (ImGuiKey_DownArrow, true);
    CHECK_THAT (rig.params().returnLevelDb.load(), WithinAbs (0.4, 1.0e-4));
    CHECK_FALSE (rig.params().faderTouched.load());

    rig.headless.key (ImGuiKey_Tab);
    REQUIRE (rig.view->focused() == Control::name);
    rig.headless.key (ImGuiKey_Enter);
    CHECK (rig.view->capturesKeyboard());
}

TEST_CASE ("Aux return view: the meter draws the levels sampled between frames", "[console][imgui][aux]")
{
    ReturnRig rig;
    const auto quiet = rig.stamp();
    rig.params().meterPostL.store (-6.0f);
    rig.params().meterPostR.store (-27.0f);
    const auto loud = rig.stamp();
    CHECK (loud != quiet);
    rig.params().meterPostL.store (-100.0f);
    rig.params().meterPostR.store (-100.0f);
    rig.headless.frame();
    const auto drawn = rig.view->drawnMeterForScenario();
    CHECK_THAT (drawn[0], WithinAbs (auxlane::meterFraction (-6.0f), 1.0e-6));
    CHECK_THAT (drawn[1], WithinAbs (0.5, 1.0e-6));
}

TEST_CASE ("Aux return strip reads to assistive technology, and takes its requests", "[console][a11y][aux]")
{
    ReturnRig rig;
    rig.session->auxLane (kLane).name = "Plate";
    const auto nodes = auxReturnNodes (*rig.controller);
    const auto find = [&nodes] (const std::string& id)
    {
        const auto it = std::find_if (nodes.begin(), nodes.end(), [&id] (const a11y::Node& n) { return n.id == id; });
        INFO (id);
        REQUIRE (it != nodes.end());
        return *it;
    };
    CHECK (find ("aux.2").label == "Aux 3");
    CHECK (find ("aux.2.return").label == "Aux 3 return fader");
    CHECK (find ("aux.2.return").role == a11y::Role::slider);
    CHECK (find ("aux.2.return").valueText == "0.0 dB");
    CHECK (find ("aux.2.mute").label == "Aux 3 mute");
    CHECK (find ("aux.2.mute").checked == std::optional<bool> (false));
    CHECK (find ("aux.2.name").valueText == "Plate");
    CHECK (find ("aux.2.automation").valueText == "Off");
    CHECK (find ("aux.2.output").valueText == "Master only");
    CHECK (find ("aux.2.meter").role == a11y::Role::meter);
    CHECK (find ("aux.2.mute").bounds.width > 0.0);

    const auto act = [&rig] (const std::string& id, a11y::Action action, double value = 0.0, std::string text = {})
    {
        return performAuxReturnAction (*rig.controller, rig.host, id, action, value, text);
    };
    CHECK (act ("aux.2.return", a11y::Action::setValue, -9.0) == a11y::ActionResult::done);
    CHECK_THAT (rig.params().returnLevelDb.load(), WithinAbs (-9.0, 1.0e-6));
    CHECK_FALSE (rig.params().faderTouched.load());
    CHECK (act ("aux.2.return", a11y::Action::setValueText, 0.0, "-INF") == a11y::ActionResult::done);
    CHECK_THAT (rig.params().returnLevelDb.load(), WithinAbs (ChannelStripParams::kFaderMinDb, 1.0e-4));
    CHECK (act ("aux.2.mute", a11y::Action::press) == a11y::ActionResult::done);
    CHECK (rig.params().mute.load());
    CHECK (act ("aux.2.name", a11y::Action::setValueText, 0.0, "Echo chamber two") == a11y::ActionResult::done);
    CHECK (rig.renames == std::vector<std::string> { "Echo chamber" });
    CHECK (act ("aux.2.output", a11y::Action::press) == a11y::ActionResult::done);
    CHECK (rig.menus.size() == 1);
    CHECK (act ("aux.2.return", a11y::Action::showMenu) == a11y::ActionResult::done);
    CHECK (rig.menus.size() == 2);
    CHECK (act ("aux.2.meter", a11y::Action::press) == a11y::ActionResult::unknownNode);

    rig.params().automationMode.store ((int) AutomationMode::Read);
    CHECK (act ("aux.2.return", a11y::Action::setValue, 3.0) == a11y::ActionResult::disabled);
    CHECK (act ("aux.2.mute", a11y::Action::toggle) == a11y::ActionResult::disabled);
    CHECK (rig.params().mute.load());
    const auto locked = auxReturnNodes (*rig.controller);
    for (const auto& node : locked)
        if (node.id == "aux.2.return" || node.id == "aux.2.mute") CHECK_FALSE (node.enabled);
}

namespace
{
struct SourcesRig
{
    SourcesRig() : headless ({ (float) auxlane::kSourcesWidth, kHeight })
    {
        for (int track = 0; track < SessionLayout::kNumTracks; ++track)
        {
            auto& source = session->track (track);
            source.name = track == 0 ? "Lead voice" : std::to_string (track + 1);
            const float send = track % 2 == 0 ? -6.0f : ChannelStripParams::kAuxSendOffDb;
            source.strip.auxSendDb[(std::size_t) kLane].store (send);
        }
        model = std::make_shared<auxlane::SourcesModel> (*session, kLane);
        auto shown = std::make_unique<AuxSourcesView> (model);
        view = shown.get();
        headless.view = std::move (shown);
        view->liveStamp();
        headless.frame();
    }

    std::unique_ptr<Session> session = std::make_unique<Session>();
    std::shared_ptr<auxlane::SourcesModel> model;
    AuxSourcesView* view = nullptr;
    Headless headless;
};
} // namespace

TEST_CASE ("Aux Sources view draws every channel's row as the JUCE panel did", "[console][imgui][aux]")
{
    SourcesRig rig;
    rig.view->captureRowsForScenario (true);
    rig.headless.frame();
    const auto& rows = rig.view->drawnRowsForScenario();
    REQUIRE (rows.size() == (std::size_t) SessionLayout::kNumTracks);
    for (int track = 0; track < SessionLayout::kNumTracks; ++track)
    {
        const auto number = std::to_string (track + 1);
        const auto expected = number + "\t" + (track == 0 ? "Lead voice" : "Trk " + number)
                              + (track % 2 == 0 ? "\t-6.0 dB\tmeter" : "\t-inf\tmeter");
        CHECK (rows[(std::size_t) track] == expected);
    }

    const auto laid = auxlane::sourcesLayout (auxlane::kSourcesWidth, (int) kHeight);
    ImVec2 min, max;
    REQUIRE (rig.view->controlRectForScenario ("row.24.meter", min, max));
    CHECK_THAT (min.x, WithinAbs (laid.rows[23].meter.x, 1.0e-4));
    CHECK_THAT (max.y, WithinAbs (laid.rows[23].meter.bottom(), 1.0e-4));
    CHECK (rig.view->controlRectForScenario ("header", min, max));
    CHECK_FALSE (rig.view->controlRectForScenario ("row.25", min, max));
    CHECK_FALSE (rig.view->controlRectForScenario ("row.0", min, max));
}

TEST_CASE ("Aux Sources view refreshes between frames and draws only what it sampled", "[console][imgui][aux]")
{
    SourcesRig rig;
    const auto before = *rig.view->liveStamp();
    CHECK (*rig.view->liveStamp() == before);

    rig.session->track (0).strip.auxSendDb[(std::size_t) kLane].store (ChannelStripParams::kAuxSendOffDb);
    rig.session->track (23).strip.auxSendDb[(std::size_t) kLane].store (-3.5f);
    rig.session->track (23).name = "Last channel";
    CHECK (*rig.view->liveStamp() != before);
    rig.view->captureRowsForScenario (true);
    rig.headless.frame();
    const auto& rows = rig.view->drawnRowsForScenario();
    REQUIRE (rows.size() == (std::size_t) SessionLayout::kNumTracks);
    CHECK (rows.front() == "1\tLead voice\t-inf\tmeter");
    CHECK (rows.back() == "24\tLast channel\t-3.5 dB\tmeter");

    rig.session->track (2).meterInputDb.store (-6.0f);
    rig.view->liveStamp();
    rig.session->track (2).meterInputDb.store (-100.0f);
    rig.headless.frame();
    CHECK_THAT (rig.view->drawnLevelForScenario (2), WithinAbs (auxlane::meterFraction (-6.0f), 0.02));
    CHECK_THAT (rig.view->drawnLevelForScenario (1), WithinAbs (-1.0, 1.0e-6));
}

TEST_CASE ("Aux Sources view: a short panel draws the rows that fit", "[console][imgui][aux]")
{
    SourcesRig rig;
    rig.headless.size = { (float) auxlane::kSourcesWidth, 200.0f };
    rig.view->captureRowsForScenario (true);
    rig.headless.frame();
    const auto& rows = rig.view->drawnRowsForScenario();
    CHECK_FALSE (rows.empty());
    CHECK (rows.size() < (std::size_t) SessionLayout::kNumTracks);
    CHECK (rows.front() == "1\tLead voice\t-6.0 dB\tmeter");
}

TEST_CASE ("Aux Sources panel reads to assistive technology row by row", "[console][a11y][aux]")
{
    SourcesRig rig;
    const auto nodes = auxSourcesNodes (*rig.model);
    REQUIRE (nodes.size() == (std::size_t) SessionLayout::kNumTracks + 1);
    CHECK (nodes[0].id == "aux.2.sources");
    CHECK (nodes[0].label == "Aux 3 send sources");
    CHECK (nodes[1].label == "Track 1 Lead voice");
    CHECK (nodes[1].valueText == "-6.0 dB");
    CHECK (nodes[2].label == "Track 2");
    CHECK (nodes[2].valueText == "No send");
    CHECK (nodes[24].parent == "aux.2.sources");
    CHECK (nodes[24].bounds.height > 0.0);
}
