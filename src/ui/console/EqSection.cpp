#include "EqSection.h"

#include "ConsoleMenus.h"
#include "ValueText.h"
#include "../imgui/DuskTheme.h"
#include "../../session/MidiBindings.h"

#if DUSKSTUDIO_HAS_DUSK_DSP
 #include "../../session/ChannelDigitalControls.h"
 #include <dsp/FourKEQDSP.hpp>
#endif

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace duskstudio::console
{
namespace
{
namespace dw = DuskWidgets;
using Kind = Parameter::Kind;
using Mode = ChannelStripParams::EqMode;
using P = ChannelStripParams;
constexpr auto kRelaxed = std::memory_order_relaxed;

constexpr const char* kBandIds[] { "hf", "hm", "lm", "lf" };
constexpr const char* kBandNames[] { "HF", "HM", "LM", "LF" };
constexpr P::EqFreq kBandFreqs[] { P::EqFreq::Hf, P::EqFreq::Hm, P::EqFreq::Lm, P::EqFreq::Lf };

// A knob's value box under it, in design pixels; the dial takes the square above it.
constexpr float kReadoutHeight = 12.0f;
constexpr float kValueTextSize = 10.5f;
constexpr float kValueTextMinFit = 0.45f;
constexpr int kShapeHeight = 15;

constexpr bool hasQ (int band) noexcept { return band == 1 || band == 2; }

ImU32 rgba (std::uint32_t argb, float alpha = 1.0f)
{
    const auto a = static_cast<int> (std::lround (static_cast<float> (argb >> 24) * std::clamp (alpha, 0.0f, 1.0f)));
    return IM_COL32 ((argb >> 16) & 255, (argb >> 8) & 255, argb & 255, a);
}

ImU32 accent (int band)
{
    const auto& palette = imgui::consolePalette();
    switch (band)
    {
        case 0: return palette.hfRed;
        case 1: return palette.hmGreen;
        case 2: return palette.lmBlue;
        default: return palette.lfGraphite;
    }
}

struct Limits
{
    float lo, hi;
    double offHz;
};

const Limits kFreqLimits[] {
    { P::kHfFreqMin, P::kHfFreqMax, 0.0 },
    { P::kHmFreqMin, P::kHmFreqMax, 0.0 },
    { P::kLmFreqMin, P::kLmFreqMax, 0.0 },
    { P::kLfFreqMin, P::kLfFreqMax, 0.0 },
};
const Limits kHpfLimits { P::kHpfMinHz, P::kHpfMaxHz, P::kHpfOffHz };
const Limits kLpfLimits { P::kLpfMinHz, P::kLpfMaxHz, P::kLpfOffHz };
const Limits kGainLimits { P::kBandGainMin, P::kBandGainMax, 0.0 };
const Limits kQLimits { P::kBandQMin, P::kBandQMax, 0.0 };

bool parseFrequency (const char* text, float& value, void* user)
{
    const auto& limits = *static_cast<const Limits*> (user);
    const double hz = valuetext::frequencyFromText (text, limits.offHz);
    if (! std::isfinite (hz) || hz <= 0.0) return false;
    value = std::clamp (static_cast<float> (hz), limits.lo, limits.hi);
    return true;
}

bool parseNumber (const char* text, float& value, void* user)
{
    const auto& limits = *static_cast<const Limits*> (user);
    while (*text == ' ') ++text;
    if (*text == '+') ++text;
    char* end = nullptr;
    const double number = std::strtod (text, &end);
    if (end == text || ! std::isfinite (number)) return false;
    value = std::clamp (static_cast<float> (number), limits.lo, limits.hi);
    return true;
}

dw::ValueCodec codec (bool (*parse) (const char*, float&, void*), const Limits& limits)
{
    dw::ValueCodec result;
    result.parse = parse;
    result.user = const_cast<Limits*> (&limits);
    return result;
}

dw::Range frequencyRange (int band)
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    using Core = duskaudio::FourKEQDSP;
    static constexpr Core::Band kCoreBands[] { Core::Band::HF, Core::Band::HM, Core::Band::LM, Core::Band::LF };
    return dw::Range::withAnchors (Core::frequencyControlAnchors (kCoreBands[band]), Core::kControlAnchorCount)
        .withInterval (1.0f);
#else
    static constexpr float kDefaults[] { P::kHfFreqDefault, P::kHmFreqDefault, P::kLmFreqDefault, P::kLfFreqDefault };
    const auto& limits = kFreqLimits[band];
    return dw::Range::withMidPoint (limits.lo, limits.hi, kDefaults[band]).withInterval (1.0f);
#endif
}

dw::Range qRange()
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    using Core = duskaudio::FourKEQDSP;
    return dw::Range::withAnchors (Core::qControlAnchors(), Core::kControlAnchorCount, true).withInterval (0.01f);
#else
    return dw::Range::withMidPoint (P::kBandQMin, P::kBandQMax, 1.0f).withInterval (0.01f);
#endif
}

float frequencyDefault (int band)
{
    static constexpr float kDefaults[] { P::kHfFreqDefault, P::kHmFreqDefault, P::kLmFreqDefault, P::kLfFreqDefault };
    return kDefaults[band];
}

// 0 shelf, 1 bell, and in Digital a cut a session carried: 2.
int shapeOf (const ChannelStripParams& strip, bool high)
{
#if DUSKSTUDIO_HAS_DUSK_DSP
    if (strip.eqMode() == Mode::Digital)
        return channelDigitalControls::shape (strip, high ? 6 : 1);
#endif
    return (high ? strip.eqHfBell : strip.eqLfBell).load (kRelaxed) ? 1 : 0;
}

