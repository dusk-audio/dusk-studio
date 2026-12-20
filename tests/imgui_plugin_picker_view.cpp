#include <catch2/catch_test_macros.hpp>

#include "ui/imgui/DuskTheme.h"
#include "ui/imgui/PluginPickerView.h"
#include <DearImGui/imgui_internal.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The plug-in picker's view with no window and no GL: frames are submitted, input
// goes through Dear ImGui's own queue, and what is asserted is what the view reports
// to its host and leaves in the picker's model.

namespace dw = DuskWidgets;
namespace pp = duskstudio::pluginpicker;
using duskstudio::PluginBackend;
using duskstudio::PluginDescriptor;
using duskstudio::imgui::DuskPanelView;
using duskstudio::imgui::ShellShortcut;

namespace
{
class Headless
{
public:
    Headless()
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.DisplaySize = ImVec2 (700.0f, 700.0f);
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
    }

    ~Headless()
    {
        view.reset();
        ImGui::DestroyContext (context);
    }

    void show (std::unique_ptr<DuskPanelView> shown)
    {
        view = std::move (shown);
        frame();
        frame();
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
        ctx.theme = &duskstudio::imgui::consolePalette (light).widgets;
        ctx.fonts = &fonts;
        ctx.drag = &drag;
        ctx.scale = 1.0f;
        view->draw (ctx, ImVec2 (0.0f, 0.0f), granted.value_or (view->preferredSize()));
        ImGui::End();
        ImGui::Render();
    }

    void move (ImVec2 point)
    {
        ImGui::GetIO().AddMousePosEvent (point.x, point.y);
        frame();
    }

    void button (bool down)
    {
        ImGui::GetIO().AddMouseButtonEvent (ImGuiMouseButton_Left, down);
        frame();
    }

    void key (ImGuiKey pressed)
    {
        auto& io = ImGui::GetIO();
        io.AddKeyEvent (pressed, true);
        frame();
        io.AddKeyEvent (pressed, false);
        frame();
    }

    void type (const char* text)
    {
        ImGui::GetIO().AddInputCharactersUTF8 (text);
        frame();
    }

    void wheel (ImVec2 at, float notches)
    {
        move (at);
        ImGui::GetIO().AddMouseWheelEvent (0.0f, notches);
        frame();
    }

    ImVec2 point (const std::string& control) const
    {
        ImVec2 at;
        REQUIRE (view->controlPointForScenario (control, at, 0.5f));
        return at;
    }

    void click (ImVec2 at)
    {
        move (at);
        button (true);
        button (false);
    }

    void click (const std::string& control) { click (point (control)); }

    std::unique_ptr<DuskPanelView> view;
    // The size the window gives the view, when it is not the one the view asks for.
    std::optional<ImVec2> granted;
    bool light = false;

private:
    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState drag;
};

PluginDescriptor clap (std::string name, std::string maker)
{
    PluginDescriptor d;
    d.name = std::move (name);
    d.manufacturer = std::move (maker);
    d.formatName = "CLAP";
    d.backend = PluginBackend::Native;
    return d;
}

struct Rig
{
    explicit Rig (int rows = 3, bool hardwareInsert = false)
    {
        std::vector<PluginDescriptor> descriptors;
        for (int i = 0; i < rows; ++i)
            descriptors.push_back (clap ("Row " + std::to_string (100 + i), i % 2 == 0 ? "Even" : "Odd"));
        model = std::make_shared<pp::Model> (std::move (descriptors), pp::PluginKind::Effects, hardwareInsert, false);
        duskstudio::imgui::PluginPickerViewHost host;
        host.picked = [this] (std::size_t row) { picked.push_back (model->rows()[row].name); };
        host.pressed = [this] (pp::Action action) { pressed.push_back (action); };
        headless.show (duskstudio::imgui::makePluginPickerView (model, std::move (host)));
    }

    std::shared_ptr<pp::Model> model;
    std::vector<std::string> picked;
    std::vector<pp::Action> pressed;
    Headless headless;
};
} // namespace

TEST_CASE ("Plugin picker view is the size its layout takes and draws its own surface")
{
    Rig rig;
    const auto size = rig.headless.view->preferredSize();
    REQUIRE (static_cast<int> (size.x) == pp::kPanelWidth);
    REQUIRE (static_cast<int> (size.y) == pp::kPanelHeight);
    REQUIRE (rig.model->laidOut().width == pp::kPanelWidth);
    REQUIRE (rig.model->laidOut().height == pp::kPanelHeight);
    REQUIRE_FALSE (rig.headless.view->wantsPlate());
    REQUIRE_FALSE (rig.headless.view->escapeDismisses());
}

