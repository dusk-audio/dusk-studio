#include "ChannelStripView.h"

#include "ConsoleMenus.h"
#include "ConsoleParameters.h"
#include "ValueText.h"
#include "../imgui/DuskTheme.h"
#include "../imgui/PanelControls.h"
#include "../imgui/PanelText.h"
#include "../../foundation/Decibels.h"
#include "../../session/MidiBindings.h"

#include <algorithm>
#include <charconv>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace duskstudio::console
{
namespace
{
namespace dw = DuskWidgets;
constexpr auto kRelaxed = std::memory_order_relaxed;

ImU32 fromArgb (std::uint32_t c, float alpha = 1.0f)
{
    const auto a = static_cast<int> (std::lround (static_cast<float> (c >> 24) * std::clamp (alpha, 0.0f, 1.0f)));
    return IM_COL32 ((c >> 16) & 255, (c >> 8) & 255, c & 255, a);
}

// A fader group's colour: eight hues round the wheel.
std::uint32_t groupColour (int group)
{
    const float h = static_cast<float> ((group - 1) % 8) / 8.0f * 6.0f;
    const float s = 0.65f, v = 0.95f;
    const int sector = static_cast<int> (h) % 6;
    const float f = h - std::floor (h);
    const float p = v * (1.0f - s), q = v * (1.0f - s * f), t = v * (1.0f - s * (1.0f - f));
    float r = v, g = t, b = p;
    switch (sector)
    {
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        case 5: r = v; g = p; b = q; break;
        default: break;
    }
    const auto byte = [] (float x) { return static_cast<std::uint32_t> (std::lround (std::clamp (x, 0.0f, 1.0f) * 255.0f)); };
    return 0xff000000u | (byte (r) << 16) | (byte (g) << 8) | byte (b);
}

// The lowest-numbered track of the group, whose chip is filled.
int groupMaster (const Session& session, int group)
{
    for (int t = 0; t < SessionLayout::kNumTracks; ++t)
        if (session.track (t).strip.faderGroupId.load (kRelaxed) == group) return t;
    return -1;
}

const dw::Range& faderRange()
{
    static const auto range = dw::Range::withMidPoint (-100.0f, 12.0f, -12.0f);
    return range;
}

bool parseFader (const char* text, float& value, void*)
{
    const auto typed = text != nullptr ? valuetext::typedFader (text) : std::nullopt;
    if (! typed || ! std::isfinite (*typed)) return false;
    value = static_cast<float> (*typed);
    return true;
}

bool rightReleasedOverItem()
{
    return ImGui::IsItemHovered() && ImGui::IsMouseReleased (ImGuiMouseButton_Right);
}

bool inside (const ImVec2& p, const Rect& r)
{
    return p.x >= static_cast<float> (r.x) && p.y >= static_cast<float> (r.y)
        && p.x < static_cast<float> (r.right()) && p.y < static_cast<float> (r.bottom());
}

const char* const kAutoLabels[] = { "OFF", "READ", "WRITE", "TOUCH" };

constexpr float kKnobValueSize = 15.0f;

// The pan block holds the dial over a 14 px value line.
constexpr int kPanValueBoxH = 14;

Rect panDome (const Rect& block)
{
    return block.withTrimmedBottom (kPanValueBoxH);
}

Rect panValue (const Rect& block)
{
    return { block.x, block.bottom() - kPanValueBoxH, block.w, std::min (kPanValueBoxH, block.h) };
}
} // namespace

void thinFaderScale (dw::FaderStyle& style, FaderScaleTicks& ticks, int faderHeight, float scale)
{
    int count = 0;
    const auto* printed = dw::decibelFaderTicks (count);
    if (count != static_cast<int> (ticks.size())) return;
    for (std::size_t i = 0; i < ticks.size(); ++i)
        if (std::abs (printed[i].value - kFaderScaleDb[i]) > 0.01f) return;
    const auto kept = faderScaleLabels (faderHeight, scale);
    for (std::size_t i = 0; i < ticks.size(); ++i)
        ticks[i] = { printed[i].value, kept[i] ? printed[i].label : nullptr };
    style.ticks = ticks.data();
    style.tickCount = count;
}

OutputFaderScale takeFaderScale (dw::FaderStyle& style)
{
    OutputFaderScale scale { style.ticks, style.tickCount };
    if (scale.ticks == nullptr) scale.ticks = dw::decibelFaderTicks (scale.count);
    style.ticks = scale.ticks;
    style.tickCount = 0;
    return scale;
}

void drawOutputFaderScale (const dw::Context& ctx, ImVec2 tl, ImVec2 br, const dw::Range& range,
                           const dw::FaderStyle& style, const OutputFaderScale& scale, float capValue)
{
    const auto* ticks = scale.ticks;
    const int count = scale.count;
    const float trackTop = tl.y + ctx.s (style.trackInset);
    const float trackBottom = br.y - ctx.s (style.trackInset);
    const float trackHeight = std::max (1.0f, trackBottom - trackTop);
    const float centreX = (tl.x + br.x) * 0.5f;
    const float halfTrack = std::min (ctx.s (4.0f), (br.x - tl.x) * 0.18f) * 0.5f;
    const float labelRight = centreX - halfTrack - ctx.s (30.0f);
    const float labelRoom = ctx.s (40.0f);
    // The cap and the shadow under it, which the ticks pass beneath.
    const float cap = trackBottom - trackHeight * range.toNorm (capValue);
    const float capTop = cap - ctx.s (style.capHeight) * 0.5f;
    const float capBottom = cap + ctx.s (style.capHeight) * 0.5f + ctx.s (4.0f);
    for (int i = 0; i < count; ++i)
    {
        const float y = trackBottom - trackHeight * range.toNorm (ticks[i].value);
        const bool zero = std::abs (ticks[i].value) < 0.01f;
        const float over = ctx.s (zero ? 6.0f : 3.0f);
        if (y < capTop || y > capBottom)
        {
            const auto ink = imgui::lightAppearance() ? ctx.theme->tickLabel : IM_COL32 (255, 255, 255, 255);
            ctx.dl->AddLine ({ centreX - halfTrack - over, y }, { centreX + halfTrack + over, y },
                             dw::withAlpha (ink, (zero ? 144.0f : 64.0f) / 255.0f), ctx.s (zero ? 1.2f : 0.7f));
        }
        if (ticks[i].label == nullptr) continue;
        // The lowest tick is the infinity mark, set larger to match the numbers' height.
        const bool infinity = i == count - 1;
        const float size = ctx.s (infinity ? 16.0f : 10.5f);
        dw::text (ctx, ctx.fonts->band, size, { labelRight - labelRoom, y - size * (infinity ? 0.75f : 0.55f) }, labelRoom,
                  zero ? ctx.theme->textBright : ctx.theme->tickLabel, ticks[i].label, dw::Align::right);
    }
}

void drawPeakReadout (const dw::Context& ctx, ImVec2 tl, ImVec2 br, float fontSize, float peakDb, const char* text)
{
    auto* font = ctx.fonts->valueBold;
    if (font == nullptr || text == nullptr) return;
    const bool light = imgui::lightAppearance();
    const auto hot = light ? IM_COL32 (0x79, 0x13, 0x21, 0xff) : IM_COL32 (0xff, 0x50, 0x50, 0xff);
    const auto warning = light ? IM_COL32 (0x59, 0x38, 0x09, 0xff) : IM_COL32 (0xe0, 0xc0, 0x50, 0xff);
    const auto normal = light ? ctx.theme->textValue : IM_COL32 (0xd0, 0xd0, 0xd0, 0xff);
    const auto colour = peakDb >= -3.0f ? hot : peakDb >= -12.0f ? warning : normal;
    float size = ctx.s (fontSize);
    const float room = br.x - tl.x;
    const float natural = font->CalcTextSizeA (size, FLT_MAX, 0.0f, text).x;
    if (natural > room && natural > 0.0f) size *= std::max (0.4f, room / natural);
    dw::text (ctx, font, size, { tl.x, (tl.y + br.y - size) * 0.5f - ctx.s (1.0f) }, room, colour, text);
}

void drawKnobValue (const dw::Context& ctx, ImVec2 tl, ImVec2 br, ImU32 colour, const char* text)
{
    auto* font = ctx.fonts->valueLarge;
    if (font == nullptr || text == nullptr) return;
    float size = ctx.s (kKnobValueSize);
    const float border = ctx.s (5.0f);
    const float room = std::max (1.0f, br.x - tl.x - border * 2.0f);
    const float natural = font->CalcTextSizeA (size, FLT_MAX, 0.0f, text).x;
    if (natural > room && natural > 0.0f) size *= std::max (0.7f, room / natural);
    // The face sits low in its line. A lift of 1.5 screen pixels, unscaled, sets it
    // centred under the dial at both 100% and 150% once the line snaps to whole pixels.
    static constexpr float kLift = 1.5f;
    dw::text (ctx, font, size, { tl.x + border, (tl.y + br.y - size) * 0.5f - kLift }, room, colour, text);
}

ImU32 lockedInk (ImU32 colour, bool locked) noexcept
{
    return locked ? dw::withAlpha (colour, 0.5f) : colour;
}

void lockedLook (dw::ButtonStyle& style) noexcept
{
    style.offFill = lockedInk (style.offFill, true);
    style.onFill = lockedInk (style.onFill, true);
    style.offText = lockedInk (style.offText, true);
    style.onText = lockedInk (style.onText, true);
}

ImU32 buttonFill (ImU32 colour) noexcept
{
    const float r = static_cast<float> ((colour >> IM_COL32_R_SHIFT) & 0xff);
    const float g = static_cast<float> ((colour >> IM_COL32_G_SHIFT) & 0xff);
    const float b = static_cast<float> ((colour >> IM_COL32_B_SHIFT) & 0xff);
    const float top = std::max ({ r, g, b });
    const auto soften = [top] (float c) { return static_cast<int> (std::lround (top - 0.9f * (top - c))); };
    return IM_COL32 (soften (r), soften (g), soften (b), (colour >> IM_COL32_A_SHIFT) & 0xff);
}

void insetOutline (const dw::Context& ctx, ImVec2 tl, ImVec2 br, float inset, ImU32 colour, float rounding,
                   float thickness)
{
    // The draw list already centres a stroke half a pixel inside the corners it is given.
    const float d = ctx.s (inset) - 0.5f;
    ctx.dl->AddRect ({ tl.x + d, tl.y + d }, { br.x - d, br.y - d }, colour, ctx.s (rounding), 0, ctx.s (thickness));
}

void buttonOutline (const dw::Context& ctx, ImVec2 tl, ImVec2 br, float rounding)
{
    const float inset = ctx.s (0.5f);
    ctx.dl->AddRect ({ tl.x + inset, tl.y + inset }, { br.x - inset, br.y - inset }, kButtonEdge,
                     ctx.s (rounding), 0, ctx.s (1.0f));
}

dw::ButtonResult outlinedButton (dw::Context& ctx, const char* id, ImVec2 tl, ImVec2 br, const char* label, bool on,
                                 dw::ButtonStyle style, bool compact)
{
    style.rounding = compact ? kCompactButtonRounding : kButtonRounding;
    style.border = false;
    const ImU32 onFill = style.onFill != 0 ? style.onFill : ctx.theme->textBright;
    // Green means "in" on every lamp and switch, so it stays the lamp's own green.
    style.onFill = onFill == ctx.theme->lampOn ? onFill : buttonFill (onFill);
    const auto result = dw::textButton (ctx, id, tl, br, "", on, style);
    insetOutline (ctx, tl, br, 0.5f, kButtonEdge, style.rounding, 1.0f);

    auto* font = style.font != nullptr ? style.font : ctx.fonts->pill;
    const ImU32 ink = on ? (style.onText != 0 ? style.onText : ctx.theme->textOn)
                         : (style.offText != 0 ? style.offText : ctx.theme->textDim);
    const float size = ctx.s (style.fontSize);
    const float w = br.x - tl.x, h = br.y - tl.y;
    // Side margins of 60% of the legend size, or less on a short button's rounded ends.
    const float margin = std::min (size * 0.6f, ctx.s (2.0f) + std::min (w, h) * 0.25f);
    fittedLegend (ctx, font, size, (tl.x + br.x) * 0.5f, tl.y, br.y, w - margin * 2.0f, ink, label);
    return result;
}

dw::PillResult headerPill (dw::Context& ctx, const char* id, ImVec2 tl, ImVec2 br, const char* label, bool on,
                           const dw::PillStyle& style, float labelLeft, float labelCentre)
{
    auto hitStyle = style;
    if (style.framed)
    {
        hitStyle.framed = false;
        ctx.dl->AddRectFilled (tl, br, dw::withAlpha (ctx.theme->pillFill, 0.92f), ctx.s (kCompactButtonRounding));
        ctx.dl->AddRect (tl, br, ctx.theme->pillBorder, ctx.s (kCompactButtonRounding), 0, ctx.s (0.9f));
        const float dividerX = tl.x + (br.x - tl.x) * 0.2f;
        ctx.dl->AddLine ({ dividerX, tl.y + ctx.s (2.0f) }, { dividerX, br.y - ctx.s (2.0f) },
                         dw::withAlpha (ctx.theme->pillDivider, 0.55f), ctx.s (1.0f));
    }
    const auto result = dw::modulePill (ctx, id, tl, br, "", on, 0, hitStyle);
    auto* font = style.font != nullptr ? style.font : ctx.fonts->pill;
    const ImU32 ink = on ? (style.onText != 0 ? style.onText : ctx.theme->textBright)
                         : (style.offText != 0 ? style.offText
                                               : (style.framed ? ctx.theme->textBypassed : ctx.theme->pillTextBare));
    headerLegend (ctx, font, ctx.s (10.5f), labelLeft, labelCentre, tl.y, br.y, br.x - ctx.s (3.0f) - labelLeft, ink,
                  label);
    return result;
}

namespace
{
// The legend's anchor sits `align` of its width in from its left: 0 sets it from the
// anchor, 0.5 centres it there. A narrowed legend narrows toward the anchor.
void anchoredLegend (const dw::Context& ctx, ImFont* font, float size, float anchor, float align, float top,
                     float bottom, float room, ImU32 ink, const char* label)
{
    if (font == nullptr || label == nullptr || *label == 0 || room < 1.0f) return;
    static constexpr float kNarrowest = 0.7f;
    std::string shown = label;
    float natural = font->CalcTextSizeA (size, FLT_MAX, 0.0f, label).x;
    if (natural * kNarrowest > room)
    {
        shown = imgui::panelText (label, font, size, room / kNarrowest, "\xe2\x80\xa6");
        natural = font->CalcTextSizeA (size, FLT_MAX, 0.0f, shown.c_str()).x;
    }
    const float squash = natural > room ? std::max (kNarrowest, room / natural) : 1.0f;
    const int first = ctx.dl->VtxBuffer.Size;
    dw::text (ctx, font, size, { anchor - natural * align, top + (bottom - top - size) * 0.5f }, natural, ink,
              shown.c_str());
    if (squash < 1.0f)
        for (int i = first; i < ctx.dl->VtxBuffer.Size; ++i)
            ctx.dl->VtxBuffer[i].pos.x = anchor + (ctx.dl->VtxBuffer[i].pos.x - anchor) * squash;
}
} // namespace

void fittedLegend (const dw::Context& ctx, ImFont* font, float size, float centreX, float top, float bottom, float room,
                   ImU32 ink, const char* label)
{
    anchoredLegend (ctx, font, size, centreX, 0.5f, top, bottom, room, ink, label);
}

void headerLegend (const dw::Context& ctx, ImFont* font, float size, float left, float centre, float top, float bottom,
                   float room, ImU32 ink, const char* label)
{
    if (font == nullptr || label == nullptr || room < 1.0f) return;
    const float width = std::min (room, font->CalcTextSizeA (size, FLT_MAX, 0.0f, label).x);
    const float start = std::clamp (centre - width * 0.5f, left, left + room - width);
    anchoredLegend (ctx, font, size, start, 0.0f, top, bottom, left + room - start, ink, label);
}

bool typeSegment (dw::Context& ctx, const char* id, ImVec2 tl, ImVec2 br, const char* label, bool picked)
{
    const bool hovered = dw::hitArea (ctx, id, tl, br);
    const bool held = hovered && ImGui::IsItemActive();
    const bool clicked = ImGui::IsItemClicked (ImGuiMouseButton_Left);
    const auto& palette = imgui::consolePalette();
    if (hovered)
        ctx.dl->AddRectFilled (tl, br, dw::withAlpha (palette.moduleInk, held ? 0.14f : 0.08f), ctx.s (3.0f));

    auto* font = ctx.fonts->pillBold;
    if (font == nullptr) return clicked;
    const bool stacked = br.x - tl.x < ctx.s (17.0f);
    float size = ctx.s (stacked ? 8.5f : 10.0f);
    const auto extent = font->CalcTextSizeA (size, FLT_MAX, 0.0f, label);
    const float lampSpan = stacked ? 0.0f : ctx.s (9.0f);
    const float width = std::min (br.x - tl.x - ctx.s (2.0f), extent.x + lampSpan + ctx.s (3.0f));
    const float left = (tl.x + br.x - width) * 0.5f;
    const float middle = (tl.y + br.y) * 0.5f;
    const ImVec2 lamp = stacked ? ImVec2 { (tl.x + br.x) * 0.5f, tl.y + ctx.s (3.5f) }
                                : ImVec2 { left + ctx.s (4.5f), middle };
    if (picked)
    {
        const ImU32 green = imgui::lightAppearance() ? palette.eqAccent : ctx.theme->lampOn;
        ctx.dl->AddCircleFilled (lamp, ctx.s (2.5f), green, 12);
        const float y = br.y - ctx.s (1.5f);
        ctx.dl->AddLine ({ left, y }, { left + width, y }, green, ctx.s (1.0f));
    }
    else
        ctx.dl->AddCircle (lamp, ctx.s (2.5f), palette.moduleDimInk, 12, ctx.s (0.8f));
    const ImU32 ink = picked ? palette.moduleInk : palette.moduleDimInk;
    if (stacked)
    {
        // Shrunk to the cell rather than cut.
        const float top = tl.y + ctx.s (6.0f), cell = br.x - tl.x;
        if (extent.x > cell && extent.x > 0.0f) size *= cell / extent.x;
        size = std::min (size, br.y - top);
        dw::text (ctx, font, size, { tl.x, (top + br.y - size) * 0.5f }, cell, ink, label);
    }
    else
    {
        dw::text (ctx, font, size, { left + lampSpan, middle - size * 0.5f }, width - lampSpan, ink, label,
                  dw::Align::left);
    }
    return clicked;
}

void ChannelControlBounds::beginFrame() noexcept
{
    for (auto& track : tracks)
        track.used = 0;
}

void ChannelControlBounds::record (int track, std::string_view control, Rect rect)
{
    auto& strip = tracks[static_cast<std::size_t> (track)];
    if (strip.used == strip.entries.size())
        strip.entries.emplace_back();
    auto& entry = strip.entries[strip.used];
    entry.control.assign (control);
    entry.rect = rect;
    ++strip.used;
}

std::optional<Rect> ChannelControlBounds::find (std::string_view id) const noexcept
{
    if (id.rfind ("track.", 0) != 0) return std::nullopt;
    id.remove_prefix (6);
    const auto* end = id.data() + id.size();
    std::size_t track = 0;
    const auto index = std::from_chars (id.data(), end, track);
    if (index.ec != std::errc {} || index.ptr == end || *index.ptr != '.' || track >= tracks.size())
        return std::nullopt;
    if (id.front() == '0' && index.ptr != id.data() + 1) return std::nullopt;

    const auto control = id.substr (static_cast<std::size_t> (index.ptr - id.data()) + 1);
    const auto& strip = tracks[track];
    // A section can note the same control again at its final rectangle.
    for (auto i = strip.used; i > 0; --i)
        if (strip.entries[i - 1].control == control)
            return strip.entries[i - 1].rect;
    return std::nullopt;
}

void ChannelControlBounds::appendTo (ControlBounds& bounds) const
{
    for (std::size_t track = 0; track < tracks.size(); ++track)
    {
        const auto& strip = tracks[track];
        if (strip.used == 0) continue;
        const auto prefix = "track." + std::to_string (track) + ".";
        for (std::size_t i = 0; i < strip.used; ++i)
            bounds[prefix + strip.entries[i].control] = strip.entries[i].rect;
    }
}

ImVec2 ConsoleFrame::pointer() const
{
    const auto at = ImGui::GetIO().MousePos;
    return { (at.x - origin.x) / scale, (at.y - origin.y) / scale };
}

namespace
{
Rect consoleRect (const ConsoleFrame& frame, ImVec2 lo, ImVec2 hi)
{
    return { static_cast<int> (std::lround ((lo.x - frame.origin.x) / frame.scale)),
             static_cast<int> (std::lround ((lo.y - frame.origin.y) / frame.scale)),
             static_cast<int> (std::lround ((hi.x - lo.x) / frame.scale)),
             static_cast<int> (std::lround ((hi.y - lo.y) / frame.scale)) };
}
}

int drawStripDropdown (ConsoleFrame& frame, Strip owner, int index, const char* control, ImVec2 tl, ImVec2 br,
                       bool pressed, int selected, std::initializer_list<const char*> choices)
{
    if (! frame.interactive) return -1;
    ImGui::PushID (control);
    if (pressed) ImGui::OpenPopup ("##choices");
    int picked = -1;
    if (ImGui::IsPopupOpen ("##choices"))
    {
        const imgui::ScopedFormStyle style (frame.ctx);
        // The panel has zero horizontal padding, which would clip the menu labels.
        ImGui::PushStyleVar (ImGuiStyleVar_WindowPadding, { frame.ctx.s (6.0f), ImGui::GetStyle().WindowPadding.y });
        const auto& theme = ImGui::GetStyle();
        const float listHeight = ImGui::GetTextLineHeightWithSpacing() * static_cast<float> (choices.size())
                               + 2.0f * theme.WindowPadding.y;
        float widest = 0.0f;
        for (const auto* choice : choices)
            widest = std::max (widest, ImGui::CalcTextSize (choice).x);
        const auto* viewport = ImGui::GetMainViewport();
        const float width = std::min (viewport->WorkSize.x,
                                      std::max (br.x - tl.x, std::ceil (widest + 2.0f * theme.WindowPadding.x)));
        const float x = std::clamp (tl.x, viewport->WorkPos.x, viewport->WorkPos.x + viewport->WorkSize.x - width);
        const bool above = br.y + listHeight > viewport->WorkPos.y + viewport->WorkSize.y && tl.y > listHeight;
        ImGui::SetNextWindowPos ({ x, above ? tl.y : br.y }, ImGuiCond_Always, { 0.0f, above ? 1.0f : 0.0f });
        ImGui::SetNextWindowSizeConstraints ({ width, 0.0f }, { width, FLT_MAX });
        if (ImGui::BeginPopup ("##choices"))
        {
            std::string prefix = owner == Strip::master ? "master" :
                (owner == Strip::bus ? "bus." : "track.") + std::to_string (index);
            prefix += ".";
            prefix += control;
            prefix += ".";
            int i = 0;
            for (const auto* choice : choices)
            {
                if (ImGui::Selectable (choice, i == selected)) picked = i;
                if (i == selected) ImGui::SetItemDefaultFocus();
                frame.bounds[prefix + choice] = consoleRect (frame, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                ++i;
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar();
    }
    ImGui::PopID();
    return picked;
}

ImVec2 StripContext::topLeft (const Rect& r) const noexcept
{
    return frame.toWindow (static_cast<float> (area.x + r.x), static_cast<float> (area.y + r.y));
}

ImVec2 StripContext::bottomRight (const Rect& r) const noexcept
{
    return frame.toWindow (static_cast<float> (area.x + r.right()), static_cast<float> (area.y + r.bottom()));
}

void StripContext::note (std::string_view control, const Rect& r) const
{
    if (r.isEmpty()) return;
    if (frame.channelBounds != nullptr)
        frame.channelBounds->record (track, control, inConsole (r));
    else
    {
        auto id = "track." + std::to_string (track) + ".";
        id.append (control);
        frame.bounds[std::move (id)] = inConsole (r);
    }
}

void StripContext::showMenu (dusk::MenuModel menu) const
{
    if (! frame.showMenu || menu.empty()) return;
    menuShown = true;
    const auto at = frame.pointer();
    frame.showMenu (std::move (menu), at.x, at.y);
}

ChannelStripView::ChannelStripView (int t) : track (t) {}

void ChannelStripView::setSection (StripSlot slot, std::unique_ptr<StripSection> section)
{
    sections[(size_t) slot] = std::move (section);
}

StripSection* ChannelStripView::section (StripSlot slot) const noexcept
{
    return sections[(size_t) slot].get();
}

ChannelLayout ChannelStripView::layoutFor (const Session& session, const ConsoleModel& model, const Rect& area) const
{
    const auto& shown = model.channel (track);
    ChannelLayoutInput input;
    input.width = area.w;
    input.height = area.h;
    input.grouped = session.track (track).strip.faderGroupId.load (kRelaxed) != 0;
    input.mixing = model.mixing;
    input.compact = model.compact();
    // The timeline's own compact mode is the one the user asked for.
    input.timelineShown = model.userCompact;
    input.compMode = shown.compFace == CompressorFace::fet ? 1 : shown.compFace == CompressorFace::vca ? 2 : 0;
    input.stereo = shown.meterStereo;
    input.gateEngaged = session.track (track).strip.gateEnabled.load (std::memory_order_acquire);
    for (const auto& section : sections)
        if (section != nullptr) section->layoutInput (input);
    return layoutChannel (input);
}

void ChannelStripView::startRename (const Session& session)
{
    const auto& name = session.track (track).name;
    const auto length = std::min (name.size(), nameBuffer.size() - 1);
    std::memcpy (nameBuffer.data(), name.data(), length);
    nameBuffer[length] = '\0';
    renaming = true;
    renameFocus = true;
}

bool ChannelStripView::capturesKeyboard() const noexcept
{
    if (renaming) return true;
    for (const auto& section : sections)
        if (section != nullptr && section->capturesKeyboard()) return true;
    return false;
}

void ChannelStripView::sessionReplaced()
{
    renaming = false;
    faderHeld = panHeld = false;
    for (const auto& section : sections)
        if (section != nullptr) section->sessionReplaced();
}

void ChannelStripView::letGo (ConsoleController& controller)
{
    renaming = false;
    if (std::exchange (faderHeld, false))
        controller.submit (Command::setControlOf (Strip::channel, track, AutomationParam::FaderDb, Gesture::end));
    if (std::exchange (panHeld, false))
        controller.submit (Command::setControlOf (Strip::channel, track, AutomationParam::Pan, Gesture::end));
    for (const auto& section : sections)
        if (section != nullptr) section->letGo (controller, track);
}

void ChannelStripView::sendControl (StripContext& strip, AutomationParam control, Gesture gesture, float amount) const
{
    strip.frame.controller.submit (Command::setControlOf (Strip::channel, track, control, gesture, amount));
}

void ChannelStripView::sendParameter (StripContext& strip, Parameter::Kind kind, int sub, float amount) const
{
    strip.frame.controller.submit (Command::setParameterOf ({ kind, track, sub }, amount));
}

namespace
{
float gateInputDb (const ChannelStripParams& gate)
{
    return std::min (StripGate::kMaxThresholdDb,
                     dusk::audio::gainToDecibels (gate.meterGateInputPeak.load (kRelaxed), StripGate::kMinThresholdDb));
}

enum class GateLayout { compact, full, editor };

constexpr float kGateEditorScale = 2.25f;
constexpr float kGateHeadingSize = 10.5f;
constexpr float kGateThresholdSize = 8.5f;
constexpr float kGateTimeSize = 8.0f;

template <typename NoteControl>
bool drawGate (dw::Context& ctx, ImVec2 origin, Rect plate, const Session& session, ConsoleController& controller,
               int track, bool live, GateLayout layout, bool& thresholdResetHeld, const NoteControl& note)
{
    if (plate.isEmpty()) return false;
    const bool compact = layout == GateLayout::compact;
    const bool editor = layout == GateLayout::editor;
    const auto& palette = imgui::consolePalette();
    const auto& gate = session.track (track).strip;
    const bool engaged = gate.gateEnabled.load (std::memory_order_acquire);
    const auto point = [&ctx, origin] (int x, int y)
    { return ImVec2 { origin.x + ctx.s (static_cast<float> (x)), origin.y + ctx.s (static_cast<float> (y)) }; };
    const auto topLeft = [&point] (const Rect& r) { return point (r.x, r.y); };
    const auto bottomRight = [&point] (const Rect& r) { return point (r.right(), r.bottom()); };
    const float centre = point (plate.x + plate.w / 2, 0).x;
    const bool folded = compact && ! engaged;
    insetOutline (ctx, topLeft (plate), bottomRight (plate), 1.0f, palette.moduleRim, kCompactButtonRounding, 0.8f);

    auto header = plate.removeFromTop (folded ? kCompactGateHeight : 14).reduced (4, 0);
    dw::PillStyle headerStyle;
    headerStyle.framed = false;
    const auto pill = dw::modulePill (ctx, "##gate", topLeft (header), bottomRight (header), "", engaged, 0, headerStyle);
    if (live && pill.toggled)
        controller.submit (Command::setParameterOf ({ Parameter::Kind::gateEnabled, track }, engaged ? 0.0f : 1.0f));
    const bool openEditor = live && pill.labelClicked;
    note ("gate.in", header.removeFromLeft (static_cast<int> (std::lround (header.w * 0.2))));
    note ("gate.editor", header);

    const auto valueArea = folded ? Rect {} : header.removeFromRight (32);
    const auto top = topLeft (header);
    const auto bottom = bottomRight (header);
    headerLegend (ctx, editor ? ctx.fonts->labelBold : ctx.fonts->pillBold, ctx.s (kGateHeadingSize),
                  top.x, centre, top.y, bottom.y,
                  bottom.x - top.x, palette.moduleInk, "GATE");
    if (folded) return openEditor;
    using Kind = Parameter::Kind;
    const Parameter thresholdParam { Kind::gateThresholdDb, track };
    float threshold = readParameter (session, thresholdParam);
    const auto fader = plate.removeFromTop (12).reduced (4, 0);
    const auto tl = topLeft (fader);
    const auto br = bottomRight (fader);
    const float mid = (tl.y + br.y) * 0.5f;
    const float inset = ctx.s (2.0f);
    const float trackY = ctx.s (3.0f);
    const float meter = (gateInputDb (gate) - StripGate::kMinThresholdDb)
                        / (StripGate::kMaxThresholdDb - StripGate::kMinThresholdDb);
    const float meterEnd = tl.x + inset + meter * std::max (0.0f, br.x - tl.x - inset * 2.0f);
    ctx.dl->AddRectFilled ({ tl.x, mid - trackY }, { br.x, mid + trackY }, ctx.theme->trackFill, trackY);
    if (meter > 0.0f)
        ctx.dl->AddRectFilled ({ tl.x + inset, mid - ctx.s (2.0f) }, { meterEnd, mid + ctx.s (2.0f) },
                               engaged ? ctx.theme->lampOn : IM_COL32 (0x8a, 0x8a, 0x92, 0xff), ctx.s (2.0f));
    if (live && ! thresholdResetHeld)
    {
        ImGui::SetCursorScreenPos (tl);
        ImGui::SetNextItemWidth (br.x - tl.x);
        ImGui::PushFont (ctx.fonts->pillBold);
        ImGui::PushStyleVar (ImGuiStyleVar_FramePadding, ImVec2 (0.0f, std::max (0.0f, (br.y - tl.y - ImGui::GetFontSize()) * 0.5f)));
        ImGui::PushStyleVar (ImGuiStyleVar_GrabMinSize, ctx.s (6.0f));
        ImGui::PushStyleVar (ImGuiStyleVar_GrabRounding, ctx.s (1.0f));
        ImGui::PushStyleColor (ImGuiCol_FrameBg, 0u);
        ImGui::PushStyleColor (ImGuiCol_FrameBgHovered, 0u);
        ImGui::PushStyleColor (ImGuiCol_FrameBgActive, 0u);
        ImGui::PushStyleColor (ImGuiCol_Border, 0u);
        ImGui::PushStyleColor (ImGuiCol_Text, 0u);
        ImGui::PushStyleColor (ImGuiCol_SliderGrab, ctx.theme->capTop);
        ImGui::PushStyleColor (ImGuiCol_SliderGrabActive, dw::brighter (ctx.theme->capTop, 0.2f));
        const bool changed = ImGui::SliderFloat ("##gate.threshold", &threshold, StripGate::kMinThresholdDb,
                                                 StripGate::kMaxThresholdDb, "%.1f", ImGuiSliderFlags_NoInput);
        ImGui::PopStyleColor (7);
        ImGui::PopStyleVar (3);
        ImGui::PopFont();
        if (ImGui::IsItemActive() && ImGui::IsMouseDoubleClicked (ImGuiMouseButton_Left))
        {
            // A held slider follows the pointer, so it sits out the rest of the press
            // and Dear ImGui lets go of it.
            thresholdResetHeld = true;
            threshold = StripGate::kDefaultThresholdDb;
            controller.submit (Command::setParameterOf (thresholdParam, threshold));
        }
        else if (changed)
        {
            controller.submit (Command::setParameterOf (thresholdParam, threshold));
        }
    }
    else
    {
        const float thumb = dw::Range (StripGate::kMinThresholdDb, StripGate::kMaxThresholdDb).toNorm (threshold);
        const float x = tl.x + ctx.s (5.0f) + thumb * (br.x - tl.x - ctx.s (10.0f));
        ctx.dl->AddRectFilled ({ x - ctx.s (3.0f), tl.y + inset }, { x + ctx.s (3.0f), br.y - inset },
                               ctx.theme->capTop, ctx.s (1.0f));
    }
    if (! ImGui::IsMouseDown (ImGuiMouseButton_Left)) thresholdResetHeld = false;
    note ("gate.threshold", fader);

    char thresholdText[16];
    std::snprintf (thresholdText, sizeof (thresholdText), "%ld dB", std::lround (threshold));
    const auto valueTl = topLeft (valueArea);
    const auto valueBr = bottomRight (valueArea);
    anchoredLegend (ctx, editor ? ctx.fonts->valueBold : ctx.fonts->pillBold, ctx.s (kGateThresholdSize),
                    valueBr.x, 1.0f, valueTl.y, valueBr.y,
                    valueBr.x - valueTl.x, palette.moduleInk, thresholdText);

    if (compact) return openEditor;

    auto knobs = plate.reduced (4, 0);
    const auto drawTime = [&] (Rect cell, Kind kind, const char* id, const char* caption,
                               const dw::Range& range, float defaultValue, const char* format)
    {
        const auto knob = cell.removeFromLeft (19);
        const auto k = topLeft (knob);
        const Parameter parameter { kind, track };
        const float value = readParameter (session, parameter);
        dw::KnobStyle style;
        style.fill = palette.moduleKnob;
        const auto result = dw::knob (ctx, id, { k.x + ctx.s (9.5f), k.y + ctx.s (10.0f) }, ctx.s (8.5f),
                                       value, range, defaultValue, style);
        if (live && result.changed)
            controller.submit (Command::setParameterOf (parameter, result.value));
        note (std::string_view (id).substr (2), knob);

        const auto text = topLeft (cell);
        const auto end = bottomRight (cell);
        const float split = text.y + ctx.s (10.0f);
        char readout[16];
        std::snprintf (readout, sizeof (readout), format, static_cast<double> (value));
        auto* font = editor ? ctx.fonts->captionBold : ctx.fonts->pillBold;
        anchoredLegend (ctx, font, ctx.s (kGateTimeSize), text.x, 0.0f, text.y, split,
                        end.x - text.x, palette.moduleInk, caption);
        anchoredLegend (ctx, font, ctx.s (kGateTimeSize), text.x, 0.0f, split, end.y - ctx.s (1.0f),
                        end.x - text.x, palette.moduleDimInk, readout);
    };
    static const auto attackRange = dw::Range::withMidPoint (StripGate::kMinAttackMs, StripGate::kMaxAttackMs, 3.0f);
    static const auto releaseRange = dw::Range::withMidPoint (StripGate::kMinReleaseMs, StripGate::kMaxReleaseMs,
                                                              StripGate::kDefaultReleaseMs);
    drawTime (knobs.removeFromLeft (knobs.w / 2), Kind::gateAttackMs, "##gate.attack", "ATK",
              attackRange, StripGate::kDefaultAttackMs, "%.1f ms");
    drawTime (knobs, Kind::gateReleaseMs, "##gate.release", "REL",
              releaseRange, StripGate::kDefaultReleaseMs, "%.0f ms");
    return openEditor;
}

class GateEditorView final : public imgui::DuskPanelView
{
public:
    GateEditorView (const Session& sessionToUse, ConsoleController& controllerToUse, int trackToUse)
        : session (sessionToUse), controller (controllerToUse), track (trackToUse) {}

    ImVec2 preferredSize() const override { return { 416.0f, 156.0f }; }
    float dimAlpha() const override { return 0.82f; }
    bool followsAppearance() const override { return true; }
    bool drawsBoldCaptions() const override { return true; }
    bool marksMissingGlyphs() const override { return true; }

    dw::FontSizes panelFontSizes() const override
    {
        dw::FontSizes sizes;
        sizes.labelBold = kGateHeadingSize * kGateEditorScale;
        sizes.valueBold = kGateThresholdSize * kGateEditorScale;
        sizes.captionBold = kGateTimeSize * kGateEditorScale;
        return sizes;
    }

    std::optional<std::uint64_t> liveStamp() override
    {
        const auto& channel = session.track (track);
        const auto& gate = channel.strip;
        return imgui::StampHash {}.add (channel.name).add (gate.gateEnabled.load (kRelaxed))
            .add (gate.gateThresholdDb.load (kRelaxed)).add (gate.gateAttackMs.load (kRelaxed))
            .add (gate.gateReleaseMs.load (kRelaxed)).add (gateInputDb (gate)).value;
    }

    void draw (dw::Context& ctx, ImVec2 origin, ImVec2 size) override
    {
        const float inset = ctx.s (12.0f);
        const float bodyTop = ctx.s (36.0f);
        const float width = size.x - inset * 2.0f;
        const float height = size.y - bodyTop - inset;
        if (width <= 0.0f || height <= 0.0f)
        {
            controls.clear();
            return;
        }
        const auto& palette = imgui::consolePalette();
        fittedLegend (ctx, ctx.fonts->titleBold, ctx.s (14.0f), origin.x + size.x * 0.5f, origin.y + inset,
                      origin.y + bodyTop, width, palette.moduleInk, session.track (track).name.c_str());
        auto face = ctx;
        face.scale = std::min (ctx.s (kGateEditorScale), height / kGateSectionHeight);
        faceOrigin = { origin.x + inset, origin.y + bodyTop };
        faceScale = face.scale;
        const Rect plate { 0, 0, static_cast<int> (width / faceScale), kGateSectionHeight };
        drawGate (face, faceOrigin, plate, session, controller, track, true, GateLayout::editor, thresholdResetHeld,
                  [this] (std::string_view id, const Rect& bounds)
                  {
                      if (id != "gate.editor") controls[std::string (id.substr (5))] = bounds;
                  });
    }

    bool controlRectForScenario (const std::string& id, ImVec2& tl, ImVec2& br) const override
    {
        const auto it = controls.find (id);
        if (it == controls.end()) return false;
        const auto& bounds = it->second;
        tl = { faceOrigin.x + static_cast<float> (bounds.x) * faceScale,
               faceOrigin.y + static_cast<float> (bounds.y) * faceScale };
        br = { faceOrigin.x + static_cast<float> (bounds.right()) * faceScale,
               faceOrigin.y + static_cast<float> (bounds.bottom()) * faceScale };
        return true;
    }

    bool controlPointForScenario (const std::string& id, ImVec2& point, float position) const override
    {
        ImVec2 tl, br;
        if (! controlRectForScenario (id, tl, br)) return false;
        point = { tl.x + (br.x - tl.x) * position, (tl.y + br.y) * 0.5f };
        return true;
    }

private:
    const Session& session;
    ConsoleController& controller;
    const int track;
    bool thresholdResetHeld = false;
    ControlBounds controls;
    ImVec2 faceOrigin {};
    float faceScale = 1.0f;
};
} // namespace

std::unique_ptr<imgui::DuskPanelView> makeGateEditor (const Session& session, ConsoleController& controller, int track)
{
    return std::make_unique<GateEditorView> (session, controller, track);
}

void ChannelStripView::draw (ConsoleFrame& frame, const Rect& area, ChannelDrawnState* scenarioState)
{
    const auto layout = layoutFor (frame.session, frame.model, area);
    const auto residue = frame.services.residue ? frame.services.residue (track) : StripResidue {};
    StripContext strip { frame, track, area, layout, residue };
    if (scenarioState != nullptr)
    {
        *scenarioState = {};
        strip.scenarioState = scenarioState;
    }
    strip.readLocked = frame.session.track (track).automationMode.load (kRelaxed) == (int) AutomationMode::Read;

    ImGui::PushID (track);
    // Any press on the strip focuses it, the right button's too: the menu it
    // opens then acts on the strip the keyboard follows.
    if (frame.interactive && (ImGui::IsMouseClicked (ImGuiMouseButton_Left) || ImGui::IsMouseClicked (ImGuiMouseButton_Right))
        && inside (frame.pointer(), area))
        frame.controller.submit ({ Command::Kind::focusStrip, track, true });

    drawBody (strip);
    drawName (strip);
    drawRecordControls (strip);
    drawInsert (strip);
    if (drawGate (strip.ctx(), strip.topLeft ({}), layout.gateArea, frame.session, frame.controller, track,
                  frame.interactive, frame.model.compact() ? GateLayout::compact : GateLayout::full, gateResetHeld,
                  [&strip] (std::string_view id, const Rect& bounds) { strip.note (id, bounds); })
        && frame.services.toggleEditor)
        frame.services.toggleEditor ({ EditorKind::channelGate, track });
    for (const auto slot : { StripSlot::eq, StripSlot::comp, StripSlot::sends })
        drawSlot (strip, slot);
    drawSwitches (strip);
    drawPanAndFader (strip);
    drawMeter (strip);

    // Last, so every control above takes the pointer before the body does. A
    // right release still reaches the body under a control, hence menuShown.
    if (frame.interactive)
    {
        dw::hitArea (frame.ctx, "##body", strip.topLeft ({ 0, 0, area.w, area.h }),
                     strip.bottomRight ({ 0, 0, area.w, area.h }));
        if (rightReleasedOverItem() && ! strip.menuShown) openStripMenu (strip);
    }
    ImGui::PopID();
}

void ChannelStripView::drawBody (StripContext& strip)
{
    const auto& palette = imgui::consolePalette();
    auto* dl = strip.ctx().dl;
    const auto& ctx = strip.ctx();
    const Rect whole { 0, 0, strip.area.w, strip.area.h };
    const auto tl = strip.topLeft (whole), br = strip.bottomRight (whole);
    const float inset = ctx.s (1.5f);
    dl->AddRectFilled ({ tl.x + inset, tl.y + inset }, { br.x - inset, br.y - inset }, palette.stripFill, ctx.s (4.0f));
    dl->AddRectFilled ({ tl.x + inset, tl.y + inset }, { br.x - inset, tl.y + inset + ctx.s (4.0f) },
                       fromArgb (strip.frame.session.track (track).colour, 0.85f), ctx.s (2.0f));
    insetOutline (ctx, tl, br, 1.5f, palette.stripBorder, 4.0f, 1.0f);
}

void ChannelStripView::drawName (StripContext& strip)
{
    auto& ctx = strip.ctx();
    const auto& session = strip.frame.session;
    const auto& layout = strip.layout;

    if (const int group = session.track (track).strip.faderGroupId.load (kRelaxed); group != 0 && ! layout.groupChip.isEmpty())
    {
        const auto colour = groupColour (group);
        const int masterIndex = groupMaster (session, group);
        const bool master = masterIndex == track;
        const auto tl = strip.topLeft (layout.groupChip), br = strip.bottomRight (layout.groupChip);
        if (master)
            ctx.dl->AddRectFilled (tl, br, fromArgb (colour), ctx.s (3.0f));
        else
        {
            ctx.dl->AddRectFilled (tl, br, fromArgb (colour, 0.18f), ctx.s (3.0f));
            ctx.dl->AddRect (tl, br, fromArgb (colour), ctx.s (3.0f), 0, ctx.s (1.0f));
        }
        const auto label = "G" + std::to_string (group);
        dw::text (ctx, ctx.fonts->captionBold, ctx.s (9.0f), { tl.x, (tl.y + br.y) * 0.5f - ctx.s (5.0f) }, br.x - tl.x,
                  master ? IM_COL32 (0, 0, 0, 217) : fromArgb (colour), label.c_str());
        strip.note ("group", layout.groupChip);
        if (auto* state = strip.scenarioState)
        {
            state->groupLabel = label;
            state->groupMaster = masterIndex;
            state->groupFilled = master;
        }
    }

    const auto tl = strip.topLeft (layout.name), br = strip.bottomRight (layout.name);
    if (renaming)
    {
        const auto result = dw::textField (ctx, "##rename", tl, br, nameBuffer.data(), nameBuffer.size(), renameFocus);
        renameFocus = false;
        if (result.committed)
        {
            renaming = false;
            if (strip.frame.services.rename && session.track (track).name != nameBuffer.data())
                strip.frame.services.rename (track, nameBuffer.data());
        }
        else if (result.cancelled)
            renaming = false;
    }
    else
    {
        static constexpr const char* kEllipsis = "\xe2\x80\xa6";
        const auto& name = session.track (track).name;
        const float size = ctx.s (13.0f), width = br.x - tl.x;
        auto* font = ctx.fonts->titleBold;
        auto shown = imgui::panelText (name, font, size, width, kEllipsis);
        imgui::GlyphTally glyphs;
        glyphs.add (font, shown);
        if (glyphs.missing > 0)
        {
            font = imgui::nameFace (*ctx.fonts);
            shown = imgui::panelText (name, font, size, width, kEllipsis);
        }
        dw::text (ctx, font, size, { tl.x, (tl.y + br.y) * 0.5f - ctx.s (7.0f) }, width,
                  ctx.theme->textBright, shown.c_str());
        if (strip.frame.interactive)
        {
            dw::hitArea (ctx, "##name", tl, br);
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked (ImGuiMouseButton_Left))
                startRename (session);
            else if (rightReleasedOverItem())
                openStripMenu (strip);
        }
    }
    strip.note ("name", layout.name);
}

void ChannelStripView::drawRecordControls (StripContext& strip)
{
    const auto& palette = imgui::consolePalette();
    auto& ctx = strip.ctx();
    const auto& layout = strip.layout;
    const auto& residue = strip.residue;
    const auto& source = strip.frame.session.track (track);
    const bool compact = strip.frame.model.compact();
    const auto press = [&] (StripPress what)
    {
        if (strip.frame.services.press) strip.frame.services.press (track, what);
    };

    if (! layout.ioConfig.isEmpty())
    {
        dw::ButtonStyle style;
        style.offFill = ctx.theme->buttonPanel;
        style.offText = palette.ioText;
        style.fontSize = buttonLegendSize (layout.ioConfig.h);
        const auto r = outlinedButton (ctx, "##io", strip.topLeft (layout.ioConfig), strip.bottomRight (layout.ioConfig),
                                       residue.io.c_str(), false, style, compact);
        if (strip.scenarioState != nullptr)
            strip.scenarioState->ioText = residue.io;
        if (r.clicked && strip.frame.interactive) press (StripPress::io);
        strip.note ("io", layout.ioConfig);
    }

    dw::ButtonStyle lit;
    lit.offFill = ctx.theme->buttonOff;
    lit.offText = imgui::lightAppearance() ? ctx.theme->textDim : IM_COL32 (0x8a, 0x8a, 0x92, 0xff);
    lit.onFill = ctx.theme->lampOn;
    lit.onText = IM_COL32 (0x12, 0x12, 0x14, 0xff);

    if (! layout.monitor.isEmpty())
    {
        const bool on = source.inputMonitor.load (kRelaxed);
        const auto r = outlinedButton (ctx, "##monitor", strip.topLeft (layout.monitor),
                                       strip.bottomRight (layout.monitor), "IN", on, lit, compact);
        if (strip.scenarioState != nullptr)
            strip.scenarioState->monitorLit = on;
        if (r.clicked && strip.frame.interactive) sendParameter (strip, Parameter::Kind::inputMonitor, 0, on ? 0.0f : 1.0f);
        strip.note ("monitor", layout.monitor);
    }
    if (! layout.arm.isEmpty())
    {
        auto style = lit;
        style.onFill = palette.armOn;
        style.onText = IM_COL32 (255, 255, 255, 255);
        const bool armed = source.recordArmed.load (kRelaxed);
        const auto r = outlinedButton (ctx, "##arm", strip.topLeft (layout.arm), strip.bottomRight (layout.arm), "ARM",
                                       armed, style, compact);
        if (strip.scenarioState != nullptr)
            strip.scenarioState->armLit = armed;
        if (r.clicked && strip.frame.interactive) press (StripPress::arm);
        if (r.rightClicked && strip.frame.interactive) openLearnMenu (strip, (int) MidiBindingTarget::TrackArm);
        strip.note ("arm", layout.arm);
    }
    if (! layout.print.isEmpty())
    {
        const bool frozen = source.frozen.load (kRelaxed);
        const bool freeze = frozen || source.mode.load (kRelaxed) == static_cast<int> (Track::Mode::Midi)
                         || ! source.regions.empty();
        auto style = lit;
        if (frozen)
        {
            style.offFill = IM_COL32 (0x2a, 0x5a, 0x78, 0xff);
            style.offText = IM_COL32 (0xbf, 0xe4, 0xff, 0xff);
        }
        const bool on = ! freeze && source.printEffects.load (kRelaxed);
        const auto* label = frozen ? "\xe2\x9d\x84" : freeze ? "FREEZE" : "PRINT";
        const auto r = outlinedButton (ctx, "##print", strip.topLeft (layout.print), strip.bottomRight (layout.print),
                                       label, on, style, compact);
        if (r.clicked && strip.frame.interactive)
        {
            if (freeze) press (StripPress::print);
            else sendParameter (strip, Parameter::Kind::printEffects, 0, on ? 0.0f : 1.0f);
        }
        strip.note ("print", layout.print);
    }
}

void ChannelStripView::drawInsert (StripContext& strip)
{
    const auto& palette = imgui::consolePalette();
    auto& ctx = strip.ctx();
    const auto& layout = strip.layout;
    if (layout.insertSlot.isEmpty()) return;

    dw::ButtonStyle style;
    style.offFill = ctx.theme->buttonPanel;
    style.offText = palette.insertText;
    style.fontSize = buttonLegendSize (layout.insertSlot.h);
    const auto r = outlinedButton (ctx, "##insert", strip.topLeft (layout.insertSlot),
                                   strip.bottomRight (layout.insertSlot), strip.residue.insert.c_str(), false, style,
                                   strip.frame.model.compact());
    if (strip.scenarioState != nullptr)
        strip.scenarioState->insertText = strip.residue.insert;
    if (strip.frame.interactive)
    {
        if (r.clicked && strip.frame.services.press) strip.frame.services.press (track, StripPress::insert);
        if (r.rightClicked)
        {
            const int t = track;
            const auto& services = strip.frame.services;
            const auto showMenu = strip.frame.showMenu;
            const auto at = strip.frame.pointer();
            auto& session = strip.frame.session;
            menus::StripMenuActions actions;
            if (services.insertItem)
                actions.insert = [t, run = services.insertItem, showMenu, at, &session] (int item)
                {
                    if (item == menus::kInsertLearnLastTouched)
                    {
                        if (showMenu) showMenu (menus::learnMenu (session, MidiBindingTarget::TrackPluginParam, t), at.x, at.y);
                        return;
                    }
                    run (t, item);
                };
            strip.showMenu (menus::insertMenu (strip.residue.insertMenu, actions));
        }
    }
    strip.note ("insert", layout.insertSlot);

    if (! layout.insertBypassLed.isEmpty())
    {
        const auto tl = strip.topLeft (layout.insertBypassLed), br = strip.bottomRight (layout.insertBypassLed);
        const ImVec2 centre { (tl.x + br.x) * 0.5f, (tl.y + br.y) * 0.5f };
        // A dot of at most 10 px in a hit area as tall as the row.
        const float ring = std::min ({ br.x - tl.x, br.y - tl.y, ctx.s (10.0f) }) * 0.5f;
        const float face = std::max (1.0f, ring - ctx.s (1.0f));
        const bool lit = strip.residue.insertLed;
        ctx.dl->AddCircleFilled (centre, ring, IM_COL32 (0x0a, 0x0a, 0x0c, 0xff));
        ctx.dl->AddCircleFilled (centre, face, lit ? ctx.theme->lampOn : IM_COL32 (0x2a, 0x30, 0x28, 0xff));
        if (lit)
            ctx.dl->AddCircleFilled ({ centre.x - face * 0.2f, centre.y - face * 0.2f }, face * 0.3f,
                                     dw::withAlpha (IM_COL32 (0xa0, 0xf0, 0xa0, 0xff), 0.55f));
        if (strip.frame.interactive && strip.residue.insertOccupied)
        {
            dw::hitArea (ctx, "##insertLed", tl, br);
            if (ImGui::IsItemClicked (ImGuiMouseButton_Left) && strip.frame.services.press)
                strip.frame.services.press (track, StripPress::insertLed);
        }
        strip.note ("insert.led", layout.insertBypassLed);
    }
}

void ChannelStripView::drawSlot (StripContext& strip, StripSlot slot)
{
    if (auto* section = sections[(size_t) slot].get())
    {
        section->draw (strip);
        return;
    }

    // An empty slot shows where its section goes, and nothing else.
    const auto& layout = strip.layout;
    const auto& palette = imgui::consolePalette();
    Rect area;
    const char* label = "";
    switch (slot)
    {
        case StripSlot::eq:
            area = layout.eqArea.isEmpty() ? layout.eqCompactPill : layout.eqArea;
            label = "EQ";
            break;
        case StripSlot::comp:
            area = layout.compArea.isEmpty() ? layout.compCompactPill : layout.compArea;
            label = "COMP";
            break;
        case StripSlot::sends:
            area = layout.auxRow.isEmpty() ? layout.auxCompactPill : layout.auxRow;
            label = "AUX";
            break;
        case StripSlot::count:
            return;
    }
    if (area.isEmpty()) return;
    auto& ctx = strip.ctx();
    const auto tl = strip.topLeft (area), br = strip.bottomRight (area);
    ctx.dl->AddRect (tl, br, palette.moduleRim, ctx.s (3.0f), 0, ctx.s (0.8f));
    dw::text (ctx, ctx.fonts->pillBold, ctx.s (10.5f), { tl.x, tl.y + ctx.s (2.0f) }, br.x - tl.x,
              palette.moduleDimInk, label);
}

void ChannelStripView::drawSwitches (StripContext& strip)
{
    const auto& palette = imgui::consolePalette();
    auto& ctx = strip.ctx();
    const auto& layout = strip.layout;
    const auto& source = strip.frame.session.track (track);
    const auto& shown = strip.frame.model.channel (track);
    const bool live = strip.frame.interactive;
    const bool compact = strip.frame.model.compact();

    const auto toggle = [&] (const char* id, const Rect& r, const char* label, bool on, ImU32 onFill, bool locked)
    {
        dw::ButtonStyle style;
        style.onFill = onFill;
        style.offFill = kSwitchOffFill;
        style.offText = kSwitchLegend;
        style.onText = kSwitchLegend;
        style.fontSize = buttonLegendSize (r.h);
        if (locked) lockedLook (style);
        return outlinedButton (ctx, id, strip.topLeft (r), strip.bottomRight (r), label, on, style, compact);
    };

    if (! layout.mute.isEmpty())
    {
        const auto r = toggle ("##mute", layout.mute, "M", shown.mute, palette.muteOn, strip.readLocked);
        if (live && ! strip.readLocked && r.clicked) sendControl (strip, AutomationParam::Mute, Gesture::value, shown.mute ? 0.0f : 1.0f);
        if (live && r.rightClicked) openLearnMenu (strip, (int) MidiBindingTarget::TrackMute);
        strip.note ("mute", layout.mute);
    }
    if (! layout.solo.isEmpty())
    {
        const auto r = toggle ("##solo", layout.solo, "S", shown.solo, palette.soloOn, strip.readLocked);
        if (live && ! strip.readLocked && r.clicked) sendControl (strip, AutomationParam::Solo, Gesture::value, shown.solo ? 0.0f : 1.0f);
        if (live && r.rightClicked) openLearnMenu (strip, (int) MidiBindingTarget::TrackSolo);
        strip.note ("solo", layout.solo);
    }
    if (! layout.phase.isEmpty())
    {
        const bool on = source.strip.phaseInvert.load (kRelaxed);
        const auto r = toggle ("##phase", layout.phase, "\xc3\x98", on, palette.phaseOn, false);
        if (live && r.clicked) sendParameter (strip, Parameter::Kind::phaseInvert, 0, on ? 0.0f : 1.0f);
        strip.note ("phase", layout.phase);
    }

    for (int bus = 0; bus < SessionLayout::kNumBuses; ++bus)
    {
        const auto& r = layout.busAssign[(size_t) bus];
        if (r.isEmpty()) continue;
        const auto colour = strip.frame.session.bus (bus).colour;
        const bool on = source.strip.busAssign[(size_t) bus].load (kRelaxed);
        dw::ButtonStyle style;
        style.onFill = fromArgb (colour);
        style.offText = imgui::lightAppearance() ? ctx.theme->textDim : dw::brighter (fromArgb (colour), 0.15f);
        style.fontSize = buttonLegendSize (r.h);
        const auto label = std::to_string (bus + 1);
        const auto id = "##bus" + label;
        const auto result = outlinedButton (ctx, id.c_str(), strip.topLeft (r), strip.bottomRight (r),
                                            label.c_str(), on, style, compact);
        if (live && result.clicked) sendParameter (strip, Parameter::Kind::busAssign, bus, on ? 0.0f : 1.0f);
        strip.note ("bus" + label, r);
    }

    if (! layout.autoMode.isEmpty())
    {
        const int mode = std::clamp (source.automationMode.load (kRelaxed), 0, 3);
        auto style = imgui::automationModeStyle (mode, *ctx.theme);
        style.offFill = buttonFill (style.offFill);
        style.fontSize = buttonLegendSize (layout.autoMode.h);
        const auto tl = strip.topLeft (layout.autoMode), br = strip.bottomRight (layout.autoMode);
        const auto r = outlinedButton (ctx, "##automation", tl, br, kAutoLabels[mode], false, style, compact);
        const int picked = drawStripDropdown (strip.frame, Strip::channel, track, "automation", tl, br,
                                               r.clicked || r.rightClicked, mode, { "Off", "Read", "Write", "Touch" });
        if (picked >= 0) sendParameter (strip, Parameter::Kind::automationMode, 0, static_cast<float> (picked));
        strip.note ("automation", layout.autoMode);
    }
}

void ChannelStripView::drawPanAndFader (StripContext& strip)
{
    auto& ctx = strip.ctx();
    const auto& layout = strip.layout;
    const auto& shown = strip.frame.model.channel (track);
    const bool live = strip.frame.interactive && ! strip.readLocked;
    bool panDragging = false, faderDragging = false;

    if (! layout.panKnob.isEmpty())
    {
        const auto& palette = imgui::consolePalette();
        const bool compact = strip.frame.model.compact();
        if (! layout.panLabel.isEmpty())
        {
            const auto tl = strip.topLeft (layout.panLabel), br = strip.bottomRight (layout.panLabel);
            const float size = ctx.s (10.5f);
            const float y = compact ? (tl.y + br.y - size) * 0.5f : tl.y;
            dw::text (ctx, ctx.fonts->pillBold, size, { tl.x, y }, br.x - tl.x, palette.panCaption, "PAN");
        }
        const auto dome = compact ? layout.panKnob : panDome (layout.panKnob);
        const auto readout = compact ? layout.panReadout : panValue (layout.panKnob);
        const auto tl = strip.topLeft (dome), br = strip.bottomRight (dome);
        const ImVec2 centre { (tl.x + br.x) * 0.5f, (tl.y + br.y) * 0.5f };
        const float radius = (br.y - tl.y) * 0.5f;
        dw::KnobStyle style;
        style.fill = palette.panRed;
        const auto r = dw::knob (ctx, "##pan", centre, std::max (radius, ctx.s (4.0f)), shown.pan, dw::Range (-1.0f, 1.0f),
                                 0.0f, style);
        panDragging = r.dragging;
        const auto text = valuetext::pan (r.value);
        drawKnobValue (ctx, strip.topLeft (readout), strip.bottomRight (readout),
                       lockedInk (ctx.theme->textValue, strip.readLocked), valuetext::pan (shown.pan).c_str());
        if (r.dragging && ctx.drag != nullptr)
        {
            std::snprintf (ctx.drag->bubbleText, sizeof (ctx.drag->bubbleText), "%s", text.c_str());
            ctx.drag->bubbleAt = { br.x, centre.y };
        }
        if (live)
        {
            if (r.dragging && ! panHeld)
            {
                panHeld = true;
                sendControl (strip, AutomationParam::Pan, Gesture::begin, shown.pan);
            }
            if (r.changed)
            {
                if (! panHeld) sendControl (strip, AutomationParam::Pan, Gesture::begin, shown.pan);
                sendControl (strip, AutomationParam::Pan, Gesture::value, r.value);
                if (! panHeld) sendControl (strip, AutomationParam::Pan, Gesture::end, 0.0f);
            }
        }
        strip.note ("pan", dome);
    }

    if (! layout.fader.isEmpty())
    {
        const auto text = valuetext::fader (shown.faderDb);
        dw::FaderStyle style;
        style.valueText = text.c_str();
        if (strip.frame.model.compact() && strip.area.h < kShortCompactStripHeight)
        {
            style.trackInset = static_cast<float> (kShortFaderInset);
            style.capHeight = 22.0f;
        }
        FaderScaleTicks ticks;
        thinFaderScale (style, ticks, layout.fader.h, ctx.scale);
        if (! layout.busColumn.isEmpty())
            style.gutterLeft = strip.topLeft (layout.busColumn).x + ctx.s (static_cast<float> (layout.busColumn.w) + 2.0f);
        const auto r = dw::fader (ctx, "##fader", strip.topLeft (layout.fader), strip.bottomRight (layout.fader),
                                  shown.faderDb, faderRange(), 0.0f, style);
        faderDragging = r.dragging;
        if (live)
        {
            if (r.dragging && ! faderHeld)
            {
                faderHeld = true;
                sendControl (strip, AutomationParam::FaderDb, Gesture::begin, shown.faderDb);
            }
            if (r.changed)
            {
                if (! faderHeld) sendControl (strip, AutomationParam::FaderDb, Gesture::begin, shown.faderDb);
                sendControl (strip, AutomationParam::FaderDb, Gesture::value, r.value);
                if (! faderHeld) sendControl (strip, AutomationParam::FaderDb, Gesture::end, 0.0f);
            }
            if (r.rightClicked) openLearnMenu (strip, (int) MidiBindingTarget::TrackFader);
        }
        strip.note ("fader", layout.fader);
    }

    // Outside the controls' own blocks, so a drag ends with its release even when
    // the layout lost the control under it.
    if (panHeld && ! panDragging)
    {
        panHeld = false;
        sendControl (strip, AutomationParam::Pan, Gesture::end, 0.0f);
    }
    if (faderHeld && ! faderDragging)
    {
        faderHeld = false;
        sendControl (strip, AutomationParam::FaderDb, Gesture::end, 0.0f);
    }

    if (! layout.faderValue.isEmpty())
    {
        const auto text = valuetext::faderReadout (shown.faderDb);
        dw::ValueCodec codec;
        codec.parse = parseFader;
        auto readoutCtx = ctx;
        if (! live) readoutCtx.entry = nullptr;
        dw::ValueEntryStyle style;
        style.font = ctx.fonts->titleBold;
        style.fontSize = kFaderReadoutSize;
        style.minFit = 0.4f;
        style.colour = lockedInk (ctx.theme->textValue, strip.readLocked);
        const auto r = dw::valueEntry (readoutCtx, "##faderValue", strip.topLeft (layout.faderValue),
                                       strip.bottomRight (layout.faderValue), shown.faderDb, text.c_str(), codec, style);
        if (strip.scenarioState != nullptr)
        {
            strip.scenarioState->faderEditing = r.editing;
            strip.scenarioState->faderDb = shown.faderDb;
        }
        if (live && r.committed)
        {
            const float db = std::clamp (r.value, -100.0f, 12.0f);
            sendControl (strip, AutomationParam::FaderDb, Gesture::begin, shown.faderDb);
            sendControl (strip, AutomationParam::FaderDb, Gesture::value, db);
            sendControl (strip, AutomationParam::FaderDb, Gesture::end, 0.0f);
        }
        strip.note ("fader.value", layout.faderValue);
    }
}

void ChannelStripView::drawMeter (StripContext& strip)
{
    auto& ctx = strip.ctx();
    const auto& layout = strip.layout;
    const auto& shown = strip.frame.model.channel (track);
    if (! layout.inputMeter.isEmpty())
    {
        if (strip.scenarioState != nullptr)
            strip.scenarioState->meterDb = shown.meterL.displayed;
        const auto tl = strip.topLeft (layout.inputMeter), br = strip.bottomRight (layout.inputMeter);
        if (shown.meterStereo)
        {
            const float half = (br.x - tl.x - ctx.s (1.0f)) * 0.5f;
            dw::meter (ctx, tl, { tl.x + half, br.y }, shown.meterL.displayed, shown.meterL.peak);
            dw::meter (ctx, { br.x - half, tl.y }, br, shown.meterR.displayed, shown.meterR.peak);
            // An 8 px row 42 px down the bars.
            const float captionSize = ctx.s (7.5f);
            const float captionY = tl.y + ctx.s (42.0f) + (ctx.s (8.0f) - captionSize) * 0.5f;
            static constexpr ImU32 kCaptionInk = IM_COL32 (0xa0, 0xa0, 0xa8, 0xff);
            dw::text (ctx, ctx.fonts->captionBold, captionSize, { tl.x, captionY }, half, kCaptionInk, "L");
            dw::text (ctx, ctx.fonts->captionBold, captionSize, { br.x - half, captionY }, half, kCaptionInk, "R");
        }
        else
        {
            dw::meter (ctx, tl, br, shown.meterL.displayed, shown.meterL.peak);
        }
        if (shown.clipLit)
            ctx.dl->AddRectFilled ({ tl.x + ctx.s (1.0f), tl.y }, { br.x - ctx.s (1.0f), tl.y + ctx.s (4.0f) },
                                   IM_COL32 (0xff, 0x20, 0x20, 0xff));
        strip.note ("meter", layout.inputMeter);
    }
    if (! layout.peakReadout.isEmpty())
    {
        const auto tl = strip.topLeft (layout.peakReadout), br = strip.bottomRight (layout.peakReadout);
        drawPeakReadout (ctx, tl, br, 12.0f, shown.meterL.peak, shown.peakReadout.text);
        strip.note ("peak", layout.peakReadout);
    }
}

void ChannelStripView::openStripMenu (StripContext& strip)
{
    const int t = track;
    const auto& services = strip.frame.services;
    auto& session = strip.frame.session;
    menus::StripMenuActions actions;
    if (services.colour) actions.colour = [t, run = services.colour] (std::uint32_t argb) { run (t, argb); };
    if (strip.frame.rename) actions.rename = [t, run = strip.frame.rename] { run (t); };
    if (services.clone) actions.cloneTo = [t, run = services.clone] (int destination) { run (t, destination); };
    actions.group = [t, &session] (int group) { session.track (t).strip.faderGroupId.store (group, kRelaxed); };
    if (services.insertItem) actions.insert = [t, run = services.insertItem] (int item) { run (t, item); };
    strip.showMenu (menus::stripMenu (session, track, strip.residue.insertMenu, actions));
}

void ChannelStripView::openLearnMenu (StripContext& strip, int target)
{
    strip.showMenu (menus::learnMenu (strip.frame.session, static_cast<MidiBindingTarget> (target), track));
}

void ChannelStripView::stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model,
                              const StripResidue& residue) const
{
    const auto& source = session.track (track);
    const auto& shown = model.channel (track);
    const auto meterStep = [] (float db) { return static_cast<int> (std::lround (std::max (db, -100.0f) * 2.0f)); };
    hash.add (source.name).add (source.colour)
        .add (source.strip.faderGroupId.load (kRelaxed))
        .add (source.automationMode.load (kRelaxed))
        .add (source.inputMonitor.load (kRelaxed)).add (source.recordArmed.load (kRelaxed))
        .add (source.strip.phaseInvert.load (kRelaxed));
    for (const auto& assign : source.strip.busAssign)
        hash.add (assign.load (kRelaxed));
    for (int bus = 0; bus < SessionLayout::kNumBuses; ++bus)
        hash.add (session.bus (bus).colour);
    if (! model.mixing)
        hash.add (residue.io).add (source.frozen.load (kRelaxed)).add (source.mode.load (kRelaxed))
            .add (source.regions.empty()).add (source.printEffects.load (kRelaxed));
    hash.add (residue.insert).add (residue.insertLed);
    hash.add (source.strip.gateEnabled.load (std::memory_order_acquire))
        .add (source.strip.gateThresholdDb.load (kRelaxed))
        .add (source.strip.gateAttackMs.load (kRelaxed))
        .add (source.strip.gateReleaseMs.load (kRelaxed))
        .add (meterStep (gateInputDb (source.strip)));
    hash.add (meterStep (shown.meterL.displayed)).add (meterStep (shown.meterL.peak))
        .add (meterStep (shown.meterR.displayed)).add (meterStep (shown.meterR.peak))
        .add (shown.meterStereo).add (shown.clipLit).add (std::string (shown.peakReadout.text))
        .add (shown.faderDb).add (shown.pan).add (shown.mute).add (shown.solo).add (shown.compFace)
        .add (renaming).add (faderHeld).add (panHeld);
    for (const auto& section : sections)
        if (section != nullptr) section->stamp (hash, session, model, track);
}
} // namespace duskstudio::console
