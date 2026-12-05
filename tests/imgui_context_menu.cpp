#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "foundation/MenuModel.h"
#include "ui/ContextMenuLayout.h"
#include "ui/imgui/ContextMenuView.h"
#include "ui/imgui/DuskTheme.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

// The context menu's rows and the native view that draws them, with no window and no
// GL: a frame is submitted, pointer and key events go through Dear ImGui's own input
// queue, and what is asserted is which row the view reports chosen.

namespace cm = duskstudio::contextmenu;
namespace dw = DuskWidgets;
using duskstudio::imgui::ContextMenuLevel;
using duskstudio::imgui::DuskPanelView;

namespace
{
dusk::MenuModel sample()
{
    dusk::MenuModel colours;
    colours.addColourItem (20, "Red", 0xffd04040u).addColourItem (21, "Blue", 0xff4060d0u, true);

    dusk::MenuModel menu;
    menu.addHeader ("Track")
        .addItem (1, "Rename...")
        .addItem (2, "Freeze", false)
        .addSeparator()
        .addItem (3, "Mute", true, true)
        .addSubMenu ("Colour", colours)
        .addItem (4, "Delete");
    return menu;
}

class HeadlessMenu
{
public:
    explicit HeadlessMenu (ContextMenuLevel level)
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.DisplaySize = ImVec2 (600.0f, 600.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.Fonts->AddFontDefault();
        io.Fonts->Build();
        io.Fonts->SetTexID (static_cast<ImTextureID> (1));
        ImFont* const font = io.Fonts->Fonts.front();
        fonts.caption = fonts.label = fonts.pill = fonts.band = font;
        fonts.title = fonts.value = fonts.valueLarge = fonts.textEntry = font;

        level.chosen = [this] (int row, bool byKeyboard)
        {
            chosen.push_back (row);
            lastByKeyboard = byKeyboard;
        };
        view = duskstudio::imgui::makeContextMenuView (std::move (level));
        frame();
    }

    ~HeadlessMenu()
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
        ctx.theme = &duskstudio::imgui::consolePalette().widgets;
        ctx.fonts = &fonts;
        ctx.drag = &drag;
        ctx.scale = 1.0f;
        view->draw (ctx, ImVec2 (0.0f, 0.0f), view->preferredSize());
        ImGui::End();
        ImGui::Render();
    }

    void key (ImGuiKey key)
    {
        ImGui::GetIO().AddKeyEvent (key, true);
        frame();
        ImGui::GetIO().AddKeyEvent (key, false);
        frame();
    }

    void clickAt (ImVec2 point)
    {
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent (point.x, point.y);
        frame();
        io.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
        frame();
        io.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
        frame();
    }

    bool click (const std::string& row)
    {
        ImVec2 point;
        if (! view->controlPointForScenario (row, point))
            return false;
        clickAt (point);
        return true;
    }

    std::unique_ptr<DuskPanelView> view;
    std::vector<int> chosen;
    bool lastByKeyboard = false;

private:
    ImGuiContext* context = nullptr;
    dw::Fonts fonts;
    dw::DragState drag;
};

ContextMenuLevel levelOf (const dusk::MenuModel& model, bool submenu = false)
{
    ContextMenuLevel level;
    level.items = model.items();
    level.submenu = submenu;
    level.openSubmenuRow = std::make_shared<int> (-1);
    return level;
}
} // namespace

TEST_CASE ("context menu rows stack in the order and heights the menu lists")
{
    const auto menu = sample();
    const auto& items = menu.items();
    REQUIRE (cm::rowTop (items, 0) == cm::kPad);
    REQUIRE (cm::rowTop (items, 1) == cm::kPad + cm::kHeaderHeight);
    REQUIRE (cm::rowTop (items, 4) == cm::kPad + cm::kHeaderHeight + cm::kRowHeight * 2 + cm::kSeparatorHeight);
    REQUIRE (cm::height (items) == cm::kPad * 2 + cm::kHeaderHeight + cm::kSeparatorHeight + cm::kRowHeight * 5);
    for (int row = 0; row < static_cast<int> (items.size()); ++row)
    {
        REQUIRE (cm::rowAt (items, cm::rowTop (items, row)) == row);
        REQUIRE (cm::rowAt (items, cm::rowTop (items, row) + cm::rowHeight (items[(std::size_t) row]) - 1) == row);
    }
    REQUIRE (cm::rowAt (items, 0) == -1);
    REQUIRE (cm::rowAt (items, cm::height (items) - 1) == -1);
    REQUIRE (cm::height ({}) == cm::kMinHeight);
}

TEST_CASE ("context menu keyboard steps skip headers, separators and disabled rows")
{
    const auto menu = sample();
    const auto& items = menu.items();
    REQUIRE (cm::step (items, -1, 1) == 1);
    REQUIRE (cm::step (items, 1, 1) == 4);
    REQUIRE (cm::step (items, 4, 1) == 5);
    REQUIRE (cm::step (items, 6, 1) == 1);
    REQUIRE (cm::step (items, -1, -1) == 6);
    REQUIRE (cm::step (items, 1, -1) == 6);
    REQUIRE (cm::find (items, "Freeze") == -1);
    REQUIRE (cm::find (items, "Track") == -1);
    REQUIRE (cm::find (items, "Colour") == 5);

    dusk::MenuModel nothing;
    nothing.addHeader ("Empty").addSeparator().addItem (1, "Off", false);
    REQUIRE (cm::step (nothing.items(), -1, 1) == -1);
}

