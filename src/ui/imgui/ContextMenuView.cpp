#include "ContextMenuView.h"
#include "DuskTheme.h"
#include "PanelMeasure.h"
#include "PanelText.h"
#include "../ContextMenuLayout.h"
#include "../../foundation/Text.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdlib>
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
constexpr unsigned int kThumb = 0x4a4a54ff;
constexpr float kWheelRows = 3.0f;

ImU32 rgba (unsigned int hex)
{
    return IM_COL32 ((hex >> 24) & 0xff, (hex >> 16) & 0xff, (hex >> 8) & 0xff, hex & 0xff);
}

ImU32 fromArgb (std::uint32_t argb)
{
    return IM_COL32 ((argb >> 16) & 0xff, (argb >> 8) & 0xff, argb & 0xff, (argb >> 24) & 0xff);
}

class ContextMenuViewImpl final : public DuskPanelView
{
public:
    explicit ContextMenuViewImpl (ContextMenuLevel levelToShow)
        : level (std::move (levelToShow)), size (contextMenuSize (level.items))
    {
        shownHeight = size.y;
        if (level.openSubmenuRow == nullptr)
            level.openSubmenuRow = std::make_shared<int> (-1);
        if (level.scrolled == nullptr)
            level.scrolled = std::make_shared<float> (0.0f);
        if (level.presentation && level.presentation->highlighted >= 0
            && level.presentation->highlighted < static_cast<int> (level.items.size()))
            highlighted = level.presentation->highlighted;
        if (level.highlightFirst)
            highlighted = cm::step (level.items, -1, 1);
    }

