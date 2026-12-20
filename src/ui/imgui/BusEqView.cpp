#include "BusEqView.h"

#include "DuskTheme.h"
#include "PanelText.h"
#include "../console/BusStripView.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;
namespace buseq = console::buseq;
constexpr auto kRelaxed = std::memory_order_relaxed;

constexpr float kPad = 12.0f;
constexpr float kHeaderHeight = 24.0f;
constexpr float kHeaderGap = 8.0f;
constexpr float kLabelHeight = 18.0f;
constexpr float kKnobSize = 56.0f;
constexpr float kValueHeight = 18.0f;
constexpr float kSwitchWidth = 60.0f;
constexpr ImU32 kTitleColour = IM_COL32 (0xe0, 0xe0, 0xe4, 0xff);
constexpr ImU32 kEqGreen = IM_COL32 (0x80, 0xc0, 0x90, 0xff);
const char* const kLabels[] = { "HPF", "LF", "MID", "HF" };
} // namespace

BusEqView::BusEqView (const Session& s, int b, BusEqActions a)
    : session (s), busIndex (std::clamp (b, 0, SessionLayout::kNumBuses - 1)), actions (std::move (a))
{
}

std::optional<std::uint64_t> BusEqView::liveStamp()
{
    StampHash hash;
    hash.add (session.bus (busIndex).name).add (session.bus (busIndex).strip.eqEnabled.load (kRelaxed));
    for (int knob = 0; knob < buseq::knobCount; ++knob)
        hash.add (buseq::value (session, busIndex, knob));
    return hash.value;
}