TEST_CASE ("context menu width leaves room for the swatch column only when an item has one")
{
    const auto plain = sample();
    REQUIRE_FALSE (cm::hasSwatch (plain.items()));
    REQUIRE (cm::width (plain.items(), 100) == 100 + cm::kTextX + cm::kTrailing);
    const auto& colours = plain.items()[5].submenu;
    REQUIRE (cm::hasSwatch (colours));
    REQUIRE (cm::width (colours, 100) == 100 + cm::kTextX + cm::kSwatchColumn + cm::kTrailing);
    REQUIRE (cm::width (colours, 0) == cm::kMinWidth);
    REQUIRE (cm::width (colours, 5000) == cm::kMaxWidth);
}

TEST_CASE ("context menu view is sized to its widest row")
{
    dusk::MenuModel narrow;
    narrow.addItem (1, "A");
    dusk::MenuModel wide;
    wide.addItem (1, "A").addItem (2, "A considerably longer menu entry than the other");
    const auto narrowSize = duskstudio::imgui::contextMenuSize (narrow.items());
    const auto wideSize = duskstudio::imgui::contextMenuSize (wide.items());
    REQUIRE_THAT (narrowSize.x, Catch::Matchers::WithinAbs (cm::kMinWidth, 1.0e-6));
    REQUIRE (wideSize.x > narrowSize.x);
    REQUIRE (wideSize.x <= static_cast<float> (cm::kMaxWidth));
    REQUIRE_THAT (wideSize.y, Catch::Matchers::WithinAbs (cm::height (wide.items()), 1.0e-6));
}

TEST_CASE ("context menu view reports the row a click lands on and ignores the rest")
{
    const auto menu = sample();
    HeadlessMenu headless (levelOf (menu));
    REQUIRE (headless.click ("Mute"));
    REQUIRE (headless.chosen == std::vector<int> { 4 });
    REQUIRE_FALSE (headless.lastByKeyboard);

    REQUIRE_FALSE (headless.click ("Freeze"));
    const float x = headless.view->preferredSize().x * 0.5f;
    headless.clickAt (ImVec2 (x, static_cast<float> (cm::rowTop (menu.items(), 2) + 2)));
    headless.clickAt (ImVec2 (x, static_cast<float> (cm::rowTop (menu.items(), 0) + 2)));
    headless.clickAt (ImVec2 (x, static_cast<float> (cm::rowTop (menu.items(), 3) + 2)));
    REQUIRE (headless.chosen == std::vector<int> { 4 });

    REQUIRE (headless.click ("Colour"));
    REQUIRE (headless.chosen == std::vector<int> { 4, 5 });
}

TEST_CASE ("context menu view walks its rows from the keyboard and keeps only its own keys")
{
    const auto menu = sample();
    auto level = levelOf (menu);
    const auto openRow = level.openSubmenuRow;
    HeadlessMenu headless (std::move (level));

    headless.key (ImGuiKey_DownArrow);
    headless.key (ImGuiKey_DownArrow);
    headless.key (ImGuiKey_Enter);
    REQUIRE (headless.chosen == std::vector<int> { 4 });
    REQUIRE (headless.lastByKeyboard);

    headless.key (ImGuiKey_UpArrow);
    headless.key (ImGuiKey_UpArrow);
    headless.key (ImGuiKey_KeypadEnter);
    REQUIRE (headless.chosen == std::vector<int> { 4, 6 });

    headless.key (ImGuiKey_Space);
    headless.key (ImGuiKey_DownArrow);
    headless.key (ImGuiKey_RightArrow);
    REQUIRE (headless.chosen.size() == 2);
    headless.key (ImGuiKey_UpArrow);
    headless.key (ImGuiKey_UpArrow);
    headless.key (ImGuiKey_RightArrow);
    REQUIRE (headless.chosen == std::vector<int> { 4, 6, 5 });
    REQUIRE (*openRow == 5);

    REQUIRE_FALSE (headless.view->takeDismissRequest());
    headless.key (ImGuiKey_LeftArrow);
    REQUIRE_FALSE (headless.view->takeDismissRequest());
    headless.key (ImGuiKey_Escape);
    REQUIRE (headless.view->takeDismissRequest());
    REQUIRE_FALSE (headless.view->takeDismissRequest());

    using duskstudio::imgui::KeyChord;
    REQUIRE (headless.view->keepsKey (KeyChord { ImGuiKey_DownArrow }));
    REQUIRE (headless.view->keepsKey (KeyChord { ImGuiKey_Enter }));
    REQUIRE_FALSE (headless.view->keepsKey (KeyChord { ImGuiKey_Space }));
    REQUIRE_FALSE (headless.view->keepsKey (KeyChord { ImGuiKey_Home }));
    REQUIRE_FALSE (headless.view->keepsKey (KeyChord { ImGuiKey_Z, true }));
}

TEST_CASE ("a context submenu closes on Left and can start on its first row")
{
    auto level = levelOf (dusk::MenuModel().addHeader ("Colours").addColourItem (20, "Red", 0xffd04040u)
                                                                  .addColourItem (21, "Blue", 0xff4060d0u),
                          true);
    level.highlightFirst = true;
    HeadlessMenu headless (std::move (level));
    headless.key (ImGuiKey_Enter);
    REQUIRE (headless.chosen == std::vector<int> { 1 });
    headless.key (ImGuiKey_LeftArrow);
    REQUIRE (headless.view->takeDismissRequest());
}

TEST_CASE ("the pointer takes the highlight back from the keyboard")
{
    const auto menu = sample();
    HeadlessMenu headless (levelOf (menu));
    headless.key (ImGuiKey_DownArrow);
    const float x = headless.view->preferredSize().x * 0.5f;
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent (x, static_cast<float> (cm::rowTop (menu.items(), 6) + 4));
    headless.frame();
    headless.key (ImGuiKey_Enter);
    REQUIRE (headless.chosen == std::vector<int> { 6 });
}
