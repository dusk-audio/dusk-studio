#include "RenderProgressView.h"
#include "DuskTheme.h"

#include "PanelText.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;
using Button = RenderProgressView::Button;
using Rect = RenderProgressView::Rect;

constexpr std::uint32_t kFill = 0xff202024;
constexpr std::uint32_t kEdge = 0xff3a3a44;
constexpr std::uint32_t kTitle = 0xffe8e8e8;
constexpr std::uint32_t kStatus = 0xffd3d3d3;
constexpr std::uint32_t kWarning = 0xffe0b050;
constexpr std::uint32_t kBarFill = 0xff101012;
constexpr std::uint32_t kBarDone = 0xff5fa8ff;
constexpr std::uint32_t kBarText = 0xffe8e8e8;
constexpr std::uint32_t kButtonFill = 0xff202024;
constexpr std::uint32_t kButtonEdge = 0xff8e989b;
constexpr std::uint32_t kButtonText = 0xffd0d0d0;
constexpr double kTooltipDelay = 0.6;
constexpr float kStatusSize = 13.0f;
constexpr float kStatusRow = 20.0f;
constexpr float kBarGap = 12.0f;
constexpr float kBarRow = 24.0f;
constexpr const char* kCopyTip = "Copy the full path to the clipboard.";

int progressPercent (float progress)
{
    return static_cast<int> (std::clamp (progress, 0.0f, 1.0f) * 100.0f);
}

ImU32 rgba (std::uint32_t c, float alpha = 1.0f)
{
    const auto a = static_cast<int> (std::lround (static_cast<float> (c >> 24) * std::clamp (alpha, 0.0f, 1.0f)));
    return IM_COL32 ((c >> 16) & 255, (c >> 8) & 255, c & 255, a);
}

std::uint32_t lighter (std::uint32_t c, float amount)
{
    auto result = c & 0xff000000;
    for (const unsigned shift : { 0u, 8u, 16u })
    {
        const float channel = static_cast<float> ((c >> shift) & 255);
        result |= static_cast<std::uint32_t> (std::lround (channel + (255.0f - channel) * amount)) << shift;
    }
    return result;
}

ImFont* face (ImFont* preferred)
{
    return preferred != nullptr ? preferred : ImGui::GetFont();
}

Rect removeFromTop (Rect& area, float amount)
{
    const Rect taken { area.x, area.y, area.w, std::min (amount, area.h) };
    area.y += taken.h;
    area.h -= taken.h;
    return taken;
}

Rect removeFromBottom (Rect& area, float amount)
{
    const float taken = std::min (amount, area.h);
    area.h -= taken;
    return { area.x, area.y + area.h, area.w, taken };
}

Rect removeFromRight (Rect& area, float amount)
{
    const float taken = std::min (amount, area.w);
    area.w -= taken;
    return { area.x + area.w, area.y, taken, area.h };
}

bool contains (const Rect& r, float x, float y) noexcept
{
    return r.w > 0.0f && r.h > 0.0f && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

std::string nodeId (Button button)
{
    switch (button)
    {
        case Button::cancel:   return "render.cancel";
        case Button::close:    return "render.close";
        case Button::copyPath: return "render.copy-path";
    }
    return {};
}
} // namespace

RenderProgressView::Layout RenderProgressView::layout (float width, float height, bool warning, bool failed)
{
    Layout result;
    Rect area { 16.0f, 16.0f, std::max (0.0f, width - 32.0f), std::max (0.0f, height - 32.0f) };
    result.title = removeFromTop (area, 24.0f);
    removeFromTop (area, 4.0f);
    result.status = removeFromTop (area, failed ? kStatusRow + kBarGap + kBarRow : kStatusRow);
    if (warning)
    {
        removeFromTop (area, 2.0f);
        result.warning = removeFromTop (area, 18.0f);
    }
    if (! failed)
    {
        removeFromTop (area, kBarGap);
        result.bar = removeFromTop (area, kBarRow);
    }
    auto row = removeFromBottom (area, 30.0f);
    result.buttons[static_cast<int> (Button::cancel)] = removeFromRight (row, 90.0f);
    result.buttons[static_cast<int> (Button::close)] = result.buttons[static_cast<int> (Button::cancel)];
    removeFromRight (row, 8.0f);
    result.buttons[static_cast<int> (Button::copyPath)] = removeFromRight (row, 100.0f);
    return result;
}

