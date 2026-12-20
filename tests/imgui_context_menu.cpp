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
using Catch::Matchers::WithinAbs;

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
    // `shown` is the height the window grants the menu, its own height by default.
    explicit HeadlessMenu (ContextMenuLevel level, float shown = 0.0f)
        : shownHeight (shown)
    {
        context = ImGui::CreateContext();
        ImGui::SetCurrentContext (context);
        auto& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.DisplaySize = ImVec2 (600.0f, 600.0f);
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
        ctx.theme = &duskstudio::imgui::consolePalette (light).widgets;
        ctx.fonts = &fonts;
        ctx.drag = &drag;
        ctx.scale = 1.0f;
        const auto wanted = view->preferredSize();
        view->draw (ctx, ImVec2 (0.0f, 0.0f), ImVec2 (wanted.x, shownHeight > 0.0f ? shownHeight : wanted.y));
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

    void wheel (ImVec2 point, float amount)
    {
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent (point.x, point.y);
        frame();
        io.AddMouseWheelEvent (0.0f, amount);
        frame();
    }

    // A row's drawn top and bottom, scroll included.
    std::pair<float, float> rowSpan (const std::string& row) const
    {
        ImVec2 min, max;
        REQUIRE (view->controlRectForScenario (row, min, max));
        return { min.y, max.y };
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
    bool light = false;

private:
    float shownHeight = 0.0f;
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

namespace
{
constexpr float kShown = 200.0f;

dusk::MenuModel tall()
{
    dusk::MenuModel colours;
    colours.addColourItem (90, "Red", 0xffd04040u);
    dusk::MenuModel menu;
    for (int i = 0; i < 26; ++i)
        menu.addItem (i + 1, "Row " + std::to_string (i + 1));
    menu.addSubMenu ("Colour", colours);
    return menu;
}

bool inSight (const std::pair<float, float>& span)
{
    return span.first >= 0.0f && span.second <= kShown;
}
} // namespace

TEST_CASE ("a context menu taller than its window keeps the row the keyboard lights in sight")
{
    const auto menu = tall();
    REQUIRE (duskstudio::imgui::contextMenuSize (menu.items()).y > kShown);
    HeadlessMenu headless (levelOf (menu), kShown);
    REQUIRE_FALSE (inSight (headless.rowSpan ("Colour")));
    for (int i = 0; i < 27; ++i)
        headless.key (ImGuiKey_DownArrow);
    REQUIRE (inSight (headless.rowSpan ("Colour")));
    REQUIRE_THAT (headless.rowSpan ("Colour").second, WithinAbs (kShown - cm::kPad, 1.0e-3));
    REQUIRE_FALSE (inSight (headless.rowSpan ("Row 1")));
    headless.key (ImGuiKey_Enter);
    REQUIRE (headless.chosen == std::vector<int> { 26 });
}

TEST_CASE ("a context menu's wheel scrolls it and stops at either end")
{
    const auto menu = tall();
    HeadlessMenu headless (levelOf (menu), kShown);
    const ImVec2 over (50.0f, 100.0f);
    const auto top = headless.rowSpan ("Row 1");
    REQUIRE_THAT (top.first, WithinAbs (cm::kPad, 1.0e-3));

    headless.wheel (over, 1.0f);
    REQUIRE_THAT (headless.rowSpan ("Row 1").first, WithinAbs (top.first, 1.0e-3));

    headless.wheel (over, -1.0f);
    REQUIRE_THAT (headless.rowSpan ("Row 1").first, WithinAbs (top.first - 3.0f * cm::kRowHeight, 1.0e-3));

    for (int i = 0; i < 20; ++i)
        headless.wheel (over, -1.0f);
    REQUIRE_THAT (headless.rowSpan ("Colour").second, WithinAbs (kShown - cm::kPad, 1.0e-3));

    for (int i = 0; i < 20; ++i)
        headless.wheel (over, 1.0f);
    REQUIRE_THAT (headless.rowSpan ("Row 1").first, WithinAbs (top.first, 1.0e-3));

    SECTION ("and a wheel beside the menu leaves it")
    {
        headless.wheel (ImVec2 (500.0f, 500.0f), -1.0f);
        REQUIRE_THAT (headless.rowSpan ("Row 1").first, WithinAbs (top.first, 1.0e-3));
    }
}

TEST_CASE ("a press on a scrolled context menu picks the row drawn under it")
{
    const auto menu = tall();
    HeadlessMenu headless (levelOf (menu), kShown);
    const ImVec2 firstRow (50.0f, static_cast<float> (cm::kPad + cm::kRowHeight / 2));
    headless.wheel (firstRow, -1.0f);
    headless.clickAt (firstRow);
    REQUIRE (headless.chosen == std::vector<int> { 3 });

    SECTION ("and a row out of sight is brought in before a press lands on it")
    {
        REQUIRE_FALSE (inSight (headless.rowSpan ("Row 20")));
        REQUIRE (headless.click ("Row 20"));
        REQUIRE (inSight (headless.rowSpan ("Row 20")));
        REQUIRE (headless.chosen == std::vector<int> { 3, 19 });
    }
}

TEST_CASE ("a context menu draws its scroll thumb only while it scrolls")
{
    ImVec2 min, max;
    HeadlessMenu fits (levelOf (sample()));
    REQUIRE_FALSE (fits.view->controlRectForScenario ("thumb", min, max));

    HeadlessMenu scrolls (levelOf (tall()), kShown);
    REQUIRE (scrolls.view->controlRectForScenario ("thumb", min, max));
    const float atTop = min.y;
    REQUIRE (max.y - min.y < kShown);
    scrolls.wheel (ImVec2 (50.0f, 100.0f), -1.0f);
    REQUIRE (scrolls.view->controlRectForScenario ("thumb", min, max));
    REQUIRE (min.y > atTop);
}

TEST_CASE ("a scrolled context menu shares how far it scrolled, so a submenu opens beside its row")
{
    const auto menu = tall();
    auto level = levelOf (menu);
    level.scrolled = std::make_shared<float> (0.0f);
    const auto scrolled = level.scrolled;
    HeadlessMenu headless (std::move (level), kShown);
    REQUIRE (headless.click ("Colour"));
    REQUIRE (*scrolled > 0.0f);
    const int row = cm::find (menu.items(), "Colour");
    REQUIRE_THAT (headless.rowSpan ("Colour").first,
                  WithinAbs (static_cast<float> (cm::shownRowTop (menu.items(), row, *scrolled)), 0.5));
    REQUIRE (cm::shownRowTop (menu.items(), row, *scrolled) < cm::rowTop (menu.items(), row));
}

TEST_CASE ("a context menu row is chosen when the button comes up on it, after a press inside the menu")
{
    const auto menu = sample();
    HeadlessMenu headless (levelOf (menu));
    const float x = headless.view->preferredSize().x * 0.5f;
    const ImVec2 mute (x, static_cast<float> (cm::rowTop (menu.items(), 4) + 4));
    auto& io = ImGui::GetIO();

    io.AddMousePosEvent (mute.x, mute.y);
    headless.frame();
    io.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
    headless.frame();
    REQUIRE (headless.chosen.empty());
    io.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
    headless.frame();
    REQUIRE (headless.chosen == std::vector<int> { 4 });

    SECTION ("and a release with no press in the menu chooses nothing")
    {
        io.AddMousePosEvent (500.0f, 500.0f);
        headless.frame();
        io.AddMouseButtonEvent (ImGuiMouseButton_Left, true);
        headless.frame();
        io.AddMousePosEvent (mute.x, mute.y);
        headless.frame();
        io.AddMouseButtonEvent (ImGuiMouseButton_Left, false);
        headless.frame();
        REQUIRE (headless.chosen == std::vector<int> { 4 });
    }
}

TEST_CASE ("a menu opens below its anchor, above it where the window ends, and a dropped list never covers its box")
{
    SECTION ("a menu that fits below opens there")
    {
        const auto placed = cm::place (100, std::nullopt, 200, 600);
        REQUIRE (placed.y == 100);
        REQUIRE (placed.height == 200);
    }
    SECTION ("a menu at a point opens above it, sliding to the window's top")
    {
        REQUIRE (cm::place (500, std::nullopt, 200, 600).y == 300);
        REQUIRE (cm::place (300, std::nullopt, 400, 600).y == 8);
    }
    SECTION ("a dropped list opens above its box when it does not fit below")
    {
        const auto placed = cm::place (500, 470, 200, 600);
        REQUIRE (placed.y + placed.height == 470);
        REQUIRE (placed.height == 200);
    }
    SECTION ("a dropped list that fits neither way takes the roomier side, shortened")
    {
        const auto below = cm::place (250, 220, 500, 600);
        REQUIRE (below.y == 250);
        REQUIRE (below.height == 600 - 8 - 250);
        const auto above = cm::place (350, 320, 500, 600);
        REQUIRE (above.y + above.height == 320);
        REQUIRE (above.height == 320 - 8);
    }
}

TEST_CASE ("a context menu view follows Appearance with a light surface and dark ink")
{
    struct RestoreTint
    {
        unsigned int tint = duskstudio::imgui::lightTintRgb();
        ~RestoreTint() { duskstudio::imgui::setLightTintRgb (tint); }
    } restore;
    duskstudio::imgui::setLightTintRgb (duskstudio::imgui::kDefaultLightTint);

    HeadlessMenu headless (levelOf (sample()));
    REQUIRE (headless.view->followsAppearance());

    const auto hasColour = [] (ImU32 expected)
    {
        const auto* data = ImGui::GetDrawData();
        for (int list = 0; list < data->CmdListsCount; ++list)
            for (const auto& v : data->CmdLists[list]->VtxBuffer)
                if (v.col == expected)
                    return true;
        return false;
    };
    const auto maxGlyphLuma = []
    {
        const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
        const auto* data = ImGui::GetDrawData();
        int highest = 0;
        for (int list = 0; list < data->CmdListsCount; ++list)
            for (const auto& v : data->CmdLists[list]->VtxBuffer)
            {
                if (! (v.uv.x < white.x || white.x < v.uv.x || v.uv.y < white.y || white.y < v.uv.y)) continue;
                const int r = static_cast<int> ((v.col >> IM_COL32_R_SHIFT) & 0xff);
                const int g = static_cast<int> ((v.col >> IM_COL32_G_SHIFT) & 0xff);
                const int b = static_cast<int> ((v.col >> IM_COL32_B_SHIFT) & 0xff);
                highest = std::max (highest, (r * 299 + g * 587 + b * 114) / 1000);
            }
        return highest;
    };

    const auto& lightWidgets = duskstudio::imgui::consolePalette (true).widgets;
    headless.light = false;
    headless.frame();
    CHECK_FALSE (hasColour (lightWidgets.fieldFill));
    CHECK (maxGlyphLuma() > 128);

    headless.light = true;
    headless.frame();
    CHECK (hasColour (lightWidgets.fieldFill));
    CHECK (maxGlyphLuma() < 128);
}
