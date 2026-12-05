#include "ContextMenuView.h"
#include "PanelText.h"
#include "../ContextMenuLayout.h"
#include "../../foundation/Text.h"

#ifndef DGL_NO_SHARED_RESOURCES
# include "src/Resources.hpp"
#endif

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <utility>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;
namespace cm = contextmenu;

constexpr unsigned int kFill = 0x1a1a22ff;
constexpr unsigned int kBorder = 0x3a3a44ff;
constexpr unsigned int kSeparator = 0x2a2a30ff;
constexpr unsigned int kHeader = 0x8090a0ff;
constexpr unsigned int kHighlight = 0x2a3a50ff;
constexpr unsigned int kText = 0xffffffff;
constexpr unsigned int kTextDisabled = 0x707080ff;
constexpr unsigned int kTick = 0x60d060ff;
constexpr unsigned int kArrow = 0xa0a0a8ff;
constexpr unsigned int kSwatchEdge = 0x00000099;

ImU32 rgba (unsigned int hex)
{
    return IM_COL32 ((hex >> 24) & 0xff, (hex >> 16) & 0xff, (hex >> 8) & 0xff, hex & 0xff);
}

ImU32 fromArgb (std::uint32_t argb)
{
    return IM_COL32 ((argb >> 16) & 0xff, (argb >> 8) & 0xff, argb & 0xff, (argb >> 24) & 0xff);
}

// The size has to be known before the window that would draw it exists, so the face
// the view draws its rows in is loaded once more, outside any Dear ImGui context, to
// measure with. Never freed: it lives for the process.
ImFont* measuringFace()
{
   #ifndef DGL_NO_SHARED_RESOURCES
    static ImFont* const face = []() -> ImFont*
    {
        auto* atlas = new ImFontAtlas();
        ImFontConfig config;
        config.FontDataOwnedByAtlas = false;
        config.OversampleH = 1;
        config.OversampleV = 1;
        auto* font = atlas->AddFontFromMemoryTTF (const_cast<char*> (daf_resources::dejavusans_ttf),
                                                  static_cast<int> (daf_resources::dejavusans_ttf_size),
                                                  cm::kTextSize, &config, dw::textEntryGlyphRanges());
        return font != nullptr && atlas->Build() ? font : nullptr;
    }();
    return face;
   #else
    return nullptr;
   #endif
}

float textWidth (const std::string& text, float size)
{
    const auto shown = displayText (text);
    if (auto* face = measuringFace())
        return face->CalcTextSizeA (size, FLT_MAX, 0.0f, shown.c_str(), shown.c_str() + shown.size()).x;
    std::size_t characters = 0;
    for (const char c : shown)
        if ((static_cast<unsigned char> (c) & 0xc0) != 0x80) ++characters;
    return 0.62f * size * static_cast<float> (characters);
}

class ContextMenuViewImpl final : public DuskPanelView
{
public:
    explicit ContextMenuViewImpl (ContextMenuLevel levelToShow)
        : level (std::move (levelToShow)), size (contextMenuSize (level.items))
    {
        if (level.openSubmenuRow == nullptr)
            level.openSubmenuRow = std::make_shared<int> (-1);
        if (level.highlightFirst)
            highlighted = cm::step (level.items, -1, 1);
    }

    ImVec2 preferredSize() const override { return size; }
    bool wantsPlate() const override { return false; }
    bool escapeDismisses() const override { return false; }
    bool marksMissingGlyphs() const override { return true; }
    bool takeDismissRequest() override { return std::exchange (dismissRequested, false); }

    // The rows' keys, replayed from the shell when the child does not hold the
    // keyboard. Space, Home and the rest of the shell's dialog keys pass through to
    // it, as they do past every modal.
    bool keepsKey (const KeyChord& chord) const override
    {
        static constexpr ImGuiKey kept[] { ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow,
                                           ImGuiKey_RightArrow, ImGuiKey_Enter, ImGuiKey_KeypadEnter,
                                           ImGuiKey_Escape };
        return ! chord.command() && ! chord.alt
            && std::find (std::begin (kept), std::end (kept), chord.key) != std::end (kept);
    }

    std::optional<std::uint64_t> liveStamp() override
    {
        return StampHash {}.add (highlighted).add (*level.openSubmenuRow).add (dismissRequested).value;
    }

