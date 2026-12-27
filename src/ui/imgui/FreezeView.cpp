#include "FreezeView.h"
#include "DuskTheme.h"
#include "PanelControls.h"
#include "PanelText.h"
#include "../a11y/AccessibilityBridge.h"

#include <DearImGui/imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <iterator>
#include <string>
#include <utility>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;
namespace fz = freeze;

constexpr unsigned int kFill = 0x1a1a20ff;
constexpr unsigned int kTitle = 0xe8e8e8ff;
constexpr unsigned int kStatus = 0xc0c0c8ff;
constexpr unsigned int kBarTrack = 0x101012ff;
constexpr unsigned int kBarEdge = 0x404048ff;
constexpr unsigned int kBarFill = 0x5fa8ffff;
constexpr unsigned int kBarText = 0xe0e0e4ff;
constexpr unsigned int kFocus = 0x6a5aa0ff;
constexpr float kTitleSize = 15.0f;
constexpr float kStatusSize = 12.0f;
constexpr float kStatusRow = 20.0f;
constexpr float kBarTextSize = 11.0f;
constexpr const char* kButtonId = "##freeze-button";

ImU32 rgba (unsigned int hex)
{
    return IM_COL32 ((hex >> 24) & 0xff, (hex >> 16) & 0xff, (hex >> 8) & 0xff, hex & 0xff);
}

std::string percentText (float progress)
{
    return std::to_string (static_cast<int> (std::lround (std::clamp (progress, 0.0f, 1.0f) * 100.0f))) + "%";
}

class FreezeViewImpl final : public DuskPanelView
{
public:
    FreezeViewImpl (std::weak_ptr<const fz::Controller> c, std::function<void()> p)
        : controller (std::move (c)), pressed (std::move (p))
    {
    }

    ImVec2 preferredSize() const override
    {
        return ImVec2 (static_cast<float> (laid.width), static_cast<float> (laid.height));
    }

    bool followsAppearance() const override { return true; }
    bool wantsPlate() const override { return false; }
    bool marksMissingGlyphs() const override { return true; }
    GlyphTally nameGlyphsForScenario() const override { return glyphs; }
    bool escapeDismisses() const override { return false; }
    // Space presses the button the focus ring is on rather than starting the transport.
    bool claimsShortcut (ShellShortcut shortcut) const override
    {
        return shortcut == ShellShortcut::playStop && ringOnButton;
    }

    bool keepsKey (const KeyChord& chord) const override
    {
        static constexpr ImGuiKey kept[] { ImGuiKey_Tab, ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Space };
        return ! chord.command() && ! chord.alt
            && std::find (std::begin (kept), std::end (kept), chord.key) != std::end (kept);
    }

    std::optional<std::uint64_t> liveStamp() override
    {
        StampHash stamp;
        stamp.add (ringOnButton);
        if (const auto shown = controller.lock())
            stamp.add (static_cast<int> (shown->phase())).add (std::lround (shown->progress() * 1000.0f))
                 .add (shown->title()).add (shown->status());
        return stamp.value;
    }

    // A part by its name in freeze::controlNamed, or "focus" for the button while the
    // focus ring is on it.
    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override
    {
        const auto shown = controller.lock();
        if (drawnScale <= 0.0f || shown == nullptr)
            return false;
        std::optional<fz::Rect> target;
        if (control == "focus")
        {
            if (ringOnButton)
                target = laid.button;
        }
        else
        {
            target = fz::controlNamed (*shown, control);
        }
        if (! target.has_value())
            return false;
        min = at (target->x, target->y);
        max = at (target->x + target->width, target->y + target->height);
        return true;
    }

    bool controlPointForScenario (const std::string& control, ImVec2& point, float position) const override
    {
        ImVec2 min, max;
        if (! controlRectForScenario (control, min, max))
            return false;
        point = ImVec2 (min.x + (max.x - min.x) * std::clamp (position, 0.0f, 1.0f), (min.y + max.y) * 0.5f);
        return true;
    }