const char* RenderProgressView::buttonLabel (Button button) noexcept
{
    switch (button)
    {
        case Button::cancel:   return "Cancel";
        case Button::close:    return "Close";
        case Button::copyPath: return "Copy path";
    }
    return "";
}

RenderProgressView::RenderProgressView (RenderProgressServices s)
    : services (std::move (s)), laid (layout (static_cast<float> (kWidth), static_cast<float> (kHeight), false))
{
}

RenderProgressState RenderProgressView::readState() const
{
    return services.state ? services.state() : RenderProgressState {};
}

bool RenderProgressView::shown (Button button) const
{
    switch (button)
    {
        case Button::cancel:   return ! state.finished;
        case Button::close:    return state.finished;
        case Button::copyPath: return state.finished && state.canCopyPath;
    }
    return false;
}

bool RenderProgressView::enabled (Button button) const
{
    return shown (button) && ! (button == Button::cancel && state.cancelling);
}

void RenderProgressView::press (Button button)
{
    const auto& action = button == Button::cancel  ? services.cancel
                       : button == Button::close   ? services.close
                                                   : services.copyPath;
    if (action) action();
}

std::optional<std::string> RenderProgressView::tooltipAt (float x, float y) const
{
    if (contains (laid.status, x, y) && ! state.statusTip.empty())
        return state.statusTip;
    if (shown (Button::copyPath) && contains (laid.buttons[static_cast<int> (Button::copyPath)], x, y))
        return std::string (kCopyTip);
    return std::nullopt;
}

ImVec2 RenderProgressView::toWindow (float x, float y) const
{
    return { origin.x + x * scale, origin.y + y * scale };
}

std::optional<std::uint64_t> RenderProgressView::liveStamp()
{
    state = readState();
    StampHash hash;
    hash.add (size.x).add (size.y).add (scale).add (hovered).add (armed).add (shownTooltip).add (hoverTip)
        .add (state.title).add (state.status).add (state.warning).add (state.finished).add (state.failed).add (state.cancelling)
        .add (state.canCopyPath)
        .add (static_cast<int> (std::lround (std::clamp (state.progress, 0.0f, 1.0f) * laid.bar.w * scale)))
        .add (progressPercent (state.progress));
    // A tooltip waits for a frame after its delay.
    if (! hoverTip.empty() && shownTooltip.empty())
        return std::nullopt;
    return hash.value;
}