    ImVec2 preferredSize() const override { return size; }
    bool wantsPlate() const override { return false; }
    bool followsAppearance() const override { return true; }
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
        return StampHash {}.add (highlighted).add (*level.openSubmenuRow).add (dismissRequested).add (scroll()).value;
    }

    // A row by its text, or "at:<x>,<y>" for fractions of the body.
    bool controlPointForScenario (const std::string& control, ImVec2& point, float) const override
    {
        if (control.rfind ("at:", 0) == 0 && drawnScale > 0.0f)
        {
            char* end = nullptr;
            const float x = std::strtof (control.c_str() + 3, &end);
            if (end == nullptr || *end != ',')
                return false;
            const float y = std::strtof (end + 1, nullptr);
            point = ImVec2 (drawnOrigin.x + size.x * x * drawnScale, drawnOrigin.y + size.y * y * drawnScale);
            return true;
        }
        const int row = cm::find (level.items, control);
        if (row < 0 || drawnScale <= 0.0f)
            return false;
        // A row scrolled out of sight comes into it, so the press lands on it.
        reveal (row);
        const auto& item = level.items[static_cast<std::size_t> (row)];
        point = ImVec2 (drawnOrigin.x + size.x * 0.5f * drawnScale,
                        drawnOrigin.y + (static_cast<float> (cm::rowTop (level.items, row)) - scroll()
                                         + static_cast<float> (cm::rowHeight (item)) * 0.5f) * drawnScale);
        return true;
    }

    // A row by its text where it is drawn now, scrolled out of sight or not, or
    // "thumb" for the scroll thumb, drawn only while the menu scrolls.
    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override
    {
        if (drawnScale <= 0.0f)
            return false;
        if (control == "thumb")
            return thumbRect (drawnOrigin, drawnBody, drawnScale, min, max);
        const int row = cm::find (level.items, control);
        if (row < 0)
            return false;
        const float top = static_cast<float> (cm::rowTop (level.items, row)) - scroll();
        min = ImVec2 (drawnOrigin.x, drawnOrigin.y + top * drawnScale);
        max = ImVec2 (drawnOrigin.x + drawnBody.x,
                      min.y + static_cast<float> (cm::rowHeight (item (row))) * drawnScale);
        return true;
    }

    void draw (dw::Context& ctx, ImVec2 origin, ImVec2 body) override
    {
        drawnOrigin = origin;
        drawnBody = body;
        drawnScale = ctx.scale;
        shownHeight = body.y / ctx.scale;
        scroll() = std::clamp (scroll(), 0.0f, maxScroll());
        const int before = highlighted;
        takeKeys();
        if (highlighted != before && highlighted >= 0)
            reveal (highlighted);
        takeWheel (origin, body);
        takePointer (origin, body, ctx.scale);
        if (level.presentation)
        {
            level.presentation->highlighted = highlighted;
            if (dismissRequested) level.presentation->open.reset();
        }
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
        if (level.presentation) level.presentation->open.reset();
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

    float& scroll() const noexcept { return *level.scrolled; }

    bool thumbRect (ImVec2 origin, ImVec2 body, float scale, ImVec2& min, ImVec2& max) const
    {
        if (maxScroll() <= 0.0f)
            return false;
        const float track = body.y - 8.0f * scale;
        const float thumb = std::max (20.0f * scale, track * shownHeight / size.y);
        const float y = origin.y + 4.0f * scale + (track - thumb) * scroll() / maxScroll();
        min = ImVec2 (origin.x + body.x - 6.0f * scale, y);
        max = ImVec2 (origin.x + body.x - 3.0f * scale, y + thumb);
        return true;
    }

    // A menu taller than the window it opens in gets the window's height and scrolls.
    float maxScroll() const noexcept
    {
        return std::max (0.0f, size.y - shownHeight);
    }

    void reveal (int row) const
    {
        const float top = static_cast<float> (cm::rowTop (level.items, row));
        const float bottom = top + static_cast<float> (cm::rowHeight (item (row)));
        if (top - static_cast<float> (cm::kPad) < scroll())
            scroll() = top - static_cast<float> (cm::kPad);
        else if (bottom + static_cast<float> (cm::kPad) > scroll() + shownHeight)
            scroll() = bottom + static_cast<float> (cm::kPad) - shownHeight;
        scroll() = std::clamp (scroll(), 0.0f, maxScroll());
    }

    static bool inside (ImVec2 point, ImVec2 origin, ImVec2 body)
    {
        return ImGui::IsMousePosValid (&point)
            && point.x >= origin.x && point.x < origin.x + body.x
            && point.y >= origin.y && point.y < origin.y + body.y;
    }

    void takeWheel (ImVec2 origin, ImVec2 body)
    {
        const float wheel = ImGui::GetIO().MouseWheel;
        if (std::abs (wheel) < 1.0e-4f || maxScroll() <= 0.0f || ! inside (ImGui::GetIO().MousePos, origin, body))
            return;
        scroll() = std::clamp (scroll() - wheel * kWheelRows * static_cast<float> (cm::kRowHeight), 0.0f, maxScroll());
    }

    void takePointer (ImVec2 origin, ImVec2 body, float scale)
    {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const int under = inside (mouse, origin, body)
                        ? cm::rowAt (level.items, static_cast<int> (std::floor ((mouse.y - origin.y) / scale + scroll())))
                        : -1;
        const int hover = under >= 0 && cm::choosable (item (under)) ? under : -1;

        // The keyboard keeps the highlight until the pointer moves again.
        if (mouse.x < lastPointer.x || mouse.x > lastPointer.x || mouse.y < lastPointer.y || mouse.y > lastPointer.y)
        {
            lastPointer = mouse;
            highlighted = hover;
        }

        // A row is chosen when the button comes up on it, not when it goes down: closing
        // the menu while the button is held hands the rest of the click to whatever lies
        // under the menu, and on X11 the window takes that as a press of its own, which
        // a dialog behind the menu reads as a press outside it. The press has to land in
        // the menu, so the release of the click that opened the menu chooses nothing.
        const bool down = ImGui::IsMouseClicked (ImGuiMouseButton_Left) || ImGui::IsMouseClicked (ImGuiMouseButton_Right);
        const bool up = ImGui::IsMouseReleased (ImGuiMouseButton_Left) || ImGui::IsMouseReleased (ImGuiMouseButton_Right);
        if (down)
            pressedInMenu = under >= 0;
        if (up && std::exchange (pressedInMenu, false) && hover >= 0)
            choose (hover, false);
    }

    void paint (const dw::Context& ctx, ImVec2 origin, ImVec2 body) const
    {
        auto& dl = *ctx.dl;
        const bool light = isLightTheme (*ctx.theme);
        const auto& theme = *ctx.theme;

        const ImU32 fillColour = light ? theme.fieldFill : rgba (kFill);
        const ImU32 borderColour = light ? theme.pillBorder : rgba (kBorder);
        const ImU32 separatorColour = light ? dw::lerpColour (theme.fieldFill, theme.panelBorder, 0.45f)
                                            : rgba (kSeparator);
        const ImU32 headerColour = light ? IM_COL32 (0x36, 0x4c, 0x62, 0xff) : rgba (kHeader);
        const ImU32 highlightColour = light ? IM_COL32 (0xb4, 0xc9, 0xdd, 0xff) : rgba (kHighlight);
        const ImU32 textColour = light ? theme.textBright : rgba (kText);
        const ImU32 disabledColour = light ? IM_COL32 (0x62, 0x66, 0x6c, 0xff) : rgba (kTextDisabled);
        const ImU32 tickColour = light ? IM_COL32 (0x1f, 0x8a, 0x35, 0xff) : rgba (kTick);
        const ImU32 arrowColour = light ? theme.textDim : rgba (kArrow);
        const ImU32 thumbColour = light ? theme.pillDivider : rgba (kThumb);

        const ImVec2 end (origin.x + body.x, origin.y + body.y);
        dl.AddRectFilled (origin, end, fillColour, ctx.s (4.0f));
        dl.AddRect (ImVec2 (origin.x + 0.5f, origin.y + 0.5f), ImVec2 (end.x - 0.5f, end.y - 0.5f),
                    borderColour, ctx.s (4.0f), 0, ctx.s (1.0f));

        ImFont* const face = nameFace (*ctx.fonts);
        const float textSize = ctx.s (cm::kTextSize);
        const float headerSize = ctx.s (cm::kHeaderTextSize);
        const float textX = origin.x + ctx.s (static_cast<float> (cm::textX (level.items)));
        const float textRoom = end.x - ctx.s (22.0f) - textX;

        dl.PushClipRect (origin, end, true);
        for (int row = 0; row < static_cast<int> (level.items.size()); ++row)
        {
            const auto& entry = item (row);
            const float top = origin.y + ctx.s (static_cast<float> (cm::rowTop (level.items, row)) - scroll());
            const float rowH = ctx.s (static_cast<float> (cm::rowHeight (entry)));
            const float middle = top + rowH * 0.5f;

            if (entry.kind == dusk::MenuItem::Kind::separator)
            {
                dl.AddLine (ImVec2 (origin.x + ctx.s (4.0f), std::round (middle) + 0.5f),
                            ImVec2 (end.x - ctx.s (4.0f), std::round (middle) + 0.5f),
                            separatorColour, ctx.s (1.0f));
                continue;
            }
            if (entry.kind == dusk::MenuItem::Kind::header)
            {
                const auto shown = panelText (dusk::text::toUpperCase (entry.text), face, headerSize,
                                              end.x - origin.x - ctx.s (20.0f), "...");
                dl.AddText (face, headerSize, ImVec2 (origin.x + ctx.s (10.0f), std::round (middle - headerSize * 0.5f)),
                            headerColour, shown.c_str());
                continue;
            }

            const bool lit = entry.enabled && (row == highlighted || row == *level.openSubmenuRow);
            if (lit)
                dl.AddRectFilled (ImVec2 (origin.x + ctx.s (2.0f), top), ImVec2 (end.x - ctx.s (2.0f), top + rowH),
                                  highlightColour);
            if (entry.ticked)
                dl.AddCircleFilled (ImVec2 (origin.x + ctx.s (11.5f), middle), ctx.s (3.5f), tickColour, 16);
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
                        entry.enabled ? textColour : disabledColour, shown.c_str());

            if (entry.kind == dusk::MenuItem::Kind::submenu)
            {
                const float ax = end.x - ctx.s (12.0f);
                dl.AddTriangleFilled (ImVec2 (ax, middle - ctx.s (4.0f)), ImVec2 (ax, middle + ctx.s (4.0f)),
                                      ImVec2 (ax + ctx.s (5.0f), middle),
                                      entry.enabled ? arrowColour : disabledColour);
            }
        }
        ImVec2 thumbMin, thumbMax;
        if (thumbRect (origin, body, ctx.scale, thumbMin, thumbMax))
            dl.AddRectFilled (thumbMin, thumbMax, thumbColour, ctx.s (1.5f));
        dl.PopClipRect();
    }

    ContextMenuLevel level;
    ImVec2 size;
    int highlighted = -1;
    bool pressedInMenu = false;
    bool dismissRequested = false;
    float shownHeight = 0.0f;
    ImVec2 lastPointer { -FLT_MAX, -FLT_MAX };
    ImVec2 drawnOrigin { 0.0f, 0.0f };
    ImVec2 drawnBody { 0.0f, 0.0f };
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
    {
        if (entry.kind == dusk::MenuItem::Kind::separator)
            continue;
        const bool header = entry.kind == dusk::MenuItem::Kind::header;
        widest = std::max (widest, measuredTextWidth (header ? dusk::text::toUpperCase (entry.text) : entry.text,
                                                      header ? cm::kHeaderTextSize : cm::kTextSize));
    }
    return ImVec2 (static_cast<float> (cm::width (items, static_cast<int> (std::ceil (widest)))),
                   static_cast<float> (cm::height (items)));
}
} // namespace duskstudio::imgui