Rect leftPart (const Rect& r, float fraction)
{
    return { r.x, r.y, static_cast<int> (std::lround (static_cast<float> (r.w) * fraction)), r.h };
}

Rect rightPart (const Rect& r, float fraction)
{
    const auto left = leftPart (r, fraction);
    return { r.x + left.w, r.y, r.w - left.w, r.h };
}

// Text that fits its cell, shrunk rather than cut.
void fittedText (const dw::Context& ctx, ImFont* font, float size, ImVec2 tl, ImVec2 br, ImU32 colour, const char* str)
{
    const float width = br.x - tl.x;
    const auto extent = font->CalcTextSizeA (size, FLT_MAX, 0.0f, str);
    if (extent.x > width && extent.x > 0.0f) size *= width / extent.x;
    size = std::min (size, br.y - tl.y);
    dw::text (ctx, font, size, { tl.x, (tl.y + br.y - size) * 0.5f }, width, colour, str);
}

constexpr ImU32 kKnobBody = IM_COL32 (0x24, 0x28, 0x2a, 0xff);
constexpr ImU32 kKnobRim = IM_COL32 (0x3c, 0x42, 0x40, 0xff);
constexpr ImU32 kArcTrack = IM_COL32 (0x2c, 0x31, 0x2f, 0xff);
constexpr ImU32 kQuietFill = IM_COL32 (0x20, 0x24, 0x26, 0xff);
constexpr ImU32 kQuietEdge = IM_COL32 (0x5a, 0x62, 0x5e, 0xff);
constexpr ImU32 kQuietInk = IM_COL32 (0xa8, 0xb0, 0xac, 0xff);
constexpr ImU32 kDarkInk = IM_COL32 (0x12, 0x16, 0x18, 0xff);
constexpr ImU32 kRowLabelInk = IM_COL32 (0xe4, 0xe8, 0xe5, 0xff);

// A band's arcs and values: its accent lifted so the graphite low band still reads on
// the dark panel.
ImU32 bandInk (int band) { return dw::brighter (accent (band), 0.35f); }

// A band's name and readouts, lifted further than its arcs so small text reads at 8:1 or
// better on the panel while staying red, green, blue or grey.
ImU32 bandText (int band)
{
    switch (band)
    {
        case 0: return IM_COL32 (0xff, 0x8c, 0x82, 0xff);
        case 1: return IM_COL32 (0x8c, 0xd2, 0x8c, 0xff);
        case 2: return IM_COL32 (0x82, 0xb4, 0xf0, 0xff);
        default: return IM_COL32 (0xb8, 0xb8, 0xc2, 0xff);
    }
}

// A dark dial inside a 270 degree ring. The ring lights from `origin` to the value in
// `arc`, and a white line points at the value.
void drawArcFace (const dw::Context& ctx, ImVec2 c, float radius, float norm, float origin, ImU32 arc)
{
    static constexpr float kStart = 0.75f * 3.14159265f;
    static constexpr float kSweep = 1.5f * 3.14159265f;
    const float thick = std::max (ctx.s (2.0f), radius * 0.18f);
    const float ring = radius - thick * 0.5f - ctx.s (0.5f);
    ctx.dl->PathArcTo (c, ring, kStart, kStart + kSweep, 32);
    ctx.dl->PathStroke (kArcTrack, 0, thick);
    const float from = kStart + kSweep * std::min (norm, origin), to = kStart + kSweep * std::max (norm, origin);
    if (to - from > 0.01f)
    {
        ctx.dl->PathArcTo (c, ring, from, to, std::max (3, static_cast<int> ((to - from) * 8.0f)));
        ctx.dl->PathStroke (arc, 0, thick);
    }
    const float body = ring - thick * 0.5f - ctx.s (1.5f);
    ctx.dl->AddCircleFilled (c, body, kKnobBody, 24);
    ctx.dl->AddCircle (c, body, kKnobRim, 24, ctx.s (1.0f));
    const float angle = kStart + kSweep * norm;
    const ImVec2 dir { std::cos (angle), std::sin (angle) };
    ctx.dl->AddLine ({ c.x + dir.x * body * 0.2f, c.y + dir.y * body * 0.2f },
                     { c.x + dir.x * body * 0.9f, c.y + dir.y * body * 0.9f }, IM_COL32_WHITE, ctx.s (1.5f));
}

// The knob keeps its hit square, drag, wheel and reset; its own dome goes under a clip
// that shows nothing, and the arc face takes its place.
dw::KnobResult arcKnob (dw::Context& ctx, const char* id, ImVec2 centre, float radius, float value,
                        const dw::Range& range, float defaultValue, float origin, ImU32 arc)
{
    ctx.dl->PushClipRect (centre, centre, false);
    const auto r = dw::knob (ctx, id, centre, radius, value, range, defaultValue);
    ctx.dl->PopClipRect();
    drawArcFace (ctx, centre, radius, range.toNorm (r.value), range.toNorm (origin), arc);
    return r;
}

// A rounded pill with its label centred; a zero fill or edge is left out.
void pill (const dw::Context& ctx, ImVec2 tl, ImVec2 br, ImU32 fill, ImU32 edge, ImU32 ink, const char* label,
           float size)
{
    const float rounding = (br.y - tl.y) * 0.5f;
    if (fill != 0) ctx.dl->AddRectFilled (tl, br, fill, rounding);
    if (edge != 0) insetOutline (ctx, tl, br, 0.5f, edge, rounding / ctx.scale, 1.0f);
    fittedText (ctx, ctx.fonts->pillBold, size, { tl.x + ctx.s (2.0f), tl.y }, { br.x - ctx.s (2.0f), br.y }, ink, label);
}