TEST_CASE ("Plugin picker view lays out in a window shorter than it asks for, the list giving up the room")
{
    Rig rig (60);
    const int fullList = rig.model->laidOut().list.height;
    rig.headless.granted = ImVec2 (static_cast<float> (pp::kPanelWidth), 400.0f);
    rig.headless.frame();
    REQUIRE (rig.model->laidOut().height == 400);
    REQUIRE (rig.model->laidOut().list.height == fullList - (pp::kPanelHeight - 400));
    for (const char* action : { "browse", "scan", "close" })
    {
        ImVec2 min, max;
        REQUIRE (rig.headless.view->controlRectForScenario (action, min, max));
        REQUIRE (max.y <= 400.0f);
    }
    rig.headless.click ("close");
    REQUIRE (rig.pressed == std::vector<pp::Action> { pp::Action::close });
    // The view still asks for its own size, so the window can give it back.
    REQUIRE (static_cast<int> (rig.headless.view->preferredSize().y) == pp::kPanelHeight);
}

TEST_CASE ("Plugin picker view picks a row when the button comes up on the row it went down on")
{
    Rig rig;
    rig.headless.click ("row:Row 101  (CLAP)");
    REQUIRE (rig.picked == std::vector<std::string> { "Row 101" });

    SECTION ("a press dragged off its row picks nothing")
    {
        rig.headless.move (rig.headless.point ("row:Row 100  (CLAP)"));
        rig.headless.button (true);
        rig.headless.move (rig.headless.point ("row:Row 102  (CLAP)"));
        rig.headless.button (false);
        REQUIRE (rig.picked.size() == 1);
    }

    SECTION ("a heading picks nothing")
    {
        rig.headless.click ("heading:EVEN");
        REQUIRE (rig.picked.size() == 1);
    }
}

TEST_CASE ("Plugin picker view reports its actions and leaves out the ones not offered")
{
    Rig plain;
    ImVec2 at;
    REQUIRE_FALSE (plain.headless.view->controlPointForScenario ("hardware-insert", at, 0.5f));
    plain.headless.click ("browse");
    plain.headless.click ("scan");
    plain.headless.click ("close");
    REQUIRE (plain.pressed == std::vector<pp::Action> { pp::Action::browse, pp::Action::scan, pp::Action::close });

    Rig withHardware (3, true);
    withHardware.headless.click ("hardware-insert");
    REQUIRE (withHardware.pressed == std::vector<pp::Action> { pp::Action::hardwareInsert });
}

TEST_CASE ("Plugin picker view's grouping button switches between maker and type")
{
    Rig rig;
    rig.headless.click ("group");
    REQUIRE (rig.model->grouping() == pp::Grouping::type);
    rig.headless.click ("group");
    REQUIRE (rig.model->grouping() == pp::Grouping::maker);
}

TEST_CASE ("Plugin picker view's filter narrows the list and keeps the keys while it is typed in")
{
    Rig rig;
    auto& view = *rig.headless.view;
    REQUIRE_FALSE (view.capturesKeyboard());
    REQUIRE_FALSE (view.claimsShortcut (ShellShortcut::playStop));
    rig.headless.click ("filter");
    REQUIRE (view.capturesKeyboard());
    REQUIRE (view.claimsShortcut (ShellShortcut::playStop));
    rig.headless.type ("rOw 102");
    REQUIRE (rig.model->filter() == "rOw 102");
    REQUIRE (rig.model->shown().size() == 2);

    // Escape while typing only leaves the filter, as it was typed.
    rig.headless.key (ImGuiKey_Escape);
    REQUIRE_FALSE (view.takeDismissRequest());
    REQUIRE_FALSE (view.capturesKeyboard());
    REQUIRE (rig.model->filter() == "rOw 102");

    rig.headless.key (ImGuiKey_Escape);
    REQUIRE (view.takeDismissRequest());
    REQUIRE_FALSE (view.takeDismissRequest());
}

TEST_CASE ("Plugin picker view takes Escape as Close when nothing is typed in")
{
    Rig rig;
    rig.headless.key (ImGuiKey_Escape);
    REQUIRE (rig.headless.view->takeDismissRequest());
    REQUIRE (rig.pressed.empty());
}

TEST_CASE ("Plugin picker view scrolls its list a row or more for each wheel notch over it")
{
    Rig rig (60);
    const auto list = rig.headless.point ("list");
    REQUIRE (rig.model->maxScroll() > 10 * pp::kRowHeight);

    rig.headless.wheel (list, -1.0f);
    REQUIRE (rig.model->scroll() >= pp::kRowHeight);
    const int afterNotch = rig.model->scroll();

    // A trackpad's small steps add up rather than each rounding to nothing.
    for (int i = 0; i < 40; ++i)
        rig.headless.wheel (list, -0.025f);
    REQUIRE (rig.model->scroll() - afterNotch >= pp::kRowHeight);

    const int before = rig.model->scroll();
    rig.headless.wheel (rig.headless.point ("title"), -1.0f);
    REQUIRE (rig.model->scroll() == before);

    rig.headless.wheel (list, 1.0f);
    REQUIRE (rig.model->scroll() <= before - pp::kRowHeight);
}