    void draw (dw::Context& ctx, ImVec2 origin, ImVec2 body) override
    {
        drawnOrigin = origin;
        drawnScale = ctx.scale;
        const auto& theme = *ctx.theme;
        const bool light = isLightTheme (theme);
        auto& dl = *ctx.dl;
        dl.AddRectFilled (origin, ImVec2 (origin.x + body.x, origin.y + body.y), light ? theme.panelFill : rgba (kFill));
        const auto shown = controller.lock();
        if (shown == nullptr)
        {
            ringOnButton = false;
            return;
        }

        auto fonts = *ctx.fonts;
        fonts.band = fonts.label = fonts.textEntry != nullptr ? fonts.textEntry : ImGui::GetFont();
        auto form = ctx;
        form.fonts = &fonts;
        ImFont* const face = nameFace (fonts);
        glyphs = {};
        const bool failed = shown->phase() == fz::Phase::failed;
        laid = fz::layout (failed);

        text (ctx, face, shown->title(), laid.title, kTitleSize, light ? theme.textBright : rgba (kTitle));
        const auto statusColour = light ? theme.textValue : rgba (kStatus);
        if (failed)
            reason (ctx, face, shown->status(), statusColour);
        else
        {
            text (ctx, face, shown->status(), laid.status, kStatusSize, statusColour);
            bar (ctx, face, shown->progress());
        }

        const ScopedFormStyle style (form);
        ImGui::PushStyleColor (ImGuiCol_NavCursor, ImGui::ColorConvertU32ToFloat4 (light ? consolePalette (true).focusRing : rgba (kFocus)));
        ImGui::BeginDisabled (! shown->buttonEnabled());
        const bool clicked = button (form, shown->buttonLabel());
        ImGui::EndDisabled();
        ImGui::PopStyleColor();
        ringOnButton = GImGui->NavCursorVisible && GImGui->NavId == ImGui::GetID (kButtonId);

        if ((clicked || ImGui::IsKeyPressed (ImGuiKey_Escape, false)) && shown->buttonEnabled() && pressed)
            pressed();
    }

private:
    ImVec2 at (int x, int y) const
    {
        return ImVec2 (drawnOrigin.x + static_cast<float> (x) * drawnScale,
                       drawnOrigin.y + static_cast<float> (y) * drawnScale);
    }

    void text (const dw::Context& ctx, ImFont* font, const std::string& shown, const fz::Rect& r, float size,
               ImU32 colour)
    {
        if (shown.empty() || font == nullptr)
            return;
        const float px = ctx.s (size);
        const auto cut = panelText (shown, font, px, static_cast<float> (r.width) * drawnScale, "...");
        const auto tl = at (r.x, r.y);
        const float y = tl.y + (static_cast<float> (r.height) * drawnScale - px) * 0.5f;
        ctx.dl->AddText (font, px, ImVec2 (std::round (tl.x), std::round (y)), colour, cut.c_str());
        glyphs.add (font, cut);
    }

    void reason (const dw::Context& ctx, ImFont* font, const std::string& shown, ImU32 colour)
    {
        if (font == nullptr)
            return;
        const auto& r = laid.status;
        const float px = ctx.s (kStatusSize);
        auto tl = at (r.x, r.y);
        tl.y += (kStatusRow * drawnScale - px) * 0.5f;
        glyphs.add (font, drawPanelTextWrapped (*ctx.dl, font, px, tl, at (r.x + r.width, r.y + r.height), colour, shown));
    }

    void bar (const dw::Context& ctx, ImFont* font, float progress) const
    {
        const auto& r = laid.bar;
        const auto tl = at (r.x, r.y);
        const auto br = at (r.x + r.width, r.y + r.height);
        const float rounding = ctx.s (3.0f);
        const auto& theme = *ctx.theme;
        const bool light = isLightTheme (theme);
        auto& dl = *ctx.dl;
        dl.AddRectFilled (tl, br, light ? theme.fieldFill : rgba (kBarTrack), rounding);
        const float filled = (br.x - tl.x) * std::clamp (progress, 0.0f, 1.0f);
        if (filled > 0.0f)
            dl.AddRectFilled (tl, ImVec2 (tl.x + filled, br.y), rgba (kBarFill), rounding);
        dl.AddRect (ImVec2 (tl.x + 0.5f, tl.y + 0.5f), ImVec2 (br.x - 0.5f, br.y - 0.5f), light ? theme.panelBorder : rgba (kBarEdge), rounding,
                    0, ctx.s (1.0f));
        if (font == nullptr)
            return;
        const auto label = percentText (progress);
        const float px = ctx.s (kBarTextSize);
        const float width = font->CalcTextSizeA (px, FLT_MAX, 0.0f, label.c_str()).x;
        dl.AddText (font, px, ImVec2 (std::round ((tl.x + br.x - width) * 0.5f), std::round ((tl.y + br.y - px) * 0.5f)),
                    light ? theme.textBright : rgba (kBarText), label.c_str());
    }