// The response a shape switch selects, drawn small: a bell, a shelf raised at the
// band's own end, or the cut a Digital session can carry, low at that end.
void shapeGlyph (const dw::Context& ctx, ImVec2 tl, ImVec2 br, int shape, bool high, ImU32 ink)
{
    std::array<ImVec2, 17> points {};
    const float w = br.x - tl.x, h = br.y - tl.y;
    for (std::size_t i = 0; i < points.size(); ++i)
    {
        const float t = static_cast<float> (i) / static_cast<float> (points.size() - 1);
        const float own = high ? 1.0f - t : t;
        float v = 0.15f + 0.85f * std::exp (-std::pow ((t - 0.5f) * 4.5f, 2.0f));
        if (shape == 0) v = 0.2f + 0.65f / (1.0f + std::exp ((own - 0.5f) * 10.0f));
        else if (shape == 2) v = 0.1f + 0.75f * std::min (1.0f, own * 2.2f);
        points[i] = { tl.x + w * t, br.y - h * v };
    }
    ctx.dl->AddPolyline (points.data(), static_cast<int> (points.size()), ink, 0, ctx.s (1.4f));
}
} // namespace

void EqSection::layoutInput (ChannelLayoutInput& input) const
{
    input.eqControlsExpanded = expanded;
    input.eqGraphShown = showGraph;
    input.compactEqBand = band;
}

void EqSection::toggleGraph (bool timelineShown) noexcept
{
    if (timelineShown) expanded = ! expanded;
    else showGraph = ! showGraph;
}

void EqSection::selectBand (int newBand) noexcept
{
    band = std::clamp (newBand, 0, 3);
}

void EqSection::send (StripContext& strip, Parameter::Kind kind, int sub, float amount) const
{
    strip.frame.controller.submit (Command::setParameterOf ({ kind, strip.track, sub }, amount));
}

void EqSection::draw (StripContext& strip)
{
    if (strip.layout.eqArea.isEmpty()) return;
    drawPanel (strip);
    drawHeader (strip);
    drawTypeRow (strip);
    drawGraph (strip);
    drawBands (strip);
    drawFilters (strip);
    strip.note ("eq", strip.layout.eqArea);
}

void EqSection::drawPanel (StripContext& strip)
{
    auto& ctx = strip.ctx();
    const auto& layout = strip.layout;
    const auto tl = strip.topLeft (layout.eqArea), br = strip.bottomRight (layout.eqArea);
    ctx.dl->AddRectFilled (tl, br, rgba (0xff141414), ctx.s (3.0f));
    const float half = ctx.s (0.5f);
    ctx.dl->AddRect ({ tl.x + half, tl.y + half }, { br.x - half, br.y - half }, rgba (0xff80c090, 0.48f),
                     ctx.s (3.0f), 0, ctx.s (0.8f));
    if (layout.eqHeaderShown && ! layout.eqTypeRow.isEmpty())
    {
        const auto row = strip.topLeft (layout.eqTypeRow);
        const auto end = strip.bottomRight (layout.eqTypeRow);
        ctx.dl->AddLine ({ row.x, row.y }, { end.x, row.y }, rgba (0xff48564a), ctx.s (1.0f));
    }
}

void EqSection::drawHeader (StripContext& strip)
{
    auto& ctx = strip.ctx();
    const auto& layout = strip.layout;
    const auto& source = strip.frame.session.track (strip.track).strip;
    const bool live = strip.frame.interactive;
    const bool pill = ! layout.eqHeaderShown;
    const auto& header = pill ? layout.eqCompactPill : layout.eqHeader;

    if (! header.isEmpty())
    {
        dw::PillStyle style;
        style.framed = pill;
        style.font = ctx.fonts->pillBold;
        const bool on = source.eqEnabled.load (kRelaxed);
        const auto r = dw::modulePill (ctx, "##eqHeader", strip.topLeft (header), strip.bottomRight (header), "EQ", on, 0,
                                       style);
        if (live)
        {
            if (r.toggled) send (strip, Kind::eqEnabled, 0, on ? 0.0f : 1.0f);
            if (r.labelClicked && strip.frame.services.toggleEditor)
                strip.frame.services.toggleEditor ({ EditorKind::channelEq, strip.track });
            if (r.rightClicked) openMenu (strip);
        }
        strip.note ("eq.enabled", leftPart (header, 0.2f));
        strip.note ("eq.editor", rightPart (header, 0.2f));
    }

    if (! layout.eqToggle.isEmpty())
    {
        const bool timelineShown = strip.frame.model.userCompact;
        const auto tl = strip.topLeft (layout.eqToggle), br = strip.bottomRight (layout.eqToggle);
        const bool hovered = dw::hitArea (ctx, "##eqGraph", tl, br);
        if (live && ImGui::IsItemClicked (ImGuiMouseButton_Left)) toggleGraph (timelineShown);
        const float rounding = ctx.s (kButtonRounding);
        ctx.dl->AddRectFilled (tl, br, kSwitchOffFill, rounding);
        if (hovered) ctx.dl->AddRectFilled (tl, br, IM_COL32 (255, 255, 255, ImGui::IsItemActive() ? 30 : 16), rounding);
        buttonOutline (ctx, tl, br);
        const ImU32 ink = kSwitchLegend;
        const ImVec2 centre { (tl.x + br.x) * 0.5f, (tl.y + br.y) * 0.5f };
        const float half = std::min (br.x - tl.x, br.y - tl.y) * 0.28f;
        if (timelineShown)
        {
            // Drawn, not typed: the console's fonts carry no geometric arrows.
            const float dir = expanded ? -1.0f : 1.0f;
            ctx.dl->AddTriangleFilled ({ centre.x - half, centre.y - dir * half * 0.5f },
                                       { centre.x + half, centre.y - dir * half * 0.5f },
                                       { centre.x, centre.y + dir * half * 0.6f }, ink);
        }
        else
        {
            std::array<ImVec2, 13> wave {};
            for (std::size_t i = 0; i < wave.size(); ++i)
            {
                const float t = static_cast<float> (i) / static_cast<float> (wave.size() - 1);
                wave[i] = { centre.x - half * 0.7f + t * half * 1.4f,
                            centre.y - std::sin (t * 6.2831853f) * half * 0.4f };
            }
            ctx.dl->AddPolyline (wave.data(), static_cast<int> (wave.size()), ink, 0, ctx.s (1.2f));
        }
        strip.note ("eq.graph", layout.eqToggle);
        if (timelineShown && live)
            strip.note (expanded ? "eq.collapse" : "eq.expand", layout.eqToggle);
    }
}