TEST_CASE ("Plugin picker view's buttons are Tab stops that Return or Space presses")
{
    Rig rig;
    rig.headless.click ("filter");
    rig.headless.key (ImGuiKey_Tab);
    REQUIRE (rig.headless.view->claimsShortcut (ShellShortcut::playStop));
    rig.headless.key (ImGuiKey_Enter);
    REQUIRE (rig.model->grouping() == pp::Grouping::type);
    rig.headless.key (ImGuiKey_Space);
    REQUIRE (rig.model->grouping() == pp::Grouping::maker);
}

TEST_CASE ("Plugin picker view puts the keyboard in the filter when assistive technology focuses it")
{
    Rig rig;
    REQUIRE_FALSE (rig.headless.view->capturesKeyboard());
    rig.model->focusFilter();
    rig.headless.frame();
    rig.headless.frame();
    REQUIRE (rig.headless.view->capturesKeyboard());
    rig.headless.type ("101");
    REQUIRE (rig.model->filter() == "101");
}

TEST_CASE ("Plugin picker accessibility tree names the filter, the rows it shows and the actions")
{
    Rig rig (3, true);
    const auto nodes = duskstudio::imgui::pluginPickerNodes (*rig.model);
    const auto find = [&nodes] (const std::string& id) -> const duskstudio::a11y::Node*
    {
        const auto it = std::find_if (nodes.begin(), nodes.end(), [&id] (const auto& node) { return node.id == id; });
        return it != nodes.end() ? &*it : nullptr;
    };
    REQUIRE (find ("picker.filter") != nullptr);
    REQUIRE (find ("picker.group")->label == "Group: Maker");
    REQUIRE (find ("picker.group")->help == "Toggle plugin list grouping between manufacturer and type.");
    REQUIRE (find ("picker.row.1")->label == "Row 101  (CLAP)");
    REQUIRE (find ("picker.row.1")->parent == "picker.list");
    REQUIRE (find ("picker.hardware-insert")->label == "Hardware Insert");
    REQUIRE (find ("picker.load-soundfont") == nullptr);
    REQUIRE (find ("picker.empty") == nullptr);

    rig.model->setFilter ("no such plug-in");
    const auto empty = duskstudio::imgui::pluginPickerNodes (*rig.model);
    const auto note = std::find_if (empty.begin(), empty.end(), [] (const auto& node) { return node.id == "picker.empty"; });
    REQUIRE (note != empty.end());
    REQUIRE (note->label == "No plugins match filter.");
    REQUIRE (note->parent == "picker.list");
}

TEST_CASE ("Plugin picker view follows Appearance with light surfaces, light buttons and dark ink")
{
    struct RestoreTint
    {
        unsigned int tint = duskstudio::imgui::lightTintRgb();
        ~RestoreTint() { duskstudio::imgui::setLightTintRgb (tint); }
    } restore;
    duskstudio::imgui::setLightTintRgb (duskstudio::imgui::kDefaultLightTint);

    Rig rig (6, true);
    REQUIRE (rig.headless.view->followsAppearance());

    const auto hasColour = [] (ImU32 expected)
    {
        const auto* data = ImGui::GetDrawData();
        for (int list = 0; list < data->CmdListsCount; ++list)
            for (const auto& v : data->CmdLists[list]->VtxBuffer)
                if (v.col == expected)
                    return true;
        return false;
    };
    const auto glyphLumaRange = [] () -> std::pair<int, int>
    {
        const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
        const auto* data = ImGui::GetDrawData();
        int lowest = 255, highest = 0;
        for (int list = 0; list < data->CmdListsCount; ++list)
            for (const auto& v : data->CmdLists[list]->VtxBuffer)
            {
                if (! (v.uv.x < white.x || white.x < v.uv.x || v.uv.y < white.y || white.y < v.uv.y)) continue;
                const int r = static_cast<int> ((v.col >> IM_COL32_R_SHIFT) & 0xff);
                const int g = static_cast<int> ((v.col >> IM_COL32_G_SHIFT) & 0xff);
                const int b = static_cast<int> ((v.col >> IM_COL32_B_SHIFT) & 0xff);
                const int luma = (r * 299 + g * 587 + b * 114) / 1000;
                lowest = std::min (lowest, luma);
                highest = std::max (highest, luma);
            }
        return { lowest, highest };
    };

    const auto& lightWidgets = duskstudio::imgui::consolePalette (true).widgets;
    rig.headless.light = false;
    rig.headless.frame();
    CHECK_FALSE (hasColour (lightWidgets.panelFill));
    CHECK (glyphLumaRange().second > 128);

    rig.headless.light = true;
    rig.headless.frame();
    CHECK (hasColour (lightWidgets.panelFill));
    CHECK (hasColour (lightWidgets.fieldFill));
    CHECK (hasColour (lightWidgets.buttonOff));
    const auto [minLuma, maxLuma] = glyphLumaRange();
    CHECK (minLuma <= maxLuma);
    CHECK (maxLuma < 128);
}