void RenderProgressView::draw (dw::Context& ctx, ImVec2 at, ImVec2 bounds)
{
    origin = at;
    size = bounds;
    scale = std::max (0.01f, ctx.scale);
    state = readState();
    glyphs = {};
    laid = layout (size.x / scale, size.y / scale, ! state.warning.empty(), state.failed);

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool valid = ImGui::IsMousePosValid (&mouse);
    const float x = (mouse.x - origin.x) / scale, y = (mouse.y - origin.y) / scale;
    int over = -1;
    for (int i = 0; valid && i < kNumButtons && over < 0; ++i)
        if (enabled (static_cast<Button> (i)) && contains (laid.buttons[i], x, y))
            over = i;
    hovered = over;
    if (ImGui::IsMouseClicked (ImGuiMouseButton_Left))
        armed = over;
    if (ImGui::IsMouseReleased (ImGuiMouseButton_Left))
    {
        const int released = std::exchange (armed, -1);
        if (released >= 0 && released == over)
            press (static_cast<Button> (released));
    }

    const auto tip = valid ? tooltipAt (x, y).value_or (std::string()) : std::string();
    if (tip != hoverTip)
    {
        hoverTip = tip;
        hoverSince = ImGui::GetTime();
    }
    shownTooltip = ! hoverTip.empty() && ! ImGui::IsMouseDown (ImGuiMouseButton_Left)
                       && ImGui::GetTime() - hoverSince >= kTooltipDelay
                   ? hoverTip : std::string();
    auto* const statusFont = face (nameFace (*ctx.fonts));
    if (! shownTooltip.empty() && ImGui::BeginTooltip())
    {
        ImGui::PushFont (contains (laid.status, x, y) ? statusFont : ImGui::GetFont());
        const float wrap = ImGui::GetFontSize() * 26.0f;
        const auto text = panelTextWrapped (shownTooltip, ImGui::GetFont(), ImGui::GetFontSize(), wrap);
        ImGui::PushTextWrapPos (wrap);
        ImGui::TextUnformatted (text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
        ImGui::EndTooltip();
    }

    const auto& theme = *ctx.theme;
    const bool light = isLightTheme (theme);
    auto* dl = ctx.dl;
    const ImVec2 end (at.x + bounds.x, at.y + bounds.y);
    dl->AddRectFilled (at, end, light ? theme.panelFill : rgba (kFill));
    dl->AddRect ({ at.x + 0.5f, at.y + 0.5f }, { end.x - 0.5f, end.y - 0.5f }, light ? theme.panelBorder : rgba (kEdge), 0.0f, 0, ctx.s (1.0f));

    const auto line = [&] (const Rect& r, const std::string& text, ImU32 colour, ImFont* font, float textSize)
    {
        if (text.empty() || r.w <= 0.0f) return;
        const float pixels = ctx.s (textSize);
        const auto shownText = panelText (text, font, pixels, r.w * scale, "...");
        const auto tl = toWindow (r.x, r.y);
        dl->AddText (font, pixels, { std::round (tl.x), std::round (tl.y + (r.h * scale - pixels) * 0.5f) },
                     colour, shownText.c_str());
        glyphs.add (font, shownText);
    };
    line (laid.title, state.title, light ? theme.textBright : rgba (kTitle), face (ctx.fonts->valueLarge), 14.0f);
    const auto statusColour = light ? theme.textValue : rgba (kStatus);
    if (state.failed)
    {
        const float pixels = ctx.s (kStatusSize);
        auto tl = toWindow (laid.status.x, laid.status.y);
        tl.y += (kStatusRow * scale - pixels) * 0.5f;
        glyphs.add (statusFont, drawPanelTextWrapped (*dl, statusFont, pixels, tl,
                                                      toWindow (laid.status.x + laid.status.w, laid.status.y + laid.status.h),
                                                      statusColour, state.status));
    }
    else
        line (laid.status, state.status, statusColour, statusFont, kStatusSize);
    line (laid.warning, state.warning, light ? consolePalette (true).compGold : rgba (kWarning), face (ctx.fonts->title), 13.0f);

    if (! state.failed)
    {
        const auto barTl = toWindow (laid.bar.x, laid.bar.y);
        const auto barBr = toWindow (laid.bar.x + laid.bar.w, laid.bar.y + laid.bar.h);
        const float fraction = std::clamp (state.progress, 0.0f, 1.0f);
        dl->AddRectFilled (barTl, barBr, light ? theme.fieldFill : rgba (kBarFill), ctx.s (3.0f));
        if (fraction > 0.0f)
            dl->AddRectFilled (barTl, { barTl.x + (barBr.x - barTl.x) * fraction, barBr.y }, rgba (kBarDone), ctx.s (3.0f));
        char percent[8];
        std::snprintf (percent, sizeof percent, "%d%%", progressPercent (state.progress));
        dw::text (ctx, face (ctx.fonts->title), ctx.s (13.0f), { barTl.x, (barTl.y + barBr.y - ctx.s (13.0f)) * 0.5f },
                  barBr.x - barTl.x, light ? theme.textBright : rgba (kBarText), percent);
    }

    for (int i = 0; i < kNumButtons; ++i)
    {
        const auto button = static_cast<Button> (i);
        if (! shown (button)) continue;
        const bool on = enabled (button);
        const float alpha = on ? 1.0f : 0.5f;
        const auto& r = laid.buttons[i];
        const auto tl = toWindow (r.x, r.y);
        const auto br = toWindow (r.x + r.w, r.y + r.h);
        const auto base = light ? theme.buttonOff : rgba (kButtonFill);
        const auto fill = armed == i && hovered == i ? lighter (base, 0.20f)
                        : hovered == i               ? lighter (base, 0.05f)
                                                     : base;
        dl->AddRectFilled (tl, br, dw::withAlpha (fill, alpha), ctx.s (4.0f));
        dl->AddRect ({ tl.x + 0.5f, tl.y + 0.5f }, { br.x - 0.5f, br.y - 0.5f }, dw::withAlpha (light ? theme.pillBorder : rgba (kButtonEdge), alpha),
                     ctx.s (4.0f), 0, ctx.s (1.0f));
        dw::text (ctx, face (ctx.fonts->title), ctx.s (13.0f), { tl.x, (tl.y + br.y - ctx.s (13.0f)) * 0.5f },
                  br.x - tl.x, dw::withAlpha (light ? theme.textBright : rgba (kButtonText), alpha), buttonLabel (button));
    }
}

std::optional<Rect> RenderProgressView::rectFor (const std::string& control) const
{
    if (control == "status") return laid.status;
    for (int i = 0; i < kNumButtons; ++i)
    {
        const auto button = static_cast<Button> (i);
        if (control == buttonLabel (button))
            return shown (button) ? std::optional<Rect> (laid.buttons[i]) : std::nullopt;
    }
    return std::nullopt;
}

bool RenderProgressView::controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const
{
    const auto r = rectFor (control);
    if (! r || size.x <= 0.0f) return false;
    min = toWindow (r->x, r->y);
    max = toWindow (r->x + r->w, r->y + r->h);
    return true;
}

bool RenderProgressView::controlPointForScenario (const std::string& control, ImVec2& point, float) const
{
    ImVec2 min, max;
    if (! controlRectForScenario (control, min, max)) return false;
    point = { (min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f };
    return true;
}

std::vector<a11y::Node> RenderProgressView::accessibleNodes() const
{
    std::vector<a11y::Node> nodes;
    const auto bounds = [] (const Rect& r)
    {
        return a11y::Bounds { static_cast<double> (r.x), static_cast<double> (r.y), static_cast<double> (r.w),
                              static_cast<double> (r.h) };
    };
    const auto text = [&] (const char* id, const Rect& r, const std::string& value, const std::string& help)
    {
        if (value.empty()) return;
        a11y::Node node;
        node.id = std::string ("render.") + id;
        node.role = a11y::Role::text;
        node.valueText = value;
        node.help = help;
        node.bounds = bounds (r);
        nodes.push_back (std::move (node));
    };
    text ("title", laid.title, state.title, {});
    text ("status", laid.status, state.status, state.statusTip);
    text ("warning", laid.warning, state.warning, {});

    if (! state.failed)
    {
        a11y::Node bar;
        bar.id = "render.progress";
        bar.role = a11y::Role::meter;
        bar.label = "Progress";
        bar.value = static_cast<double> (std::clamp (state.progress, 0.0f, 1.0f));
        bar.maximum = 1.0;
        char percent[8];
        std::snprintf (percent, sizeof percent, "%d%%", progressPercent (state.progress));
        bar.valueText = percent;
        bar.bounds = bounds (laid.bar);
        nodes.push_back (std::move (bar));
    }

    for (int i = 0; i < kNumButtons; ++i)
    {
        const auto button = static_cast<Button> (i);
        if (! shown (button)) continue;
        a11y::Node node;
        node.id = nodeId (button);
        node.role = a11y::Role::button;
        node.label = buttonLabel (button);
        node.help = button == Button::copyPath ? kCopyTip : "";
        node.enabled = enabled (button);
        node.bounds = bounds (laid.buttons[i]);
        node.actions = a11y::Action::press | a11y::Action::focus;
        nodes.push_back (std::move (node));
    }
    return nodes;
}

a11y::ActionResult RenderProgressView::accessibleAction (const std::string& id, a11y::Action action)
{
    for (int i = 0; i < kNumButtons; ++i)
    {
        const auto button = static_cast<Button> (i);
        if (id != nodeId (button)) continue;
        if (! shown (button)) return a11y::ActionResult::unknownNode;
        if (action == a11y::Action::focus) return a11y::ActionResult::done;
        if (action != a11y::Action::press) return a11y::ActionResult::unsupported;
        if (! enabled (button)) return a11y::ActionResult::disabled;
        press (button);
        return a11y::ActionResult::done;
    }
    return a11y::ActionResult::unknownNode;
}
} // namespace duskstudio::imgui