void EqSection::drawTypeRow (StripContext& strip)
{
    auto& ctx = strip.ctx();
    const auto& layout = strip.layout;
    if (layout.eqTypeRow.isEmpty()) return;
    const auto mode = strip.frame.session.track (strip.track).strip.eqMode();

    struct TypeButton
    {
        const Rect* cell;
        Mode mode;
        const char* control;
        const char* full;
        const char* shortForm;
        const char* letter;
    };
    const TypeButton buttons[] {
        { &layout.eqDigital, Mode::Digital, "eq.digital", "Clean", "CLEAN", "C" },
        { &layout.eqEType, Mode::EType, "eq.eType", "E-Type", "E", "E" },
        { &layout.eqGType, Mode::GType, "eq.gType", "G-Type", "G", "G" },
    };
    for (const auto& button : buttons)
    {
        const auto& cell = *button.cell;
        if (cell.isEmpty()) continue;
        const auto tl = strip.topLeft (cell), br = strip.bottomRight (cell);
        const std::string id = std::string ("##") + button.control;
        const bool hovered = dw::hitArea (ctx, id.c_str(), tl, br);
        const bool held = hovered && ImGui::IsItemActive();
        if (strip.frame.interactive && ImGui::IsItemClicked (ImGuiMouseButton_Left) && mode != button.mode)
            send (strip, Kind::eqType, 0, static_cast<float> (static_cast<int> (button.mode)));
        const bool selected = mode == button.mode;
        // One segment of a rounded strip: the picked voicing sits on a lighter field.
        const ImVec2 segTl { tl.x + ctx.s (1.0f), tl.y + ctx.s (1.0f) }, segBr { br.x - ctx.s (1.0f), br.y - ctx.s (1.0f) };
        ctx.dl->AddRectFilled (segTl, segBr, rgba (selected ? 0xff34403a : 0xff1b1f1d), ctx.s (3.0f));
        if (hovered)
            ctx.dl->AddRectFilled (segTl, segBr, IM_COL32 (255, 255, 255, held ? 30 : 16), ctx.s (3.0f));
        insetOutline (ctx, segTl, segBr, 0.5f, rgba (selected ? 0xff5a6a5e : 0xff38413a), 3.0f, 1.0f);

        const char* label = layout.eqTypeLabels == EqTypeLabels::full ? button.full
                          : layout.eqTypeLabels == EqTypeLabels::shortForm ? button.shortForm : button.letter;
        const bool stacked = cell.w < 17;
        const float size = ctx.s (stacked ? 8.5f : 10.0f);
        const auto extent = ctx.fonts->pillBold->CalcTextSizeA (size, FLT_MAX, 0.0f, label);
        const float lampSpan = stacked ? 0.0f : ctx.s (9.0f);
        const float width = std::min (br.x - tl.x - ctx.s (2.0f), extent.x + lampSpan + ctx.s (3.0f));
        const float left = (tl.x + br.x - width) * 0.5f;
        const float middle = (tl.y + br.y) * 0.5f;
        const ImVec2 lamp = stacked ? ImVec2 { (tl.x + br.x) * 0.5f, tl.y + ctx.s (3.5f) }
                                    : ImVec2 { left + ctx.s (4.5f), middle };
        const ImU32 lampColour = selected ? ctx.theme->lampOn : rgba (0xff6e796d);
        if (selected) ctx.dl->AddCircleFilled (lamp, ctx.s (2.5f), lampColour, 12);
        else ctx.dl->AddCircle (lamp, ctx.s (2.5f), lampColour, 12, ctx.s (0.8f));
        const ImU32 ink = rgba (selected ? 0xfff3f5e9 : 0xffadb7a9);
        if (stacked)
            fittedText (ctx, ctx.fonts->pillBold, size, { tl.x, tl.y + ctx.s (6.0f) }, br, ink, label);
        else
            dw::text (ctx, ctx.fonts->pillBold, size, { left + lampSpan, middle - size * 0.5f }, width - lampSpan, ink,
                      label, dw::Align::left);
        strip.note (button.control, cell);
    }
}