    // A row by its text, or "at:<x>,<y>" for fractions of the body.
    bool controlPointForScenario (const std::string& control, ImVec2& point, float) const override
    {
        if (control.rfind ("at:", 0) == 0 && drawnScale > 0.0f)
        {
            float x = 0.0f, y = 0.0f;
            if (std::sscanf (control.c_str() + 3, "%f,%f", &x, &y) != 2)
                return false;
            point = ImVec2 (drawnOrigin.x + size.x * x * drawnScale, drawnOrigin.y + size.y * y * drawnScale);
            return true;
        }
        const int row = cm::find (level.items, control);
        if (row < 0 || drawnScale <= 0.0f)
            return false;
        const auto& item = level.items[static_cast<std::size_t> (row)];
        point = ImVec2 (drawnOrigin.x + size.x * 0.5f * drawnScale,
                        drawnOrigin.y + (static_cast<float> (cm::rowTop (level.items, row))
                                         + static_cast<float> (cm::rowHeight (item)) * 0.5f) * drawnScale);
        return true;
    }

    void draw (dw::Context& ctx, ImVec2 origin, ImVec2 body) override
    {
        drawnOrigin = origin;
        drawnScale = ctx.scale;
        takeKeys();
        takePointer (origin, body, ctx.scale);
        paint (ctx, origin, body);
    }

private:
    const dusk::MenuItem& item (int row) const { return level.items[static_cast<std::size_t> (row)]; }

    void choose (int row, bool byKeyboard)
    {
        if (row < 0 || ! cm::choosable (item (row)))
            return;
        if (item (row).kind == dusk::MenuItem::Kind::submenu)
            *level.openSubmenuRow = row;
        if (level.chosen)
            level.chosen (row, byKeyboard);
    }

    void takeKeys()
    {
        if (ImGui::IsKeyPressed (ImGuiKey_DownArrow))
            highlighted = cm::step (level.items, highlighted, 1);
        if (ImGui::IsKeyPressed (ImGuiKey_UpArrow))
            highlighted = cm::step (level.items, highlighted, -1);

        const bool activate = ImGui::IsKeyPressed (ImGuiKey_Enter, false)
                           || ImGui::IsKeyPressed (ImGuiKey_KeypadEnter, false);
        const bool opensSubmenu = highlighted >= 0
                               && item (highlighted).kind == dusk::MenuItem::Kind::submenu;
        if (activate || (opensSubmenu && ImGui::IsKeyPressed (ImGuiKey_RightArrow, false)))
            choose (highlighted, true);

        if (ImGui::IsKeyPressed (ImGuiKey_Escape, false)
            || (level.submenu && ImGui::IsKeyPressed (ImGuiKey_LeftArrow, false)))
            dismissRequested = true;
    }

    void takePointer (ImVec2 origin, ImVec2 body, float scale)
    {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const bool inside = ImGui::IsMousePosValid (&mouse)
                         && mouse.x >= origin.x && mouse.x < origin.x + body.x
                         && mouse.y >= origin.y && mouse.y < origin.y + body.y;
        const int under = inside ? cm::rowAt (level.items, static_cast<int> (std::floor ((mouse.y - origin.y) / scale)))
                                 : -1;
        const int hover = under >= 0 && cm::choosable (item (under)) ? under : -1;

        // The keyboard keeps the highlight until the pointer moves again.
        if (mouse.x < lastPointer.x || mouse.x > lastPointer.x || mouse.y < lastPointer.y || mouse.y > lastPointer.y)
        {
            lastPointer = mouse;
            highlighted = hover;
        }

        if (hover >= 0 && (ImGui::IsMouseClicked (ImGuiMouseButton_Left)
                           || ImGui::IsMouseClicked (ImGuiMouseButton_Right)))
            choose (hover, false);
    }