    // The form button only answers the pointer, so a navigation stop laid under it
    // gives Tab a place to land and Return or Space a press.
    bool button (dw::Context& form, const char* label)
    {
        const auto& r = laid.button;
        const ImRect bounds (at (r.x, r.y), at (r.x + r.width, r.y + r.height));
        const ImGuiID stop = ImGui::GetID (kButtonId);
        ImGui::ItemAdd (bounds, stop);
        const bool keyed = ImGui::IsItemFocused() && GImGui->NavCursorVisible
            && (ImGui::IsKeyPressed (ImGuiKey_Enter, false) || ImGui::IsKeyPressed (ImGuiKey_KeypadEnter, false)
                || ImGui::IsKeyPressed (ImGuiKey_Space, false));
        const bool clicked = formButton (form, "##freeze-button-face", bounds.Min, bounds.Max, label);
        ImGui::RenderNavCursor (bounds, stop);
        return clicked || keyed;
    }

    std::weak_ptr<const fz::Controller> controller;
    std::function<void()> pressed;
    fz::Layout laid = fz::layout();
    ImVec2 drawnOrigin { 0.0f, 0.0f };
    float drawnScale = 0.0f;
    bool ringOnButton = false;
    GlyphTally glyphs;
};

a11y::Bounds boundsOf (const fz::Rect& r)
{
    return { static_cast<double> (r.x), static_cast<double> (r.y), static_cast<double> (r.width),
             static_cast<double> (r.height) };
}
} // namespace

std::unique_ptr<DuskPanelView> makeFreezeView (std::weak_ptr<const fz::Controller> controller,
                                               std::function<void()> pressed)
{
    return std::make_unique<FreezeViewImpl> (std::move (controller), std::move (pressed));
}

std::vector<a11y::Node> freezeNodes (const fz::Controller& c)
{
    const bool failed = c.phase() == fz::Phase::failed;
    const auto laid = fz::layout (failed);
    std::vector<a11y::Node> nodes;
    const auto text = [&nodes] (const char* id, const char* label, const std::string& value, const fz::Rect& r)
    {
        a11y::Node node;
        node.id = id;
        node.role = a11y::Role::text;
        node.label = label;
        node.valueText = value;
        node.bounds = boundsOf (r);
        nodes.push_back (std::move (node));
    };
    text ("freeze.title", "Freeze", c.title(), laid.title);
    text ("freeze.status", "Status", c.status(), laid.status);

    if (! failed)
    {
        a11y::Node progress;
        progress.id = "freeze.progress";
        progress.role = a11y::Role::meter;
        progress.label = "Progress";
        progress.value = std::clamp (static_cast<double> (c.progress()), 0.0, 1.0);
        progress.maximum = 1.0;
        progress.valueText = percentText (c.progress());
        progress.bounds = boundsOf (laid.bar);
        nodes.push_back (std::move (progress));
    }

    a11y::Node button;
    button.id = "freeze.button";
    button.role = a11y::Role::button;
    button.label = c.buttonLabel();
    button.enabled = c.buttonEnabled();
    button.actions = static_cast<unsigned> (a11y::Action::press);
    button.bounds = boundsOf (laid.button);
    nodes.push_back (std::move (button));
    return nodes;
}

void attachFreezeAccessibility (a11y::AccessibilityBridge& bridge, std::weak_ptr<const fz::Controller> controller,
                                std::function<void()> pressed)
{
    bridge.setRefresh ([controller, &bridge]
    {
        if (const auto shown = controller.lock())
            bridge.setTree (freezeNodes (*shown), 1);
    });
    bridge.setActionHandler ([controller, onPressed = std::move (pressed)] (const std::string& id, std::uint64_t,
                                                                            a11y::Action action, double,
                                                                            const std::string&)
    {
        const auto shown = controller.lock();
        if (shown == nullptr || id != "freeze.button")
            return a11y::ActionResult::unknownNode;
        if (action != a11y::Action::press)
            return a11y::ActionResult::unsupported;
        if (shown->buttonEnabled() && onPressed)
            onPressed();
        return a11y::ActionResult::done;
    });
}
} // namespace duskstudio::imgui