void EqSection::drawGraph (StripContext& strip)
{
    const auto& layout = strip.layout;
    if (layout.eqGraph.isEmpty()) return;
    auto& ctx = strip.ctx();
    const auto& source = strip.frame.session.track (strip.track).strip;
    const double rate = strip.frame.services.eqRate ? strip.frame.services.eqRate() : 48000.0;
    drawnRate = static_cast<float> (rate);
    response.update (source, rate);

    const auto tl = strip.topLeft (layout.eqGraph), br = strip.bottomRight (layout.eqGraph);
    ctx.dl->AddRectFilled (tl, br, rgba (0xff0b0d0c), ctx.s (3.0f));
    insetOutline (ctx, tl, br, 0.5f, rgba (0xff2c332e), 3.0f, 1.0f);
    if (strip.frame.model.userCompact && layout.eqBandArea.isEmpty() && strip.frame.interactive)
    {
        dw::hitArea (ctx, "##eqPreview", tl, br);
        strip.note ("eq.preview", layout.eqGraph);
        if (ImGui::IsItemClicked (ImGuiMouseButton_Left) && strip.frame.services.toggleEditor)
            strip.frame.services.toggleEditor ({ EditorKind::channelEq, strip.track });
        if (ImGui::IsItemHovered() && ImGui::IsMouseReleased (ImGuiMouseButton_Right)) openMenu (strip);
    }

    const bool gainScale = layout.eqGraph.w >= 128;
    ImVec2 plotTl { tl.x + ctx.s (5.0f) + (gainScale ? ctx.s (14.0f) : 0.0f), tl.y + ctx.s (3.0f) };
    ImVec2 plotBr { br.x - ctx.s (5.0f), br.y - ctx.s (3.0f) - ctx.s (10.0f) };
    if (plotBr.x <= plotTl.x || plotBr.y <= plotTl.y) return;
    const float plotH = plotBr.y - plotTl.y, plotW = plotBr.x - plotTl.x;
    const float centreY = (plotTl.y + plotBr.y) * 0.5f;
    const auto yAt = [&] (float db) { return centreY - std::clamp (db, -18.0f, 18.0f) * plotH / 36.0f; };
    const float labelSize = ctx.s (8.0f);
    const ImU32 labelInk = rgba (0xff7d8580);

    for (const int db : { -18, -12, -6, 0, 6, 12, 18 })
    {
        const float y = yAt (static_cast<float> (db));
        ctx.dl->AddLine ({ plotTl.x, y }, { plotBr.x, y }, rgba (db == 0 ? 0xff5c665e : 0xff1f2421),
                         ctx.s (db == 0 ? 1.0f : 0.7f));
        if (gainScale && db % 12 == 0)
        {
            const auto text = std::to_string (db);
            dw::text (ctx, ctx.fonts->caption, labelSize, { tl.x, y - labelSize * 0.5f }, plotTl.x - ctx.s (2.0f) - tl.x,
                      labelInk, text.c_str(), dw::Align::right);
        }
    }

    static constexpr float kMarks[] { 20.0f, 100.0f, 1000.0f, 10000.0f };
    static constexpr const char* kCaptions[] { "20", "100", "1k", "10k" };
    for (std::size_t i = 0; i < std::size (kMarks); ++i)
    {
        const float fraction = std::log10 (kMarks[i] / ChannelEqResponse::kMinFrequency) / 3.0f;
        const float x = plotTl.x + plotW * fraction;
        ctx.dl->AddLine ({ x, plotTl.y }, { x, plotBr.y }, rgba (0xff1f2421), ctx.s (0.7f));
        const float labelX = std::max (tl.x + ctx.s (2.0f), x - ctx.s (9.0f));
        dw::text (ctx, ctx.fonts->caption, labelSize, { labelX, plotBr.y + ctx.s (1.0f) }, ctx.s (18.0f), labelInk,
                  kCaptions[i]);
    }

    const float opacity = response.isBypassed() ? 0.48f : 1.0f;
    std::array<ImVec2, ChannelEqResponse::kPointCount> line {};
    const auto trace = [&] (const ChannelEqResponse::Curve& points, ImU32 colour, float fillAlpha, float lineAlpha,
                            float width)
    {
        for (std::size_t i = 0; i < points.size(); ++i)
        {
            const float fraction = static_cast<float> (i) / static_cast<float> (points.size() - 1);
            line[i] = { plotTl.x + plotW * fraction, yAt (points[i]) };
        }
        {
            // Triangles down to 0 dB, split where the curve crosses it: the area is
            // concave, and anti-aliased edges would seam between the pieces.
            const float zero = yAt (0.0f);
            const ImU32 fill = dw::withAlpha (colour, fillAlpha * opacity);
            const auto savedFlags = ctx.dl->Flags;
            ctx.dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
            for (std::size_t i = 1; i < line.size(); ++i)
            {
                const ImVec2 a = line[i - 1], b = line[i];
                const float da = a.y - zero, db = b.y - zero;
                if (da * db < 0.0f)
                {
                    const ImVec2 cross { a.x + (b.x - a.x) * da / (da - db), zero };
                    ctx.dl->AddTriangleFilled (a, cross, { a.x, zero }, fill);
                    ctx.dl->AddTriangleFilled (cross, b, { b.x, zero }, fill);
                }
                else
                {
                    ctx.dl->AddTriangleFilled (a, b, { b.x, zero }, fill);
                    ctx.dl->AddTriangleFilled (a, { b.x, zero }, { a.x, zero }, fill);
                }
            }
            ctx.dl->Flags = savedFlags;
        }
        ctx.dl->AddPolyline (line.data(), static_cast<int> (line.size()), dw::withAlpha (colour, lineAlpha * opacity), 0,
                             ctx.s (width));
    };
    for (std::size_t i = 0; i < ChannelEqResponse::kBandCount; ++i)
        if (response.bandActive (i))
            trace (response.band (i), bandInk (3 - static_cast<int> (i)), 0.3f, 0.7f, 0.9f);
    trace (response.total(), rgba (0xfff4f5f0), 0.1f, 1.0f, 1.6f);

    // A node on each adjusted band's own curve, at its frequency.
    auto& session = strip.frame.session;
    const float decades = std::log10 (ChannelEqResponse::kMaxFrequency / ChannelEqResponse::kMinFrequency);
    for (std::size_t i = 0; i < ChannelEqResponse::kBandCount; ++i)
    {
        if (! response.bandActive (i)) continue;
        const int b = 3 - static_cast<int> (i);
        const float hz = readParameter (session, { Kind::eqBandFreq, strip.track, b });
        const float fraction = std::clamp (std::log10 (hz / ChannelEqResponse::kMinFrequency) / decades, 0.0f, 1.0f);
        const auto& curve = response.band (i);
        const auto at = static_cast<std::size_t> (std::lround (fraction * static_cast<float> (curve.size() - 1)));
        const ImVec2 node { plotTl.x + plotW * fraction, yAt (curve[at]) };
        ctx.dl->AddCircleFilled (node, ctx.s (2.5f), dw::withAlpha (bandInk (b), opacity), 12);
        ctx.dl->AddCircle (node, ctx.s (2.5f), rgba (0xff0b0d0c), 12, ctx.s (1.0f));
    }
}