    void paint (const dw::Context& ctx, ImVec2 origin, ImVec2 body) const
    {
        auto& dl = *ctx.dl;
        const ImVec2 end (origin.x + body.x, origin.y + body.y);
        dl.AddRectFilled (origin, end, rgba (kFill), ctx.s (4.0f));
        dl.AddRect (ImVec2 (origin.x + 0.5f, origin.y + 0.5f), ImVec2 (end.x - 0.5f, end.y - 0.5f),
                    rgba (kBorder), ctx.s (4.0f), 0, ctx.s (1.0f));

        ImFont* const face = nameFace (*ctx.fonts);
        const float textSize = ctx.s (cm::kTextSize);
        const float headerSize = ctx.s (cm::kHeaderTextSize);
        const float textX = origin.x + ctx.s (static_cast<float> (cm::textX (level.items)));
        const float textRoom = end.x - ctx.s (22.0f) - textX;

        for (int row = 0; row < static_cast<int> (level.items.size()); ++row)
        {
            const auto& entry = item (row);
            const float top = origin.y + ctx.s (static_cast<float> (cm::rowTop (level.items, row)));
            const float rowH = ctx.s (static_cast<float> (cm::rowHeight (entry)));
            const float middle = top + rowH * 0.5f;

            if (entry.kind == dusk::MenuItem::Kind::separator)
            {
                dl.AddLine (ImVec2 (origin.x + ctx.s (4.0f), std::round (middle) + 0.5f),
                            ImVec2 (end.x - ctx.s (4.0f), std::round (middle) + 0.5f),
                            rgba (kSeparator), ctx.s (1.0f));
                continue;
            }
            if (entry.kind == dusk::MenuItem::Kind::header)
            {
                const auto shown = panelText (dusk::text::toUpperCase (entry.text), face, headerSize,
                                              end.x - origin.x - ctx.s (20.0f), "...");
                dl.AddText (face, headerSize, ImVec2 (origin.x + ctx.s (10.0f), std::round (middle - headerSize * 0.5f)),
                            rgba (kHeader), shown.c_str());
                continue;
            }

            const bool lit = entry.enabled && (row == highlighted || row == *level.openSubmenuRow);
            if (lit)
                dl.AddRectFilled (ImVec2 (origin.x + ctx.s (2.0f), top), ImVec2 (end.x - ctx.s (2.0f), top + rowH),
                                  rgba (kHighlight));
            if (entry.ticked)
                dl.AddCircleFilled (ImVec2 (origin.x + ctx.s (11.5f), middle), ctx.s (3.5f), rgba (kTick), 16);
            if (entry.colour != 0)
            {
                const float half = ctx.s (static_cast<float> (cm::kSwatchSize)) * 0.5f;
                const float left = origin.x + ctx.s (static_cast<float> (cm::kTextX));
                const ImVec2 a (left, middle - half);
                const ImVec2 b (left + half * 2.0f, middle + half);
                dl.AddRectFilled (a, b, fromArgb (entry.colour), ctx.s (3.0f));
                dl.AddRect (a, b, rgba (kSwatchEdge), ctx.s (3.0f), 0, ctx.s (1.0f));
            }

            const auto shown = panelText (entry.text, face, textSize, textRoom, "...");
            dl.AddText (face, textSize, ImVec2 (textX, std::round (middle - textSize * 0.5f)),
                        rgba (entry.enabled ? kText : kTextDisabled), shown.c_str());

            if (entry.kind == dusk::MenuItem::Kind::submenu)
            {
                const float ax = end.x - ctx.s (12.0f);
                dl.AddTriangleFilled (ImVec2 (ax, middle - ctx.s (4.0f)), ImVec2 (ax, middle + ctx.s (4.0f)),
                                      ImVec2 (ax + ctx.s (5.0f), middle),
                                      rgba (entry.enabled ? kArrow : kTextDisabled));
            }
        }
    }

    ContextMenuLevel level;
    ImVec2 size;
    int highlighted = -1;
    bool dismissRequested = false;
    ImVec2 lastPointer { -FLT_MAX, -FLT_MAX };
    ImVec2 drawnOrigin { 0.0f, 0.0f };
    float drawnScale = 0.0f;
};
} // namespace

std::unique_ptr<DuskPanelView> makeContextMenuView (ContextMenuLevel level)
{
    return std::make_unique<ContextMenuViewImpl> (std::move (level));
}

ImVec2 contextMenuSize (const std::vector<dusk::MenuItem>& items)
{
    float widest = 0.0f;
    for (const auto& entry : items)
        if (entry.kind != dusk::MenuItem::Kind::separator)
            widest = std::max (widest, textWidth (entry.kind == dusk::MenuItem::Kind::header
                                                      ? dusk::text::toUpperCase (entry.text) : entry.text,
                                                  entry.kind == dusk::MenuItem::Kind::header ? cm::kHeaderTextSize
                                                                                             : cm::kTextSize));
    return ImVec2 (static_cast<float> (cm::width (items, static_cast<int> (std::ceil (widest)))),
                   static_cast<float> (cm::height (items)));
}
} // namespace duskstudio::imgui
