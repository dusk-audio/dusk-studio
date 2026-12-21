#include "AlertView.h"
#include "DuskTheme.h"
#include "PanelMeasure.h"
#include "PanelText.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <utility>
#include <vector>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;
namespace al = alerts;

constexpr unsigned int kFill = 0x1a1a22ff;
constexpr unsigned int kTitle = 0xffffffff;
constexpr unsigned int kBody = 0xd0d0d4ff;
constexpr unsigned int kButton = 0x262630ff;
constexpr unsigned int kButtonHover = 0x30303cff;
constexpr unsigned int kDestructive = 0x7a3030ff;
constexpr unsigned int kDestructiveHover = 0x8a3838ff;
constexpr unsigned int kButtonDown = 0x5a4880ff;
constexpr unsigned int kButtonEdge = 0x3a3a44ff;
constexpr unsigned int kFocus = 0x6a5aa0ff;
constexpr unsigned int kFieldFill = 0x14141aff;
constexpr unsigned int kFieldEdge = 0x34343cff;
constexpr unsigned int kFieldText = 0xe0e0e4ff;
constexpr std::size_t kFieldCapacity = 4096;
constexpr const char* kFieldControl = "##field";

ImU32 rgba (unsigned int hex)
{
    return IM_COL32 ((hex >> 24) & 0xff, (hex >> 16) & 0xff, (hex >> 8) & 0xff, hex & 0xff);
}

float measure (const std::string& text, float size)
{
    return measuredTextWidth (text, size);
}

class AlertViewImpl final : public DuskPanelView
{
public:
    explicit AlertViewImpl (AlertContent shown)
        : content (std::move (shown)), preferred (alertLayout (content.spec)), laid (preferred),
          field (kFieldCapacity, '\0')
    {
        std::snprintf (field.data(), field.size(), "%s", content.spec.initialText.c_str());
        focusField = content.spec.kind == al::Kind::text;
    }

    ImVec2 preferredSize() const override
    {
        return ImVec2 (static_cast<float> (preferred.width), static_cast<float> (preferred.height));
    }

    bool followsAppearance() const override { return true; }
    bool wantsPlate() const override { return false; }
    bool escapeDismisses() const override { return false; }
    bool marksMissingGlyphs() const override { return true; }
    bool capturesKeyboard() const override { return fieldActive; }

    bool keepsKey (const KeyChord& chord) const override
    {
        static constexpr ImGuiKey kept[] { ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Tab, ImGuiKey_Escape };
        return ! chord.command() && ! chord.alt
            && std::find (std::begin (kept), std::end (kept), chord.key) != std::end (kept);
    }

    std::optional<std::uint64_t> liveStamp() override
    {
        return StampHash {}.add (focused).add (hovered).add (armed).add (fieldActive).add (answered).value;
    }

    // A button by its label, "##field" for the text input's field, or "at:<x>,<y>" for
    // fractions of the body.
    bool controlPointForScenario (const std::string& control, ImVec2& point, float) const override
    {
        if (drawnScale <= 0.0f)
            return false;
        if (control.rfind ("at:", 0) == 0)
        {
            char* end = nullptr;
            const float x = std::strtof (control.c_str() + 3, &end);
            if (end == nullptr || *end != ',')
                return false;
            const float y = std::strtof (end + 1, nullptr);
            point = ImVec2 (drawnOrigin.x + static_cast<float> (laid.width) * x * drawnScale,
                            drawnOrigin.y + static_cast<float> (laid.height) * y * drawnScale);
            return true;
        }
        const al::Rect* target = nullptr;
        if (control == kFieldControl && content.spec.kind == al::Kind::text)
            target = &laid.field;
        for (std::size_t i = 0; target == nullptr && i < content.spec.buttons.size(); ++i)
            if (content.spec.buttons[i].label == control)
                target = &laid.buttons[i];
        if (target == nullptr)
            return false;
        point = ImVec2 (drawnOrigin.x + (static_cast<float> (target->x) + static_cast<float> (target->width) * 0.5f) * drawnScale,
                        drawnOrigin.y + (static_cast<float> (target->y) + static_cast<float> (target->height) * 0.5f) * drawnScale);
        return true;
    }