void EqSection::drawBands (StripContext& strip)
{
    const auto& layout = strip.layout;
    if (layout.eqBandArea.isEmpty()) return;
    auto& ctx = strip.ctx();
    auto& session = strip.frame.session;
    const int track = strip.track;
    const auto& source = session.track (track).strip;
    const bool compact = strip.frame.model.compact();
    const bool live = strip.frame.interactive;

    for (int i = 0; i < 4; ++i)
    {
        const auto& heading = layout.eqBandLabel[(size_t) i];
        if (heading.isEmpty()) continue;
        const auto tl = strip.topLeft (heading), br = strip.bottomRight (heading);
        // The band's name in its own colour. In Compact the band shown is underlined and the
        // others are dimmed.
        const bool shown = ! compact || i == band;
        const ImU32 ink = shown ? bandText (i) : dw::withAlpha (bandText (i), 0.45f);
        const ImVec2 textTl { tl.x + ctx.s (2.0f), tl.y + ctx.s (1.0f) }, textBr { br.x - ctx.s (2.0f), br.y - ctx.s (1.0f) };
        fittedText (ctx, ctx.fonts->pillBold, ctx.s (11.0f), textTl, textBr, ink, kBandNames[i]);
        if (compact && shown)
        {
            const float half = ctx.fonts->pillBold->CalcTextSizeA (ctx.s (11.0f), FLT_MAX, 0.0f, kBandNames[i]).x * 0.5f;
            const float mid = (tl.x + br.x) * 0.5f, y = textBr.y - ctx.s (0.5f);
            ctx.dl->AddLine ({ mid - half, y }, { mid + half, y }, ink, ctx.s (1.5f));
        }
        if (compact)
        {
            const std::string id = std::string ("##band") + kBandIds[i];
            dw::hitArea (ctx, id.c_str(), tl, br);
            if (live)
            {
                static constexpr std::array tabIds { "eq.hf.tab", "eq.hm.tab", "eq.lm.tab", "eq.lf.tab" };
                strip.note (tabIds[static_cast<std::size_t> (i)], heading);
                if (ImGui::IsItemClicked (ImGuiMouseButton_Left)) selectBand (i);
            }
        }
    }

    for (std::size_t axis = 0; axis < layout.eqLegend.size(); ++axis)
    {
        const auto& cell = layout.eqLegend[axis];
        if (cell.isEmpty()) continue;
        const char* text = "Q / SHAPE";
        if (axis == 0) text = compact ? "FREQ" : "FREQ  Hz";
        else if (axis == 2) text = compact ? "GAIN" : "GAIN  dB";
        else if (compact) text = hasQ (band) ? "Q" : "SHAPE";
        const auto tl = strip.topLeft (cell), br = strip.bottomRight (cell);
        fittedText (ctx, ctx.fonts->labelBold, ctx.s (10.0f), { tl.x + ctx.s (1.0f), tl.y }, { br.x - ctx.s (1.0f), br.y },
                    kRowLabelInk, text);
    }

    for (int b = 0; b < 4; ++b)
    {
        const std::string prefix = std::string ("eq.") + kBandIds[b];
        const int learnBand = packTrackEqBand (track, 3 - b);

        const auto knobCell = [&] (const Rect& cell, const std::string& control, Kind kind, float value,
                                   const dw::Range& range, float defaultValue, float origin, const std::string& text,
                                   const dw::ValueCodec& valueCodec, MidiBindingTarget learn)
        {
            if (cell.isEmpty()) return;
            const auto tl = strip.topLeft (cell), br = strip.bottomRight (cell);
            const float readout = ctx.s (kReadoutHeight);
            const float radius = std::max (ctx.s (4.0f), std::min (br.x - tl.x, br.y - tl.y - readout) * 0.5f);
            const ImVec2 centre { (tl.x + br.x) * 0.5f, tl.y + (br.y - tl.y - readout) * 0.5f };
            const std::string id = "##" + control;
            const auto r = arcKnob (ctx, id.c_str(), centre, radius, value, range, defaultValue, origin, bandInk (b));
            if (live && r.changed) send (strip, kind, b, r.value);
            if (live && r.rightClicked) strip.showMenu (menus::learnMenu (session, learn, learnBand));
            auto entryCtx = ctx;
            if (! live) entryCtx.entry = nullptr;
            dw::ValueEntryStyle entryStyle;
            entryStyle.fontSize = kValueTextSize;
            entryStyle.minFit = kValueTextMinFit;
            entryStyle.font = ctx.fonts->valueBold;
            entryStyle.colour = bandText (b);
            const std::string entryId = id + ".value";
            const auto typed = dw::valueEntry (entryCtx, entryId.c_str(), { tl.x, br.y - readout }, br, value,
                                               text.c_str(), valueCodec, entryStyle);
            if (live && typed.committed) send (strip, kind, b, typed.value);
            strip.note (control, cell);
        };

        const float freq = readParameter (session, { Kind::eqBandFreq, track, b });
        knobCell (layout.eqFreq[(size_t) b], prefix + ".frequency", Kind::eqBandFreq, freq, frequencyRange (b),
                  frequencyDefault (b), kFreqLimits[b].lo, valuetext::frequency (freq),
                  codec (parseFrequency, kFreqLimits[b]), MidiBindingTarget::TrackEqFreq);
        const float gain = readParameter (session, { Kind::eqBandGain, track, b });
        knobCell (layout.eqGain[(size_t) b], prefix + ".gain", Kind::eqBandGain, gain,
                  dw::Range (P::kBandGainMin, P::kBandGainMax).withInterval (0.1f), 0.0f, 0.0f,
                  valuetext::bandGain (gain), codec (parseNumber, kGainLimits), MidiBindingTarget::TrackEqGain);
        if (hasQ (b))
        {
            const float q = readParameter (session, { Kind::eqBandQ, track, b });
            char text[16];
            std::snprintf (text, sizeof (text), "%.1f", static_cast<double> (q));
            knobCell (layout.eqQ[(size_t) b], prefix + ".q", Kind::eqBandQ, q, qRange(), kEqBandQDefault, P::kBandQMin,
                      text, codec (parseNumber, kQLimits), MidiBindingTarget::TrackEqQ);
            continue;
        }

        const auto& cell = layout.eqShape[(size_t) b];
        if (cell.isEmpty()) continue;
        const bool high = b == 0;
        const int shape = shapeOf (source, high);
        const int width = layout.hpfSwitch.isEmpty() ? std::min (cell.w, 24) : layout.hpfSwitch.w * 2 / 3;
        const auto face = cell.withSizeKeepingCentre (std::min (width, cell.w), std::min (kShapeHeight, cell.h));
        const std::string id = "##" + prefix + ".shape.cell";
        const bool on = shape == 1;
        const auto faceTl = strip.topLeft (face), faceBr = strip.bottomRight (face);
        // The whole cell switches, not just the face.
        const bool hovered = dw::hitArea (ctx, id.c_str(), strip.topLeft (cell), strip.bottomRight (cell));
        const bool clicked = ImGui::IsItemClicked (ImGuiMouseButton_Left);
        const float rounding = ctx.s (4.0f);
        // BELL lights the "in" green with a dark curve; SHELF stays a dark face with a grey one.
        ctx.dl->AddRectFilled (faceTl, faceBr, on ? ctx.theme->lampOn : kQuietFill, rounding);
        if (hovered)
            ctx.dl->AddRectFilled (faceTl, faceBr, IM_COL32 (255, 255, 255, ImGui::IsItemActive() ? 30 : 16), rounding);
        if (! on) insetOutline (ctx, faceTl, faceBr, 0.5f, kQuietEdge, 4.0f, 1.0f);
        const float padX = ctx.s (4.0f), padY = ctx.s (3.0f);
        shapeGlyph (ctx, { faceTl.x + padX, faceTl.y + padY }, { faceBr.x - padX, faceBr.y - padY }, shape, high,
                    on ? kDarkInk : kQuietInk);
        if (live && clicked) send (strip, Kind::eqBandBell, b, shape == 0 ? 1.0f : 0.0f);
        strip.note (prefix + ".shape", face);
    }
}