void BusEqView::draw (dw::Context& ctx, ImVec2 origin, ImVec2 size)
{
    const float scale = ctx.scale;
    const auto at = [origin, scale] (float x, float y) { return ImVec2 { origin.x + x * scale, origin.y + y * scale }; };
    const float width = size.x / scale;
    const auto& strip = session.bus (busIndex).strip;
    const auto set = [this] (const console::Parameter& parameter, float amount)
    {
        if (actions.set) actions.set (parameter, amount);
    };

    const bool light = isLightTheme (*ctx.theme);
    const auto& palette = consolePalette (light);
    const auto& theme = *ctx.theme;

    const float right = width - kPad;
    static constexpr const char* kEllipsis = "\xe2\x80\xa6";
    const auto& name = session.bus (busIndex).name;
    const float titleSize = ctx.s (12.0f);
    const float titleWidth = (right - kPad - 2.0f * kSwitchWidth) * scale;
    auto* font = ctx.fonts->titleBold;
    auto shown = panelText (name, font, titleSize, titleWidth, kEllipsis);
    GlyphTally glyphs;
    glyphs.add (font, shown);
    if (glyphs.missing > 0)
    {
        font = nameFace (*ctx.fonts);
        shown = panelText (name, font, titleSize, titleWidth, kEllipsis);
    }
    dw::text (ctx, font, titleSize, at (kPad + kSwitchWidth, kPad + (kHeaderHeight - 12.0f) * 0.5f),
              titleWidth, light ? theme.textBright : kTitleColour, shown.c_str());

    const bool on = strip.eqEnabled.load (kRelaxed);
    enableTl = at (right - kSwitchWidth, kPad);
    enableBr = at (right, kPad + kHeaderHeight);
    dw::ButtonStyle switchStyle;
    switchStyle.offFill = light ? theme.buttonOff : IM_COL32 (0x20, 0x20, 0x24, 0xff);
    switchStyle.offText = light ? theme.textValue : IM_COL32 (0xd0, 0xc0, 0xa0, 0xff);
    switchStyle.onFill = IM_COL32 (0x60, 0xd0, 0x60, 0xff);
    switchStyle.onText = IM_COL32 (0x12, 0x12, 0x14, 0xff);
    switchStyle.fontSize = 12.0f;
    if (dw::textButton (ctx, "##enable", enableTl, enableBr, "EQ", on, switchStyle).clicked)
        set ({ console::Parameter::Kind::busEqEnabled, busIndex, 0 }, on ? 0.0f : 1.0f);

    const float labelTop = kPad + kHeaderHeight + kHeaderGap;
    const float knobTop = labelTop + kLabelHeight;
    const float columnWidth = (width - 2.0f * kPad) / (float) buseq::knobCount;
    for (int knob = 0; knob < buseq::knobCount; ++knob)
    {
        const float x = kPad + columnWidth * (float) knob;
        const ImU32 accent = knob == buseq::hpf ? palette.filterWhite : kEqGreen;
        const ImU32 labelColour = light ? (knob == buseq::hpf ? palette.moduleInk : palette.eqAccent)
                                        : dw::brighter (accent, 0.2f);
        dw::text (ctx, ctx.fonts->titleBold, ctx.s (16.0f), at (x, labelTop), columnWidth * scale, labelColour,
                  kLabels[knob]);

        auto& column = columns[(size_t) knob];
        const float knobX = x + (columnWidth - kKnobSize) * 0.5f;
        column.knobTl = at (knobX, knobTop);
        column.knobBr = at (knobX + kKnobSize, knobTop + kKnobSize);
        column.valueTl = at (x, knobTop + kKnobSize);
        column.valueBr = at (x + columnWidth, knobTop + kKnobSize + kValueHeight);

        const float value = buseq::value (session, busIndex, knob);
        const auto& range = knob == buseq::hpf ? buseq::hpfRange() : buseq::gainRange();
        dw::KnobStyle style;
        style.fill = accent;
        ImGui::PushID (knob);
        const auto r = dw::knob (ctx, "##knob", { (column.knobTl.x + column.knobBr.x) * 0.5f, (column.knobTl.y + column.knobBr.y) * 0.5f },
                                 (column.knobBr.x - column.knobTl.x) * 0.5f, value, range,
                                 knob == buseq::hpf ? BusParams::kHpfOffHz : 0.0f, style);
        ImGui::PopID();
        if (r.changed) set (buseq::parameterFor (busIndex, knob), r.value);
        if (r.dragging && ctx.drag != nullptr)
        {
            const auto dragged = buseq::text (knob, r.value, true);
            std::snprintf (ctx.drag->bubbleText, sizeof (ctx.drag->bubbleText), "%s", dragged.c_str());
            ctx.drag->bubbleAt = { column.knobBr.x, (column.knobTl.y + column.knobBr.y) * 0.5f };
        }
        const auto reading = buseq::text (knob, value, true);
        dw::text (ctx, ctx.fonts->value, ctx.s (11.0f), { column.valueTl.x, column.valueTl.y + ctx.s (3.0f) },
                  column.valueBr.x - column.valueTl.x,
                  light ? theme.textValue : IM_COL32 (0xd0, 0xd0, 0xd0, 0xff), reading.c_str());
    }
}

bool BusEqView::rectFor (const std::string& control, ImVec2& min, ImVec2& max) const
{
    if (control == "enable")
    {
        min = enableTl;
        max = enableBr;
        return max.x > min.x && max.y > min.y;
    }
    const auto dot = control.find ('.');
    const auto name = control.substr (0, dot);
    const auto suffix = dot == std::string::npos ? std::string {} : control.substr (dot);
    for (int knob = 0; knob < buseq::knobCount; ++knob)
    {
        if (name != buseq::name (knob)) continue;
        const auto& column = columns[(size_t) knob];
        if (suffix.empty()) { min = column.knobTl; max = column.knobBr; }
        else if (suffix == ".value") { min = column.valueTl; max = column.valueBr; }
        else return false;
        return max.x > min.x && max.y > min.y;
    }
    return false;
}

bool BusEqView::controlPointForScenario (const std::string& control, ImVec2& point, float position) const
{
    ImVec2 min, max;
    if (! rectFor (control, min, max)) return false;
    point = { (min.x + max.x) * 0.5f, min.y + (max.y - min.y) * std::clamp (position, 0.0f, 1.0f) };
    return true;
}

bool BusEqView::controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const
{
    return rectFor (control, min, max);
}
} // namespace duskstudio::imgui