    void draw (dw::Context& ctx, ImVec2 origin, ImVec2 body) override
    {
        drawnOrigin = origin;
        drawnScale = ctx.scale;
        const int width = static_cast<int> (std::floor (body.x / ctx.scale));
        const int height = static_cast<int> (std::floor (body.y / ctx.scale));
        if (width != laid.width || height != laid.height)
            laid = al::layout (content.spec, measure, width, height);

        takePointer (origin, ctx.scale);
        paint (ctx, origin, body);
        if (content.spec.kind == al::Kind::text)
            drawField (ctx, origin);
        takeKeys();
    }

private:
    void press (int button)
    {
        if (answered || button < 0 || button >= static_cast<int> (content.spec.buttons.size()))
            return;
        answered = true;
        if (content.pressed)
            content.pressed (button, al::acceptsText (content.spec, button) ? std::string (field.data()) : std::string {});
    }

    void takeKeys()
    {
        if (answered)
            return;
        if (ImGui::IsKeyPressed (ImGuiKey_Escape, false))
        {
            press (al::cancelButton (content.spec));
            return;
        }
        if (fieldActive)
            return;
        if (content.spec.kind != al::Kind::text && ImGui::IsKeyPressed (ImGuiKey_Tab))
            focused = al::stepFocus (content.spec, focused, ImGui::GetIO().KeyShift ? -1 : 1);
        if (ImGui::IsKeyPressed (ImGuiKey_Enter, false) || ImGui::IsKeyPressed (ImGuiKey_KeypadEnter, false))
            press (focused >= 0 ? focused : al::defaultButton (content.spec));
    }

    void takePointer (ImVec2 origin, float scale)
    {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        hovered = ImGui::IsMousePosValid (&mouse)
                      ? al::buttonAt (laid, static_cast<int> (std::floor ((mouse.x - origin.x) / scale)),
                                      static_cast<int> (std::floor ((mouse.y - origin.y) / scale)))
                      : -1;
        if (answered)
            return;
        if (ImGui::IsMouseClicked (ImGuiMouseButton_Left))
            armed = hovered;
        if (ImGui::IsMouseReleased (ImGuiMouseButton_Left))
        {
            const int released = armed;
            armed = -1;
            if (released >= 0 && released == hovered)
                press (released);
        }
    }

    ImVec2 at (ImVec2 origin, float scale, int x, int y) const
    {
        return ImVec2 (origin.x + static_cast<float> (x) * scale, origin.y + static_cast<float> (y) * scale);
    }

    void paint (const dw::Context& ctx, ImVec2 origin, ImVec2 body) const
    {
        const auto& theme = *ctx.theme;
        const bool light = isLightTheme (theme);
        auto& dl = *ctx.dl;
        const float scale = ctx.scale;
        dl.AddRectFilled (origin, ImVec2 (origin.x + body.x, origin.y + body.y), light ? theme.panelFill : rgba (kFill));

        ImFont* const face = nameFace (*ctx.fonts);
        const float titleSize = ctx.s (al::kTitleSize);
        const auto title = panelText (content.spec.title, face, titleSize,
                                      static_cast<float> (laid.title.width) * scale, "...");
        const auto titleAt = at (origin, scale, laid.title.x, laid.title.y);
        dl.AddText (face, titleSize, ImVec2 (std::round (titleAt.x), std::round (titleAt.y)), light ? theme.textBright : rgba (kTitle), title.c_str());

        const float bodySize = ctx.s (al::kBodySize);
        const auto clipMin = at (origin, scale, laid.body.x, laid.body.y);
        const auto clipMax = at (origin, scale, laid.body.x + laid.body.width, laid.body.y + laid.body.height);
        dl.PushClipRect (clipMin, clipMax, true);
        for (std::size_t i = 0; i < laid.lines.size(); ++i)
        {
            const int top = laid.body.y + static_cast<int> (i) * al::kLineHeight;
            if (top >= laid.body.y + laid.body.height)
                break;
            const auto line = panelText (laid.lines[i]);
            const auto lineAt = at (origin, scale, laid.body.x, top);
            dl.AddText (face, bodySize, ImVec2 (std::round (lineAt.x), std::round (lineAt.y)), light ? theme.textValue : rgba (kBody), line.c_str());
        }
        dl.PopClipRect();

        const float labelSize = ctx.s (al::kButtonTextSize);
        for (std::size_t i = 0; i < content.spec.buttons.size(); ++i)
        {
            const auto& button = content.spec.buttons[i];
            const auto& r = laid.buttons[i];
            const int index = static_cast<int> (i);
            const bool down = index == armed && index == hovered;
            const auto tl = at (origin, scale, r.x, r.y);
            const auto br = at (origin, scale, r.x + r.width, r.y + r.height);
            const bool hover = index == hovered;
            const ImU32 fill = down ? rgba (kButtonDown)
                             : button.destructive ? rgba (hover ? kDestructiveHover : kDestructive)
                             : light ? (hover ? theme.fieldFill : theme.buttonOff)
                                     : rgba (hover ? kButtonHover : kButton);
            dl.AddRectFilled (tl, br, fill, ctx.s (4.0f));
            if (index == focused)
                dl.AddRect (tl, br, light ? consolePalette (true).focusRing : rgba (kFocus), ctx.s (4.0f), 0, ctx.s (2.0f));
            else
                dl.AddRect (ImVec2 (tl.x + 0.5f, tl.y + 0.5f), ImVec2 (br.x - 0.5f, br.y - 0.5f),
                            light ? theme.pillBorder : rgba (kButtonEdge), ctx.s (4.0f), 0, ctx.s (1.0f));
            const auto label = panelText (button.label, face, labelSize, br.x - tl.x - ctx.s (8.0f), "...");
            const float labelWidth = face != nullptr
                ? face->CalcTextSizeA (labelSize, FLT_MAX, 0.0f, label.c_str()).x : 0.0f;
            dl.AddText (face, labelSize,
                        ImVec2 (std::round ((tl.x + br.x - labelWidth) * 0.5f), std::round ((tl.y + br.y - labelSize) * 0.5f)),
                        light && ! down && ! button.destructive ? theme.textBright : rgba (down ? kTitle : kBody), label.c_str());
        }
    }