void EqSection::drawFilters (StripContext& strip)
{
    const auto& layout = strip.layout;
    if (layout.eqFilterArea.isEmpty()) return;
    auto& ctx = strip.ctx();
    auto& session = strip.frame.session;
    const auto& source = session.track (strip.track).strip;
    const bool live = strip.frame.interactive;
    const auto areaTl = strip.topLeft (layout.eqFilterArea), areaBr = strip.bottomRight (layout.eqFilterArea);
    ctx.dl->AddLine ({ areaTl.x + ctx.s (2.0f), areaTl.y + 0.5f }, { areaBr.x - ctx.s (2.0f), areaTl.y + 0.5f },
                     rgba (0xff2c332e), 1.0f);

    const auto filter = [&] (bool high)
    {
        const auto& knobCell = high ? layout.lpfKnob : layout.hpfKnob;
        const auto& toggle = high ? layout.lpfSwitch : layout.hpfSwitch;
        const std::string control = high ? "eq.lpf" : "eq.hpf";
        const bool enabled = (high ? source.lpfEnabled : source.hpfEnabled).load (kRelaxed);
        const float held = (high ? source.lpfFreq : source.hpfFreq).load (kRelaxed);
        const auto& limits = high ? kLpfLimits : kHpfLimits;
        // The knob rests on its end stop for a filter a converted session holds past it.
        const float knob = std::clamp (held, limits.lo, limits.hi);
        const Kind kind = high ? Kind::lpfFreq : Kind::hpfFreq;

        if (! knobCell.isEmpty())
        {
            const auto tl = strip.topLeft (knobCell), br = strip.bottomRight (knobCell);
            const float readout = ctx.s (kReadoutHeight);
            const float radius = std::max (ctx.s (4.0f), std::min (br.x - tl.x, br.y - tl.y - readout) * 0.5f);
            const ImVec2 centre { (tl.x + br.x) * 0.5f, tl.y + (br.y - tl.y - readout) * 0.5f };
            const auto range = dw::Range::withMidPoint (limits.lo, limits.hi, high ? 8000.0f : 80.0f).withInterval (1.0f);
            const std::string id = "##" + control;
            // The arc covers the band a filter takes away: up from the bottom for the
            // high-pass, down from the top for the low-pass.
            const auto r = arcKnob (ctx, id.c_str(), centre, radius, knob, range, static_cast<float> (limits.offHz),
                                    high ? limits.hi : limits.lo,
                                    enabled ? imgui::consolePalette().filterWhite : kQuietEdge);
            if (live && r.changed) send (strip, kind, 0, r.value);
            if (live && r.rightClicked)
            {
                if (high)
                    strip.menuShown = true; // the low-pass knob has no learn, and its press is not the body's
                else
                    strip.showMenu (menus::learnMenu (session, MidiBindingTarget::TrackHpfFreq, strip.track));
            }
            const auto text = valuetext::filter (enabled, knob, held, limits.lo, limits.hi);
            auto entryCtx = ctx;
            if (! live) entryCtx.entry = nullptr;
            dw::ValueEntryStyle entryStyle;
            entryStyle.fontSize = kValueTextSize;
            entryStyle.minFit = kValueTextMinFit;
            if (! enabled) entryStyle.colour = kQuietInk;
            const std::string entryId = id + ".value";
            const auto typed = dw::valueEntry (entryCtx, entryId.c_str(), { tl.x, br.y - readout }, br, knob,
                                               text.c_str(), codec (parseFrequency, limits), entryStyle);
            if (live && typed.committed) send (strip, kind, 0, typed.value);
            strip.note (control, knobCell);
            if (strip.scenarioState != nullptr && ! typed.editing && ! typed.committed && ! typed.cancelled)
                (high ? strip.scenarioState->lowPassText : strip.scenarioState->highPassText) = text;
        }
        if (! toggle.isEmpty())
        {
            const std::string id = "##" + control + ".enabled";
            const auto tl = strip.topLeft (toggle), br = strip.bottomRight (toggle);
            const bool hovered = dw::hitArea (ctx, id.c_str(), tl, br);
            const bool clicked = ImGui::IsItemClicked (ImGuiMouseButton_Left);
            // A small pill in the middle of the switch's full hit area, lit "in" green.
            const float half = std::min ((br.y - tl.y) * 0.5f, ctx.s (7.0f));
            const float middle = (tl.y + br.y) * 0.5f;
            const ImVec2 pillTl { tl.x + ctx.s (2.0f), middle - half }, pillBr { br.x - ctx.s (2.0f), middle + half };
            pill (ctx, pillTl, pillBr, enabled ? ctx.theme->lampOn : kQuietFill, enabled ? 0 : kQuietEdge,
                  enabled ? kDarkInk : kQuietInk, high ? "LP" : "HP", ctx.s (9.5f));
            if (hovered)
                ctx.dl->AddRectFilled (pillTl, pillBr, IM_COL32 (255, 255, 255, ImGui::IsItemActive() ? 30 : 16), half);
            if (live && clicked) send (strip, high ? Kind::lpfEnabled : Kind::hpfEnabled, 0, enabled ? 0.0f : 1.0f);
            strip.note (control + ".enabled", toggle);
        }
    };
    filter (false);
    filter (true);
}

