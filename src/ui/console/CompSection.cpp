#include "CompSection.h"

#include "CompFacePalette.h"
#include "ConsoleMenus.h"
#include "ValueText.h"
#include "../imgui/DuskTheme.h"
#include "../imgui/PanelMeasure.h"
#include "../../engine/CompModeMap.h"
#include "../../session/MidiBindings.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>

namespace duskstudio::console
{
namespace
{
namespace dw = DuskWidgets;
using Kind = Parameter::Kind;
constexpr auto kRelaxed = std::memory_order_relaxed;

ImU32 rgba (std::uint32_t argb, float alpha = 1.0f)
{
    const auto a = static_cast<int> (std::lround (static_cast<float> (argb >> 24) * std::clamp (alpha, 0.0f, 1.0f)));
    return IM_COL32 ((argb >> 16) & 255, (argb >> 8) & 255, argb & 255, a);
}

// Recolours what was drawn since `first` from `from` to `to` along one axis. Each
// vertex keeps its own alpha, so an anti-aliased edge stays soft.
void shade (ImDrawList* dl, int first, bool vertical, float start, float end, ImU32 from, ImU32 to)
{
    for (int i = first; i < dl->VtxBuffer.Size; ++i)
    {
        auto& v = dl->VtxBuffer[i];
        const float at = vertical ? v.pos.y : v.pos.x;
        const float t = end > start ? std::clamp ((at - start) / (end - start), 0.0f, 1.0f) : 0.0f;
        const ImU32 c = dw::lerpColour (from, to, t);
        const auto alpha = ((c >> IM_COL32_A_SHIFT) & 255u) * ((v.col >> IM_COL32_A_SHIFT) & 255u) / 255u;
        v.col = (c & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
    }
}

// Text that fits its box as JUCE's fitted text does: narrowed down to `minSquash`
// first, then shrunk. Vertically centred.
void fitted (const dw::Context& ctx, ImFont* font, float size, ImVec2 tl, ImVec2 br, ImU32 colour, const char* str,
             float minSquash, dw::Align align = dw::Align::centre)
{
    const float room = br.x - tl.x;
    if (font == nullptr || room <= 0.0f) return;
    const float width = font->CalcTextSizeA (size, FLT_MAX, 0.0f, str).x;
    float squash = 1.0f;
    if (width > room && width > 0.0f)
    {
        const float fit = room / width;
        squash = std::max (minSquash, fit);
        size *= fit / squash;
    }
    const float anchor = align == dw::Align::left ? tl.x : align == dw::Align::right ? br.x : (tl.x + br.x) * 0.5f;
    const int first = ctx.dl->VtxBuffer.Size;
    dw::text (ctx, font, size, { tl.x, (tl.y + br.y - size) * 0.5f }, room, colour, str, align);
    for (int i = first; i < ctx.dl->VtxBuffer.Size; ++i)
        ctx.dl->VtxBuffer[i].pos.x = anchor + (ctx.dl->VtxBuffer[i].pos.x - anchor) * squash;
}

struct Box
{
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;

    Box() = default;
    Box (float bx, float by, float bw, float bh) : x (bx), y (by), w (bw), h (bh) {}
    explicit Box (const Rect& r)
        : x (static_cast<float> (r.x)), y (static_cast<float> (r.y)), w (static_cast<float> (r.w)), h (static_cast<float> (r.h)) {}

    float right() const noexcept { return x + w; }
    float bottom() const noexcept { return y + h; }
    float centreX() const noexcept { return x + w * 0.5f; }
    float centreY() const noexcept { return y + h * 0.5f; }
    Box reduced (float dx, float dy) const noexcept { return { x + dx, y + dy, std::max (0.0f, w - 2.0f * dx), std::max (0.0f, h - 2.0f * dy) }; }
    Box reduced (float d) const noexcept { return reduced (d, d); }
    Box removeFromTop (float amount) noexcept
    {
        const float taken = std::min (amount, h);
        const Box top { x, y, w, taken };
        y += taken; h -= taken;
        return top;
    }
    Box removeFromLeft (float amount) noexcept
    {
        const float taken = std::min (amount, w);
        const Box left { x, y, taken, h };
        x += taken; w -= taken;
        return left;
    }
    Box removeFromRight (float amount) noexcept
    {
        const float taken = std::min (amount, w);
        w -= taken;
        return { x + w, y, taken, h };
    }
    Box withSizeKeepingCentre (float nw, float nh) const noexcept
    {
        return { x + (w - nw) * 0.5f, y + (h - nh) * 0.5f, nw, nh };
    }
};

// Draws in strip-local design pixels.
struct Pen
{
    dw::Context& ctx;
    ImVec2 origin;
    float scale;

    ImVec2 at (float px, float py) const noexcept { return { origin.x + px * scale, origin.y + py * scale }; }
    ImVec2 tl (const Box& b) const noexcept { return at (b.x, b.y); }
    ImVec2 br (const Box& b) const noexcept { return at (b.right(), b.bottom()); }
    float s (float v) const noexcept { return v * scale; }
    ImDrawList* dl() const noexcept { return ctx.dl; }

    void fill (const Box& b, ImU32 colour, float rounding = 0.0f) const
    {
        dl()->AddRectFilled (tl (b), br (b), colour, s (rounding));
    }
    // Traces the box itself: the draw list would otherwise centre the stroke half a
    // pixel inside it.
    void stroke (const Box& b, ImU32 colour, float rounding, float thickness) const
    {
        const auto a = tl (b), z = br (b);
        dl()->AddRect ({ a.x - 0.5f, a.y - 0.5f }, { z.x + 0.5f, z.y + 0.5f }, colour, s (rounding), 0, s (thickness));
    }
    void gradient (const Box& b, bool vertical, ImU32 from, ImU32 to, float rounding = 0.0f) const
    {
        const int first = dl()->VtxBuffer.Size;
        fill (b, IM_COL32_WHITE, rounding);
        const auto a = tl (b), z = br (b);
        shade (dl(), first, vertical, vertical ? a.y : a.x, vertical ? z.y : z.x, from, to);
    }
    void disc (float cx, float cy, float radius, ImU32 colour) const
    {
        dl()->AddCircleFilled (at (cx, cy), s (radius), colour, 16);
    }
    void line (float x0, float y0, float x1, float y1, ImU32 colour, float thickness) const
    {
        dl()->AddLine (at (x0, y0), at (x1, y1), colour, s (thickness));
    }
    void text (ImFont* font, float size, const Box& b, ImU32 colour, const char* str, float minSquash,
               dw::Align align = dw::Align::centre) const
    {
        fitted (ctx, font, s (size), tl (b), br (b), colour, str, minSquash, align);
    }
};

template <typename Strip>
Pen penFor (Strip& strip)
{
    return { strip.ctx(), strip.frame.toWindow (static_cast<float> (strip.area.x), static_cast<float> (strip.area.y)),
             strip.frame.scale };
}

// The module rim round every face, whatever its mode, and on a full face the rule
// under its header.
void paintFrame (const Pen& pen, const Box& panel, bool compact)
{
    const auto& palette = imgui::consolePalette();
    pen.stroke (panel, palette.moduleRim, kCompactButtonRounding, 0.8f);
    if (compact) return;
    const auto inset = panel.reduced (6.0f, 0.0f);
    pen.fill ({ inset.x, std::floor (panel.y) + 17.0f, inset.w, 1.0f }, palette.moduleRule);
}

// The VCA face's two lamps, side by side in its footer row.
void paintJewels (const Pen& pen, const Box& footer, std::optional<bool> above)
{
    const auto ink = imgui::consolePalette().moduleInk;
    const auto jewel = [&] (Box cell, const char* mark, bool active, std::uint32_t on, std::uint32_t off)
    {
        cell = cell.withSizeKeepingCentre (cell.w, 18.0f);
        pen.text (pen.ctx.fonts->pillBold, 7.0f, cell.removeFromTop (8.0f), ink, mark, 0.55f);
        const float cx = cell.centreX(), cy = cell.centreY();
        pen.disc (cx, cy, 2.85f + 0.65f, rgba (0xff191b17));
        pen.disc (cx, cy, 2.85f, rgba (active ? on : off));
        if (active) pen.disc (cx - 0.6f, cy - 0.7f, 2.85f - 1.6f, rgba (0x8afff2cf));
    };
    auto over = footer;
    const auto below = over.removeFromLeft (std::floor (over.w / 2.0f));
    jewel (below, "BELOW", above == false, 0xffffd159, 0xff615132);
    jewel (over, "ABOVE", above == true, 0xffff5941, 0xff5b322b);
}

// The gain reduction ladder, under the controls: a row of lamps, each
// under its mark in dB, lighting from the right as the reduction grows. A lamp
// between two marks glows in proportion. A narrow face carries fewer lamps.
void paintReductionLadder (const Pen& pen, const Box& row, int tenths)
{
    static constexpr int kWide[] { 20, 17, 14, 12, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1 };
    static constexpr int kNarrow[] { 20, 14, 10, 8, 6, 5, 4, 3, 2, 1 };
    static constexpr int kTight[] { 20, 14, 10, 8, 6, 3, 1 };
    static constexpr int kWideCount = 14, kNarrowCount = 10, kTightCount = 7;
    static constexpr float kMarkHeight = 8.0f;
    if (row.w < 56.0f || row.h < kMarkHeight + 6.0f) return;

    const auto& theme = *pen.ctx.theme;
    auto* font = pen.ctx.fonts->pillBold;
    const bool wide = row.w >= 10.0f * static_cast<float> (kWideCount);
    const bool narrow = row.w < 70.0f;
    const int* marks = wide ? kWide : narrow ? kTight : kNarrow;
    const int count = wide ? kWideCount : narrow ? kTightCount : kNarrowCount;
    const float cell = row.w / static_cast<float> (count);
    const float reduction = static_cast<float> (tenths) / 10.0f;
    const float cy = row.y + kMarkHeight + (row.h - kMarkHeight) * 0.5f;
    for (int i = 0; i < count; ++i)
    {
        const int mark = marks[i];
        const int below = i + 1 < count ? marks[i + 1] : 0;
        const float cx = row.x + (static_cast<float> (i) + 0.5f) * cell;
        char text[8];
        std::snprintf (text, sizeof (text), "%d", mark);
        pen.text (font, 7.5f, { cx - cell * 0.5f + 1.5f, row.y, cell - 3.0f, kMarkHeight }, imgui::consolePalette().moduleInk, text, 0.6f);

        pen.disc (cx, cy, 4.0f, theme.ledRing);
        pen.disc (cx, cy, 3.1f, rgba (0xff3b4042));
        const float glow = std::clamp ((reduction - static_cast<float> (below)) / static_cast<float> (mark - below),
                                       0.0f, 1.0f);
        const ImU32 lit = mark <= 6 ? theme.meterLow : mark <= 10 ? theme.meterMid : theme.meterHigh;
        if (glow > 0.0f) pen.disc (cx, cy, 3.1f, dw::withAlpha (lit, glow));
    }
}

void drawReductionLadder (const Pen& pen, const Box& row, dw::GeometryStamp& unlit, bool bypassed, int tenths)
{
    if (! bypassed && tenths > 0)
    {
        paintReductionLadder (pen, row, tenths);
        return;
    }

    imgui::StampHash key;
    key.add (row.w).add (row.h).add (pen.scale).add (pen.ctx.fonts->pillBold)
       .add (pen.ctx.theme->ledRing).add (imgui::consolePalette().moduleInk)
       .add (pen.dl()->Flags).add (pen.dl()->_FringeScale);
    unlit.draw (pen.ctx, pen.tl (row), key.value, [&] (dw::Context& ctx, ImVec2 at)
    {
        paintReductionLadder ({ ctx, at, pen.scale }, { 0.0f, 0.0f, row.w, row.h }, 0);
    });
}

// One knob of a face: the caption above, the dial and the value under it.
struct Control
{
    const KnobCell* cell = nullptr;
    const char* name = "";       // the ConsoleSemantics id under comp.
    CompParamId param = CompParamId::Mix;
    const char* caption = "";
    bool primary = false;        // the threshold role: its reset leaves the compressor as it was
    bool learn = false;
    MidiBindingTarget learnTarget = MidiBindingTarget::TrackCompThresh;
};

// What one strip's face shows and where its writes go.
struct Face
{
    CompressorFace face = CompressorFace::bus;
    int mode = comp::kBusMode;
    CompStage stage = CompStage::Bus;
    Kind enabledKind = Kind::busCompEnabled, paramKind = Kind::busCompParam, resetKind = Kind::busCompReset;
    int index = 0;
    EditorKind editor = EditorKind::busComp;
    const CompParams* params = nullptr;
    bool enabled = false;
    bool channel = false;

    bool bypassed = true;
    int grTenths = 0;
    std::optional<bool> vcaAbove;

    Rect pill, area, header, keyArea;
    int labelX = 0; // the strip's headerLabelX
    int keySource = ChannelStripParams::kNoKeySource;
    bool keyListen = false;
    std::array<Control, 4> controls {};
    int controlCount = 0;
    const KnobCell* ratio = nullptr;
    CompParamId ratioParam = CompParamId::BusRatio;
    int ratioCount = 3;
    const char* ratioCaption = "RAT";
    const Rect* limit = nullptr;
    float captionSize = 8.5f;

    bool showsKey() const noexcept { return keySource != ChannelStripParams::kNoKeySource || keyListen; }
    // Channel and bus compressors take a sidechain; the master's does not.
    bool sidechain() const noexcept { return channel || editor == EditorKind::busComp; }
};

template <typename Strip>
dusk::MenuModel compMenuFor (Strip& strip, const Face& face)
{
    auto& frame = strip.frame;
    if (face.channel) return menus::channelCompMenu (frame.session, frame.controller, frame.services, face.index);
    if (face.editor == EditorKind::masterComp) return menus::masterCompMenu (frame.controller, frame.services);
    return menus::busCompMenu (frame.session, frame.controller, frame.services, face.index);
}

template <typename Strip>
void send (Strip& strip, Kind kind, int index, int sub, float amount)
{
    strip.frame.controller.submit (Command::setParameterOf ({ kind, index, sub }, amount));
}

// The sidechain badge: SC on a dark face, red with the source track's number while a
// track feeds the sidechain, outlined in white while SC Listen is on. A click opens
// the sidechain menu.
template <typename Strip>
void drawKeyBadge (Strip& strip, const Face& face, const Box& badge)
{
    auto& ctx = strip.ctx();
    const auto pen = penFor (strip);
    const bool keyed = face.keySource != ChannelStripParams::kNoKeySource;
    const auto text = keyed ? "SC" + std::to_string (face.keySource + 1) : std::string ("SC");
    const bool hovered = dw::hitArea (ctx, "##comp.key", pen.tl (badge), pen.br (badge));
    const bool live = strip.frame.interactive;
    if (live && strip.frame.showMenu
        && (ImGui::IsItemClicked (ImGuiMouseButton_Left) || (hovered && ImGui::IsMouseReleased (ImGuiMouseButton_Right))))
    {
        auto menu = menus::sidechainMenu (strip.frame.session, strip.frame.controller,
                                          face.channel ? console::Strip::channel : console::Strip::bus, face.index);
        menu.dropdown.anchorHeight = static_cast<int> (std::lround (badge.h));
        strip.menuShown = true;
        strip.frame.showMenu (std::move (menu), static_cast<float> (strip.area.x) + badge.x,
                              static_cast<float> (strip.area.y) + badge.y);
    }
    pen.fill (badge, keyed ? static_cast<ImU32> (imgui::consolePalette().armOn) : rgba (0xff2a2e2c), 3.0f);
    if (live && hovered) pen.fill (badge, rgba (0xffffffff, ImGui::IsItemActive() ? 0.22f : 0.12f), 3.0f);
    if (face.keyListen) pen.stroke (badge.reduced (0.5f), rgba (0xffffffff), 3.0f, 1.0f);
    else if (! keyed) pen.stroke (badge.reduced (0.5f), rgba (0xff5a625e), 3.0f, 1.0f);
    pen.text (ctx.fonts->pillBold, 7.5f, badge.reduced (1.0f, 0.0f), rgba (keyed ? 0xffffffff : 0xffa8b0ac), text.c_str(),
              0.55f);
    strip.note ("comp.key", { static_cast<int> (std::lround (badge.x)), static_cast<int> (std::lround (badge.y)),
                             static_cast<int> (std::lround (badge.w)), static_cast<int> (std::lround (badge.h)) });
}

// The label and dropdown shrink together until only the arrow fits legibly.
struct ModeHeader
{
    Box label, mode;
    float fit = 1.0f;
    bool named = true;
};

constexpr float kModeInset = 2.5f;
constexpr float kModeArrowCell = 9.0f;
constexpr float kModeNameSize = 8.5f;

ModeHeader layoutModeHeader (const Pen& pen, ImFont* font, const Box& space, float labelSize)
{
    static constexpr float kArrowOnly = 11.0f;
    // The name goes before it is squeezed further than this.
    static constexpr float kNamedFloor = 0.80f;
    const auto width = [&pen, font] (const char* text, float size)
    {
        return font != nullptr ? font->CalcTextSizeA (pen.s (size), FLT_MAX, 0.0f, text).x / pen.scale : 0.0f;
    };
    const float labelWidth = width ("COMP", labelSize);
    ModeHeader out;
    // The widest name, so the dropdown keeps its width from mode to mode.
    float gap = 4.0f;
    float modeWidth = kModeInset + width ("DIGITAL", kModeNameSize) + kModeArrowCell;
    out.named = (labelWidth + gap + modeWidth) * kNamedFloor <= space.w;
    if (! out.named)
    {
        gap = 3.0f;
        modeWidth = kArrowOnly;
    }
    const float need = labelWidth + gap + modeWidth;
    out.fit = need > 0.0f ? std::min (1.0f, space.w / need) : 1.0f;
    const float modeHeight = std::clamp (space.h - 4.0f, 1.0f, 12.0f);
    out.label = { space.x, space.y, labelWidth * out.fit, space.h };
    out.mode = { space.right() - modeWidth * out.fit, space.y + (space.h - modeHeight) * 0.5f, modeWidth * out.fit,
                 modeHeight };
    return out;
}

template <typename Strip>
void drawModeDropdown (Strip& strip, const Face& face, const ModeHeader& header, const Box& hit)
{
    auto& ctx = strip.ctx();
    const auto pen = penFor (strip);
    const auto& palette = imgui::consolePalette();
    const bool live = strip.frame.interactive;
    const auto clickFrom = pen.tl (hit);
    const auto clickTo = pen.br (hit);
    ++ctx.widgets;
    ImGui::SetCursorScreenPos (clickFrom);
    const bool clicked = ImGui::InvisibleButton ("##comp.mode", { clickTo.x - clickFrom.x, clickTo.y - clickFrom.y })
                      && ImGui::IsMouseReleased (ImGuiMouseButton_Left);
    const bool hovered = ImGui::IsItemHovered();
    if (live && hovered && ImGui::IsMouseReleased (ImGuiMouseButton_Right))
        strip.showMenu (compMenuFor (strip, face));

    const auto& box = header.mode;
    pen.fill (box, ctx.theme->fieldFill, 3.0f);
    if (live && hovered) pen.fill (box, rgba (0xffffffff, ImGui::IsItemActive() ? 0.22f : 0.12f), 3.0f);
    pen.stroke (box.reduced (0.5f), ctx.theme->pillBorder, 3.0f, 1.0f);
    const float arrowCell = header.named ? kModeArrowCell * header.fit : box.w;
    const float tipX = box.right() - arrowCell * 0.5f;
    const float wing = std::min (2.5f, arrowCell * 0.3f);
    ctx.dl->AddTriangleFilled (pen.at (tipX - wing, box.centreY() - wing * 0.6f), pen.at (tipX + wing, box.centreY() - wing * 0.6f),
                               pen.at (tipX, box.centreY() + wing * 0.8f), palette.moduleDimInk);
    if (header.named)
    {
        const float inset = kModeInset * header.fit;
        pen.text (ctx.fonts->pillBold, kModeNameSize,
                  { box.x + inset, box.y, std::max (1.0f, box.w - inset - arrowCell), box.h }, palette.moduleInk,
                  compFaceTitle (face.face), 0.55f);
    }
    const int picked = drawStripDropdown (strip.frame, console::Strip::channel, face.index, "comp.mode", pen.tl (box),
                                           pen.br (box), clicked, face.mode == comp::kDigitalMode ? 3 : face.mode,
                                           { "OPTO", "FET", "VCA", "DIGITAL" });
    if (picked >= 0)
        send (strip, Kind::compMode, face.index, 0, static_cast<float> (picked == 3 ? comp::kDigitalMode : picked));
    strip.note ("comp.mode", { static_cast<int> (std::lround (hit.x)), static_cast<int> (std::lround (hit.y)),
                              static_cast<int> (std::lround (hit.w)), static_cast<int> (std::lround (hit.h)) });
}

template <typename Strip>
void drawHeader (Strip& strip, const Face& face, bool pill)
{
    auto& ctx = strip.ctx();
    const auto pen = penFor (strip);
    const Rect r = pill ? face.pill.withHeight (kCompactCompHeaderHeight) : face.header;
    if (r.isEmpty()) return;
    const Box local (r);
    const auto bounds = local.reduced (0.75f);
    const bool live = strip.frame.interactive;
    const float labelPad = 3.0f;
    const float defaultIndicatorWidth = std::max (1.0f, std::round (local.w * 0.2f));
    const auto lampSize = [&local] (float cell)
    {
        return std::clamp (std::min (cell - 8.0f, local.h - 6.0f), 5.0f, 9.0f);
    };
    // The light stays centred in the default cell. A channel's light takes clicks only
    // to just past its rim, so the COMP label can sit close beside it.
    float indicatorWidth = defaultIndicatorWidth;
    if (face.channel)
        indicatorWidth = std::min (defaultIndicatorWidth,
                                   std::round (defaultIndicatorWidth * 0.5f + lampSize (defaultIndicatorWidth) * 0.5f + 2.0f));
    else if (face.editor == EditorKind::masterComp && ! pill)
        indicatorWidth = std::clamp (static_cast<float> (face.labelX) - local.x - labelPad, 1.0f, defaultIndicatorWidth);
    // The full face's sidechain badge takes the header's right end.
    const float keyCut = ! pill && face.sidechain() && ! face.keyArea.isEmpty()
        ? std::max (0.0f, local.right() - static_cast<float> (face.keyArea.x)) : 0.0f;
    const Box indicatorArea { local.x, local.y, indicatorWidth, local.h };
    const Box editorArea { local.x + indicatorWidth, local.y, local.w - indicatorWidth - keyCut, local.h };

    auto labelSpace = editorArea.reduced (labelPad, 0.0f);
    Box badge;
    const bool keyed = pill && face.showsKey();
    if (keyed)
    {
        const auto cell = labelSpace.removeFromRight (std::min (14.0f, labelSpace.w * 0.42f));
        badge = cell.withSizeKeepingCentre (cell.w, 10.0f);
        labelSpace.removeFromRight (2.0f);
    }

    auto* font = ctx.fonts->pillBold;
    const float labelSize = 10.5f;
    const float left = face.channel ? labelSpace.x : std::max (labelSpace.x, static_cast<float> (face.labelX));
    const float centre = static_cast<float> (strip.area.w) * 0.5f;
    const bool hasModes = face.channel && labelSpace.w >= 12.0f;
    const auto group = hasModes ? layoutModeHeader (pen, font, labelSpace, labelSize) : ModeHeader {};
    const float modeLeft = std::max (group.label.right(), group.mode.x - 2.0f);
    const Box modeHit { modeLeft, labelSpace.y, group.mode.right() + 2.0f - modeLeft, labelSpace.h };
    const Box editorHit = hasModes ? Box { editorArea.x, editorArea.y, std::max (1.0f, modeHit.x - editorArea.x), editorArea.h }
                                   : editorArea;

    const auto half = [&] (const char* id, const Box& area)
    {
        dw::hitArea (ctx, id, pen.tl (area), pen.br (area));
        const bool clicked = live && ImGui::IsItemClicked (ImGuiMouseButton_Left);
        const bool menu = live && ImGui::IsItemHovered() && ImGui::IsMouseReleased (ImGuiMouseButton_Right);
        const float alpha = ImGui::IsItemActive() ? 0.18f : ImGui::IsItemHovered() ? 0.09f : 0.0f;
        if (live && alpha > 0.0f)
        {
            ctx.dl->PushClipRect (pen.tl (area), pen.br (area), true);
            pen.fill (bounds, rgba (0xffffffff, alpha), pill ? kCompactButtonRounding : 4.0f);
            ctx.dl->PopClipRect();
        }
        if (menu) strip.showMenu (compMenuFor (strip, face));
        return clicked;
    };
    if (half ("##comp.enabled", indicatorArea))
        send (strip, face.enabledKind, face.index, 0, face.enabled ? 0.0f : 1.0f);
    if (half ("##comp.editor", editorHit) && strip.frame.services.toggleEditor)
        strip.frame.services.toggleEditor ({ face.editor, face.index });

    const float size = lampSize (face.channel ? defaultIndicatorWidth : indicatorWidth);
    const float cx = indicatorArea.centreX() + (defaultIndicatorWidth - indicatorWidth) * 0.5f;
    const float cy = indicatorArea.centreY();
    pen.disc (cx, cy, size * 0.5f + 1.0f, rgba (0xff09090b));
    if (face.enabled)
    {
        const ImU32 on = ctx.theme->lampOn;
        pen.disc (cx, cy, size * 0.5f, on);
        pen.disc (cx - size * 0.1f, cy - size * 0.1f, size * 0.5f - size * 0.32f, dw::withAlpha (dw::brighter (on, 0.8f), 0.55f));
    }
    else
    {
        pen.disc (cx, cy, size * 0.5f, rgba (0xff29292e));
        ctx.dl->AddCircle (pen.at (cx, cy), pen.s (size * 0.5f - 0.5f), rgba (0xff66666e), 16, pen.s (1.0f));
    }

    if (keyed) drawKeyBadge (strip, face, badge);

    const ImU32 ink = imgui::consolePalette().moduleInk;
    if (hasModes)
    {
        pen.text (font, labelSize, group.label, ink, "COMP", 0.75f);
        drawModeDropdown (strip, face, group, modeHit);
    }
    else
    {
        headerLegend (ctx, font, pen.s (labelSize), pen.at (left, 0.0f).x, pen.at (centre, 0.0f).x,
                      pen.at (0.0f, labelSpace.y).y, pen.at (0.0f, labelSpace.bottom()).y, pen.s (labelSpace.right() - left),
                      ink, "COMP");
    }

    const int editorLeft = r.x + static_cast<int> (indicatorWidth);
    const int editorRight = hasModes ? static_cast<int> (std::lround (modeHit.x))
                                     : r.right() - static_cast<int> (std::lround (keyCut));
    strip.note ("comp.enabled", Rect { r.x, r.y, static_cast<int> (indicatorWidth), r.h });
    strip.note ("comp.editor", Rect { editorLeft, r.y, std::max (1, editorRight - editorLeft), r.h });
}

struct EntryTarget
{
    const valuetext::CompText* source;
    CompStage stage;
    CompParamId id;
};

bool parseComp (const char* text, float& value, void* user)
{
    const auto& target = *static_cast<const EntryTarget*> (user);
    const auto parsed = valuetext::compFromText (*target.source, target.stage, target.id, text);
    if (! parsed) return false;
    value = clampCompParam (target.id, *parsed);
    return true;
}

template <typename Strip>
void drawCaption (Strip& strip, const Face& face, const Control& control)
{
    const auto pen = penFor (strip);
    const auto ink = imgui::consolePalette().moduleInk;
    auto* font = strip.ctx().fonts->pillBold;
    const auto label = Box (control.cell->label).reduced (1.0f, 0.0f);
    pen.text (font, face.captionSize, label, ink, control.caption, 0.55f);
}

template <typename Strip>
void drawControl (Strip& strip, const Face& face, const Control& control)
{
    if (control.cell == nullptr || control.cell->knob.isEmpty()) return;
    auto& ctx = strip.ctx();
    const auto pen = penFor (strip);
    const bool live = strip.frame.interactive;
    drawCaption (strip, face, control);

    const Box cell (control.cell->knob);
    // JUCE's dial fills its bounds less 2 px; DAF's dome sits 2 px inside the radius.
    const float radius = std::min (cell.w, static_cast<float> (kCompDialHeight)) * 0.5f;
    const auto& spec = compParamSpec (control.param);
    const float value = face.params->get (control.param);
    auto range = dw::Range (spec.hostMin, spec.hostMax);
    if (spec.integer) range = range.withInterval (1.0f);
    dw::KnobStyle style;
    style.fill = imgui::consolePalette().moduleKnob;
    const std::string id = std::string ("##comp.") + control.name;
    const auto r = dw::knob (ctx, id.c_str(), pen.at (cell.centreX(), cell.y + kCompDialHeight * 0.5f),
                             pen.s (std::max (6.0f, radius)), value, range, spec.hostDefault, style);
    if (live && r.reset && control.primary)
        send (strip, face.resetKind, face.index, static_cast<int> (control.param), 1.0f);
    else if (live && r.changed)
        send (strip, face.paramKind, face.index, static_cast<int> (control.param), r.value);
    if (live && r.rightClicked)
    {
        if (control.learn)
            strip.showMenu (menus::learnMenu (strip.frame.session, control.learnTarget, face.index));
        else
            strip.menuShown = true; // no learn here, and the press is not the body's
    }

    const auto& services = strip.frame.services;
    const auto text = valuetext::comp (services.compText, face.stage, control.param, value);
    EntryTarget target { &services.compText, face.stage, control.param };
    dw::ValueCodec codec;
    codec.parse = parseComp;
    codec.user = &target;
    auto entryCtx = ctx;
    if (! live) entryCtx.entry = nullptr;
    dw::ValueEntryStyle entryStyle;
    entryStyle.fontSize = 10.5f;
    entryStyle.minFit = 0.45f;
    entryStyle.colour = imgui::consolePalette().moduleInk;
    const Box readout { cell.x, cell.y + kCompDialHeight, cell.w, static_cast<float> (kCompCaptionHeight) };
    const std::string entryId = id + ".value";
    const auto typed = dw::valueEntry (entryCtx, entryId.c_str(), pen.tl (readout), pen.br (readout), value, text.c_str(),
                                       codec, entryStyle);
    if (live && typed.committed)
        send (strip, face.paramKind, face.index, static_cast<int> (control.param), typed.value);

    Rect noted = control.cell->knob;
    noted.y = control.cell->label.y;
    noted.h = control.cell->knob.bottom() - noted.y;
    strip.note (std::string ("comp.") + control.name, noted);
}

template <typename Strip>
void drawRatio (Strip& strip, const Face& face, const char* name)
{
    if (face.ratio == nullptr || face.ratio->knob.isEmpty()) return;
    auto& ctx = strip.ctx();
    const auto pen = penFor (strip);
    pen.text (ctx.fonts->pillBold, face.captionSize, Box (face.ratio->label).reduced (1.0f, 0.0f), imgui::consolePalette().moduleInk,
              face.ratioCaption, 0.55f, dw::Align::left);

    static constexpr const char* kFet[] { "4:1", "8:1", "12:1", "20:1", "ALL" };
    static constexpr const char* kFetCompact[] { "4", "8", "12", "20", "ALL" };
    static constexpr const char* kBus[] { "2:1", "4:1", "10:1" };
    auto ratioBounds = face.ratio->knob;
    const auto bank = Box (ratioBounds).reduced (2.0f, 1.0f);
    const int count = face.ratioCount;
    const float cellWidth = bank.w / static_cast<float> (count);
    const int selected = static_cast<int> (std::lround (face.params->get (face.ratioParam)));
    for (int i = 0; i < count; ++i)
    {
        const bool on = selected == i;
        const auto keycap = Box { bank.x + static_cast<float> (i) * cellWidth, bank.y, cellWidth, bank.h }.reduced (0.6f, 0.5f);
        pen.fill (keycap, rgba (on ? 0xffe7dfc4 : 0xff353b34), 0.8f);
        const char* caption = count == 3 ? kBus[i] : cellWidth < 20.0f ? kFetCompact[i] : kFet[i];
        pen.text (ctx.fonts->pillBold, 8.5f, keycap, rgba (on ? 0xff242720 : 0xfff0ecde), caption, 0.55f);
    }

    const std::string id = std::string ("##comp.") + name;
    dw::hitArea (ctx, id.c_str(), pen.tl (bank), pen.br (bank));
    if (strip.frame.interactive)
    {
        if (ImGui::IsItemClicked (ImGuiMouseButton_Left) && bank.w > 0.0f)
        {
            const float x = strip.frame.pointer().x - static_cast<float> (strip.area.x);
            const int pick = std::clamp (static_cast<int> ((x - bank.x) / bank.w * static_cast<float> (count)), 0, count - 1);
            if (pick != selected)
                send (strip, face.paramKind, face.index, static_cast<int> (face.ratioParam), static_cast<float> (pick));
        }
        if (ImGui::IsItemHovered() && ImGui::IsMouseReleased (ImGuiMouseButton_Right)) strip.menuShown = true;
    }
    strip.note (std::string ("comp.") + name, ratioBounds);
}

template <typename Strip>
void drawLimit (Strip& strip, const Face& face)
{
    if (face.limit == nullptr || face.limit->isEmpty()) return;
    auto& ctx = strip.ctx();
    const auto pen = penFor (strip);
    const Box bounds (*face.limit);
    const bool limit = face.params->get (CompParamId::OptoLimit) > 0.5f;
    dw::hitArea (ctx, "##comp.limit", pen.tl (bounds), pen.br (bounds));
    const bool live = strip.frame.interactive;
    const bool down = live && ImGui::IsItemActive();
    const bool over = live && ImGui::IsItemHovered();
    if (live && ImGui::IsItemClicked (ImGuiMouseButton_Left))
        send (strip, Kind::compParam, face.index, static_cast<int> (CompParamId::OptoLimit), limit ? 0.0f : 1.0f);

    const auto slot = bounds.withSizeKeepingCentre (32.0f, 11.0f);
    pen.fill (slot, rgba (0xff343737), 2.0f);
    pen.stroke (slot.reduced (0.4f), rgba (0xff62665f), 1.6f, 0.8f);
    const auto travel = slot.reduced (2.0f);
    const Box cap = limit ? Box { travel.centreX(), travel.y, travel.w * 0.5f, travel.h }
                          : Box { travel.x, travel.y, travel.w * 0.5f, travel.h };
    pen.gradient (cap, true, rgba (down ? 0xffbebfb4 : over ? 0xfff4f4e9 : 0xffdfdfd2), rgba (0xff9b9d92), 1.0f);

    const float slotLeft = std::round (slot.x), slotRight = std::round (slot.right());
    const auto legend = [&] (const char* str, const Box& area, bool selectedSide)
    {
        pen.text (ctx.fonts->pillBold, 8.5f, area.reduced (2.0f, 0.0f), selectedSide ? imgui::consolePalette().moduleInk : imgui::consolePalette().moduleDimInk, str, 0.6f);
    };
    legend ("COMPRESS", { bounds.x, bounds.y, slotLeft - bounds.x, bounds.h }, ! limit);
    legend ("LIMIT", { slotRight, bounds.y, bounds.right() - slotRight, bounds.h }, limit);
    strip.note ("comp.limit", *face.limit);
}

template <typename Strip>
void drawFace (Strip& strip, const Face& face, dw::GeometryStamp& unlitLadder)
{
    const bool compact = face.area.isEmpty();
    if (compact)
    {
        if (face.pill.isEmpty()) return;
        const auto pen = penFor (strip);
        const auto ladder = face.pill.reduced (kCompBarInsetX, 0)
            .withY (face.pill.y + kCompactCompHeaderHeight).withHeight (kCompBarHeight);
        paintFrame (pen, Box (face.pill).reduced (0.75f), true);
        drawReductionLadder (pen, Box (ladder), unlitLadder, face.bypassed, face.grTenths);
        drawHeader (strip, face, true);
        strip.note ("comp", face.pill);
        strip.note ("gr", ladder);
    }
    else
    {
        const auto pen = penFor (strip);
        const auto panel = Box (face.area).reduced (0.5f);
        paintFrame (pen, panel, false);
        if (face.face == CompressorFace::vca)
            paintJewels (pen, Box (compFooterBounds (face.area)), face.vcaAbove);
        drawReductionLadder (pen, Box (compBarBounds (face.area)), unlitLadder, face.bypassed, face.grTenths);
        drawHeader (strip, face, false);
        for (int i = 0; i < face.controlCount; ++i)
            drawControl (strip, face, face.controls[(std::size_t) i]);
        drawRatio (strip, face, face.channel ? "fetRatio" : "ratio");
        drawLimit (strip, face);
        if (face.sidechain() && ! face.keyArea.isEmpty())
            drawKeyBadge (strip, face, Box (face.keyArea));
        strip.note ("comp", face.area);
        strip.note ("gr", compBarBounds (face.area));
    }
}

void foldFace (imgui::StampHash& hash, const CompParams& params, int mode, bool enabled)
{
    hash.add (enabled).add (mode);
    for (const auto role : { comp::Role::Threshold, comp::Role::Makeup, comp::Role::Ratio, comp::Role::Attack,
                             comp::Role::Release })
    {
        const auto p = comp::roleParam (mode, role);
        if (p.exists) hash.add (params.get (p.id));
    }
    if (mode == comp::kOptoMode) hash.add (params.get (CompParamId::OptoLimit));
}

void foldDisplay (imgui::StampHash& hash, bool bypassed, int tenths)
{
    hash.add (bypassed).add (tenths);
}

Face outputFace (const CompParams& params, bool enabled, const OutputDisplay& shown, int index)
{
    Face face;
    face.index = index;
    face.params = &params;
    face.enabled = enabled;
    face.bypassed = shown.compBypassed;
    face.grTenths = shown.grTenths;
    return face;
}

template <typename Layout>
void outputControls (Face& face, const Layout& layout)
{
    face.pill = layout.compCompactPill;
    face.area = layout.compArea;
    face.header = layout.compHeader;
    face.keyArea = layout.compKey;
    face.labelX = layout.headerLabelX;
    face.controls[0] = { &layout.threshold, "threshold", CompParamId::BusThreshold, "THRESH", true };
    face.controls[1] = { &layout.attack, "attack", CompParamId::BusAttack, "ATK" };
    face.controls[2] = { &layout.release, "release", CompParamId::BusRelease, "REL" };
    face.controls[3] = { &layout.makeup, "makeup", CompParamId::BusMakeup, "MAK" };
    face.controlCount = 4;
    face.ratio = &layout.ratio;
}
} // namespace

void CompSection::draw (StripContext& strip)
{
    const auto& layout = strip.layout;
    const auto& source = strip.frame.session.track (strip.track).strip;
    const auto& shown = strip.frame.model.channel (strip.track);

    Face face;
    face.face = shown.compFace;
    face.mode = static_cast<int> (shown.compFace);
    face.stage = CompStage::Strip;
    face.enabledKind = Kind::compEnabled;
    face.paramKind = Kind::compParam;
    face.resetKind = Kind::compReset;
    face.index = strip.track;
    face.editor = EditorKind::channelComp;
    face.params = &source.comp;
    face.enabled = source.compEnabled.load (kRelaxed);
    face.channel = true;
    face.bypassed = shown.compBypassed;
    face.grTenths = shown.grTenths;
    face.vcaAbove = shown.vcaAboveThreshold;
    face.keySource = source.compKeySource.load (kRelaxed);
    face.keyListen = source.compKeyListen.load (kRelaxed);
    face.pill = layout.compCompactPill;
    face.area = layout.compArea;
    face.header = layout.compHeader;
    face.captionSize = 9.0f;
    face.keyArea = layout.compKey;
    face.labelX = layout.headerLabelX;

    const bool narrow = layout.narrowCaptions;
    const auto thresh = MidiBindingTarget::TrackCompThresh;
    const auto makeup = MidiBindingTarget::TrackCompMakeup;
    if (face.mode == comp::kOptoMode)
    {
        face.controls[0] = { &layout.compPrimary, "peakReduction", CompParamId::OptoPeakReduction, "REDUCTION", true, true, thresh };
        face.controls[1] = { &layout.optoGain, "optoGain", CompParamId::OptoGain, "GAIN", false, true, makeup };
        face.controlCount = 2;
        face.limit = &layout.optoLimit;
    }
    else if (face.mode == comp::kFetMode)
    {
        face.controls[0] = { &layout.compPrimary, "fetInput", CompParamId::FetInput, narrow ? "IN" : "INPUT", true, true, thresh };
        face.controls[1] = { &layout.fetAttack, "fetAttack", CompParamId::FetAttack, narrow ? "ATK" : "ATTACK" };
        face.controls[2] = { &layout.fetRelease, "fetRelease", CompParamId::FetRelease, narrow ? "REL" : "RELEASE" };
        face.controls[3] = { &layout.fetOutput, "fetOutput", CompParamId::FetOutput, narrow ? "OUT" : "OUTPUT", false, true, makeup };
        face.controlCount = 4;
        face.ratio = &layout.fetRatio;
        face.ratioParam = CompParamId::FetRatio;
        face.ratioCount = 5;
        face.ratioCaption = "RATIO";
    }
    else if (face.mode == comp::kDigitalMode)
    {
        face.controls[0] = { &layout.compPrimary, "digitalThreshold", CompParamId::DigitalThreshold, "THRESH", true, true, thresh };
        face.controls[1] = { &layout.vcaRatio, "digitalRatio", CompParamId::DigitalRatio, "RATIO" };
        face.controls[2] = { &layout.vcaOutput, "digitalOutput", CompParamId::DigitalOutput, narrow ? "OUT" : "OUTPUT", false, true, makeup };
        face.controlCount = 3;
    }
    else
    {
        face.controls[0] = { &layout.compPrimary, "vcaThreshold", CompParamId::VcaThreshold, "THRESH", true, true, thresh };
        face.controls[1] = { &layout.vcaRatio, "vcaCompression", CompParamId::VcaCompression, narrow ? "COMP" : "COMPRESSION" };
        face.controls[2] = { &layout.vcaOutput, "vcaOutput", CompParamId::VcaOutput, narrow ? "OUT" : "OUTPUT", false, true, makeup };
        face.controlCount = 3;
    }
    drawFace (strip, face, unlitLadder);
}

void CompSection::stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model, int track) const
{
    const auto& source = session.track (track).strip;
    const auto& shown = model.channel (track);
    foldFace (hash, source.comp, static_cast<int> (shown.compFace), source.compEnabled.load (kRelaxed));
    hash.add (source.compKeySource.load (kRelaxed)).add (source.compKeyListen.load (kRelaxed));
    foldDisplay (hash, shown.compBypassed, shown.grTenths);
    if (! model.compact())
        hash.add (shown.vcaAboveThreshold.has_value()).add (shown.vcaAboveThreshold.value_or (false));
}

void BusCompSection::draw (BusContext& bus)
{
    const auto& strip = bus.frame.session.bus (bus.bus).strip;
    auto face = outputFace (strip.comp, strip.compEnabled.load (kRelaxed), bus.frame.model.bus (bus.bus), bus.bus);
    face.keySource = strip.compKeySource.load (kRelaxed);
    face.keyListen = strip.compKeyListen.load (kRelaxed);
    outputControls (face, bus.layout);
    drawFace (bus, face, unlitLadder);
}

void BusCompSection::stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model, int bus) const
{
    const auto& strip = session.bus (bus).strip;
    const auto& shown = model.bus (bus);
    foldFace (hash, strip.comp, comp::kBusMode, strip.compEnabled.load (kRelaxed));
    hash.add (strip.compKeySource.load (kRelaxed)).add (strip.compKeyListen.load (kRelaxed));
    foldDisplay (hash, shown.compBypassed, shown.grTenths);
}

void MasterCompSection::draw (MasterContext& master)
{
    const auto& params = master.frame.session.master();
    auto face = outputFace (params.comp, params.compEnabled.load (kRelaxed), master.frame.model.master(), 0);
    face.enabledKind = Kind::masterCompEnabled;
    face.paramKind = Kind::masterCompParam;
    face.resetKind = Kind::masterCompReset;
    face.editor = EditorKind::masterComp;
    face.captionSize = 10.5f;
    outputControls (face, master.layout);
    drawFace (master, face, unlitLadder);
}

void MasterCompSection::stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model,
                               const ConsoleController&) const
{
    const auto& params = session.master();
    const auto& shown = model.master();
    foldFace (hash, params.comp, comp::kBusMode, params.compEnabled.load (kRelaxed));
    foldDisplay (hash, shown.compBypassed, shown.grTenths);
}
} // namespace duskstudio::console