    void drawField (const dw::Context& ctx, ImVec2 origin)
    {
        const float scale = ctx.scale;
        const auto& theme = *ctx.theme;
        const bool light = isLightTheme (theme);
        const auto tl = at (origin, scale, laid.field.x, laid.field.y);
        const auto br = at (origin, scale, laid.field.x + laid.field.width, laid.field.y + laid.field.height);
        ctx.dl->AddRectFilled (tl, br, light ? theme.fieldFill : rgba (kFieldFill), ctx.s (3.0f));
        ctx.dl->AddRect (ImVec2 (tl.x + 0.5f, tl.y + 0.5f), ImVec2 (br.x - 0.5f, br.y - 0.5f),
                         light ? (fieldActive ? consolePalette (true).focusRing : theme.pillBorder)
                               : rgba (fieldActive ? kFocus : kFieldEdge), ctx.s (3.0f), 0, ctx.s (1.0f));

        ImFont* const face = ctx.fonts->textEntry != nullptr ? ctx.fonts->textEntry : ImGui::GetFont();
        ImGui::PushFont (face);
        const float inset = ctx.s (6.0f);
        ImGui::PushStyleVar (ImGuiStyleVar_FramePadding,
                             ImVec2 (inset, std::max (0.0f, (br.y - tl.y - ImGui::GetFontSize()) * 0.5f)));
        ImGui::PushStyleColor (ImGuiCol_FrameBg, ImVec4 (0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor (ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4 (light ? theme.fieldText : rgba (kFieldText)));
        ImGui::SetCursorScreenPos (tl);
        ImGui::PushItemWidth (br.x - tl.x);
        // The cursor would blink only while frames keep coming; a still one lets the
        // window rest between keys.
        ImGui::GetIO().ConfigInputTextCursorBlink = false;

        // The field takes the keyboard back after a press elsewhere on the alert, as
        // the one place typing can go.
        if (! answered && (focusField || (! fieldActive && ! ImGui::IsMouseDown (ImGuiMouseButton_Left))))
            ImGui::SetKeyboardFocusHere();
        focusField = false;
        const bool entered = ImGui::InputText ("##alert-field", field.data(), field.size(),
                                               ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        fieldActive = ImGui::IsItemActive();

        ImGui::PopItemWidth();
        ImGui::PopStyleColor (2);
        ImGui::PopStyleVar();
        ImGui::PopFont();

        if (entered)
            press (al::defaultButton (content.spec));
    }

    AlertContent content;
    al::Layout preferred;
    al::Layout laid;
    std::vector<char> field;
    int focused = -1;
    int hovered = -1;
    int armed = -1;
    bool focusField = false;
    bool fieldActive = false;
    bool answered = false;
    ImVec2 drawnOrigin { 0.0f, 0.0f };
    float drawnScale = 0.0f;
};
} // namespace

std::unique_ptr<DuskPanelView> makeAlertView (AlertContent content)
{
    return std::make_unique<AlertViewImpl> (std::move (content));
}

alerts::Layout alertLayout (const alerts::Spec& spec)
{
    return alerts::layout (spec, measure);
}
} // namespace duskstudio::imgui