void EqSection::openMenu (StripContext& strip)
{
    auto& session = strip.frame.session;
    auto& controller = strip.frame.controller;
    const int track = strip.track;
    const auto& source = session.track (track).strip;

    menus::EqMenuState state;
    state.mode = source.eqMode();
    state.bandChoice = strip.frame.model.compact() && ! strip.layout.eqBandArea.isEmpty();
    state.band = band;

    menus::EqMenuActions actions;
    actions.type = [&controller, track] (Mode mode)
    {
        controller.submit (Command::setParameterOf ({ Kind::eqType, track, 0 }, static_cast<float> (static_cast<int> (mode))));
    };
    actions.band = [this, guard = std::weak_ptr<char> (alive)] (int picked)
    {
        if (! guard.expired()) selectBand (picked);
    };
    actions.reset = [&controller, track]
    {
        controller.submit (Command::setParameterOf ({ Kind::eqReset, track, 0 }, 1.0f));
    };
    const auto& services = strip.frame.services;
    if (services.toggleEditor)
        actions.editor = [toggle = services.toggleEditor, isOpen = services.editorOpen, track]
        {
            const EditorRef editor { EditorKind::channelEq, track };
            if (! isOpen || ! isOpen (editor)) toggle (editor);
        };
    strip.showMenu (menus::eqMenu (state, actions));
}

void EqSection::stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel&, int track) const
{
    const auto& source = session.track (track).strip;
    hash.add (source.eqEnabled.load (kRelaxed)).add (source.eqMode())
        .add (source.hpfEnabled.load (kRelaxed)).add (source.hpfFreq.load (kRelaxed))
        .add (source.lpfEnabled.load (kRelaxed)).add (source.lpfFreq.load (kRelaxed))
        .add (shapeOf (source, false)).add (shapeOf (source, true))
        .add (session.oversamplingFactor.load (kRelaxed)).add (drawnRate);
    for (int b = 0; b < 4; ++b)
    {
        hash.add (readParameter (session, { Kind::eqBandGain, track, b }))
            .add (source.eqFreq (kBandFreqs[b]).load (kRelaxed));
        if (hasQ (b)) hash.add (readParameter (session, { Kind::eqBandQ, track, b }));
    }
    hash.add (showGraph).add (expanded).add (band);
}
} // namespace duskstudio::console
