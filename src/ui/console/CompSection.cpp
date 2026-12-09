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

namespace duskstudio::console
{
namespace
{
namespace dw = DuskWidgets;
using Kind = Parameter::Kind;
constexpr auto kRelaxed = std::memory_order_relaxed;

constexpr std::uint32_t kCompGold = 0xffd09060;
constexpr std::uint32_t kHfRed = 0xffc44444;
constexpr std::uint32_t kGrCaption = 0xff909098;
// JUCE's fitted text narrows a line to this before it shrinks it.
constexpr float kDefaultSquash = 0.7f;

ImU32 rgba (std::uint32_t argb, float alpha = 1.0f)
{
    const auto a = static_cast<int> (std::lround (static_cast<float> (argb >> 24) * std::clamp (alpha, 0.0f, 1.0f)));
    return IM_COL32 ((argb >> 16) & 255, (argb >> 8) & 255, argb & 255, a);
}

// The colour at `brightness` times its HSB brightness, which scales each channel.
ImU32 dimmed (std::uint32_t argb, float brightness)
{
    const auto channel = [brightness] (std::uint32_t v)
    {
        return static_cast<int> (std::lround (static_cast<float> (v & 255) * brightness));
    };
    return IM_COL32 (channel (argb >> 16), channel (argb >> 8), channel (argb), static_cast<int> (argb >> 24));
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

void screw (const Pen& pen, float x, float y)
{
    pen.disc (x, y, 2.0f, rgba (0xff484c45));
    pen.disc (x, y, 1.5f, rgba (0xffa6aaa1));
    pen.line (x - 0.9f, y + 0.9f, x + 0.9f, y - 0.9f, rgba (0xff4e514a), 0.7f);
}

void paintCoat (const Pen& pen, const Box& panel, CompressorFace face, bool compact)
{
    const auto colours = compFaceColours (face);
    pen.gradient (panel, true, rgba (colours.top), rgba (colours.bottom), 2.0f);

    if (! compact && (face == CompressorFace::opto || face == CompressorFace::fet))
    {
        const int step = face == CompressorFace::opto ? 2 : 4;
        const int first = static_cast<int> (panel.y) + step;
        const int count = std::max (0, (static_cast<int> (panel.bottom()) - first + step - 1) / step);
        // One reservation for every line: a face draws about a hundred on each strip.
        auto* dl = pen.dl();
        dl->PrimReserve (count * 6, count * 4);
        for (int i = 0, y = first; i < count; ++i, y += step)
            dl->PrimRect (pen.tl ({ panel.x + 2.0f, static_cast<float> (y), panel.w - 4.0f, 1.0f }),
                          pen.br ({ panel.x + 2.0f, static_cast<float> (y), panel.w - 4.0f, 1.0f }),
                          rgba (y % (step * 2) == 0 ? 0x13ffffff : 0x14000000));
    }

    if (face == CompressorFace::vca)
    {
        const float sideWidth = compact ? 3.0f : 5.0f;
        for (const float side : { panel.x, panel.right() - sideWidth })
        {
            pen.gradient ({ side, panel.y, sideWidth, panel.h }, false, rgba (0xffb17a47), rgba (0xff593923));
            pen.fill ({ side + sideWidth * 0.38f, panel.y + 1.0f, 0.7f, panel.h - 2.0f }, rgba (0xff774a2d));
        }
        const float railWidth = panel.w - 2.0f * sideWidth;
        pen.fill ({ panel.x + sideWidth, panel.y + 0.5f, railWidth, 1.2f }, rgba (0xffc2c3b7));
        pen.fill ({ panel.x + sideWidth, panel.bottom() - 1.7f, railWidth, 1.2f }, rgba (0xffc2c3b7));
    }
    else
    {
        pen.stroke (panel, rgba (colours.rim), 2.0f, 0.9f);
    }

    if (compact) return;
    const auto inset = panel.reduced (6.0f, 0.0f);
    pen.fill ({ inset.x, std::floor (panel.y) + 17.0f, inset.w, 1.0f },
              rgba (face == CompressorFace::opto ? 0xff81857c : 0xff696d61));
    if (face == CompressorFace::opto)
    {
        for (const float x : { inset.x, inset.right() })
        {
            screw (pen, x, panel.y + 24.0f);
            screw (pen, x, panel.bottom() - 6.0f);
        }
    }
    else if (face == CompressorFace::bus)
    {
        pen.stroke (panel.reduced (3.0f), rgba (0xffabb3a4, 0.55f), 1.5f, 0.8f);
    }
}

void paintNeedleMeter (const Pen& pen, const Box& bezel, CompressorFace face, bool bypassed, int needleStep)
{
    if (bezel.w < 26.0f || bezel.h < 20.0f) return;
    const auto colours = compFaceColours (face);
    const auto glass = bezel.reduced (2.5f);
    const ImVec2 pivot { glass.centreX(), glass.bottom() - 3.2f };
    const float halfSweep = compressorNeedleHalfSweep (face) * 0.01745329252f;
    const float spread = glass.w * 0.39f / std::sin (halfSweep);
    const float height = std::max (1.0f, glass.h - 15.0f);
    const auto point = [pivot, spread, height, halfSweep] (float fraction, float radius)
    {
        const float angle = (2.0f * fraction - 1.0f) * halfSweep;
        return ImVec2 { pivot.x + std::sin (angle) * spread * radius, pivot.y - std::cos (angle) * height * radius };
    };

    // Everything but the needle is the same frame after frame for a face of one size:
    // recorded once and copied after that.
    static std::array<dw::GeometryStamp, 16> stamps;
    static std::size_t next = 0;
    const auto origin = pen.at (bezel.x, bezel.y);
    const auto key = dw::GeometryStamp::keyOf ({ static_cast<float> (face), bypassed ? 1.0f : 0.0f, bezel.w, bezel.h,
                                                 pen.scale });
    auto* stamp = &stamps[next];
    for (auto& candidate : stamps)
        if (candidate.holds (pen.ctx, origin, key)) stamp = &candidate;
    if (! stamp->holds (pen.ctx, origin, key)) next = (next + 1) % stamps.size();
    stamp->draw (pen.ctx, origin, key, [&] (dw::Context& recording, ImVec2 at)
    {
        const Pen plate { recording, { at.x - bezel.x * pen.scale, at.y - bezel.y * pen.scale }, pen.scale };
        plate.fill (bezel, rgba (0xff151713), 2.0f);
        plate.stroke (bezel.reduced (0.5f), rgba (face == CompressorFace::opto ? 0xff56564d : 0xff717467), 1.8f, 0.9f);

        const float light = bypassed ? 0.82f : 1.0f;
        plate.gradient (glass, true, dimmed (colours.glassTop, light), dimmed (colours.glassBottom, light), 1.0f);
        plate.stroke (glass.reduced (0.45f), rgba (0x45473622), 0.8f, 0.7f);

        const ImU32 scaleColour = rgba (colours.scale);
        auto previous = point (0.0f, 1.0f);
        for (int i = 1; i <= 20; ++i)
        {
            const auto p = point (static_cast<float> (i) / 20.0f, 1.0f);
            plate.line (previous.x, previous.y, p.x, p.y, scaleColour, 0.7f);
            previous = p;
        }

        const float tickFont = std::clamp (glass.w * 0.085f, 5.0f, 7.0f);
        const auto tick = [&] (float db, const char* caption)
        {
            const auto p = point (compressorNeedlePosition (face, db), 1.0f);
            const float length = caption != nullptr ? 3.1f : 1.7f;
            plate.line (p.x, p.y, p.x, p.y - length, scaleColour, 0.7f);
            if (caption != nullptr)
                plate.text (plate.ctx.fonts->pillBold, tickFont, { p.x - 5.5f, p.y - 10.0f, 11.0f, 7.0f }, scaleColour,
                            caption, kDefaultSquash);
        };
        if (face == CompressorFace::bus)
        {
            tick (0, "0"); tick (4, "4"); tick (8, "8"); tick (12, "12"); tick (16, "16"); tick (20, "20");
        }
        else if (face == CompressorFace::vca)
        {
            tick (-40, "-40"); tick (-30, nullptr); tick (-20, "-20"); tick (-10, nullptr);
            tick (0, "0"); tick (10, nullptr); tick (20, "+20");
        }
        else
        {
            tick (-20, "-20"); tick (-10, nullptr); tick (-5, "-5"); tick (-3, nullptr);
            tick (0, "0"); tick (1, nullptr); tick (3, "+3");
        }

        plate.text (plate.ctx.fonts->pillBold, 7.0f, { glass.x, pivot.y - 9.5f, glass.w, 7.0f },
                    rgba (colours.scale, 0.82f), "GR", kDefaultSquash);
    });

    const auto needle = point (static_cast<float> (needleStep) / kCompNeedleSteps, 0.93f);
    pen.line (pivot.x, pivot.y, needle.x, needle.y, rgba (colours.needle), 1.1f);
    pen.disc (pivot.x, pivot.y, 1.3f, rgba (colours.needle));
}

void paintJewels (const Pen& pen, const Box& plate, const Box& meter, const Box& footer, std::optional<bool> above)
{
    const auto ink = rgba (compFaceColours (CompressorFace::vca).ink);
    const auto jewel = [&] (Box cell, const char* mark, bool active, std::uint32_t on, std::uint32_t off)
    {
        cell = cell.withSizeKeepingCentre (cell.w, 18.0f);
        pen.text (pen.ctx.fonts->pillBold, 7.0f, cell.removeFromTop (8.0f), ink, mark, 0.55f);
        const float cx = cell.centreX(), cy = cell.centreY();
        pen.disc (cx, cy, 2.85f + 0.65f, rgba (0xff191b17));
        pen.disc (cx, cy, 2.85f, rgba (active ? on : off));
        if (active) pen.disc (cx - 0.6f, cy - 0.7f, 2.85f - 1.6f, rgba (0x8afff2cf));
    };
    const Box row { plate.x + 5.0f, meter.y, plate.w - 10.0f, meter.h };
    Box below { row.x, row.y, std::floor (meter.x) - 2.0f - row.x, row.h };
    Box over { std::ceil (meter.right()) + 2.0f, row.y, 0.0f, row.h };
    over.w = row.right() - over.x;
    if (std::min (below.w, over.w) < 17.0f)
    {
        over = footer;
        below = over.removeFromLeft (std::floor (over.w / 2.0f));
    }
    jewel (below, "BELOW", above == false, 0xffffd159, 0xff615132);
    jewel (over, "ABOVE", above == true, 0xffff5941, 0xff5b322b);
}

void paintDigitalMeter (const Pen& pen, const Box& meter, bool bypassed, int tenths)
{
    if (meter.w < 14.0f || meter.h < 10.0f) return;
    pen.fill (meter, rgba (0xff1a201a), 1.6f);
    pen.stroke (meter, rgba (0xff6a7567), 1.6f, 0.7f);

    const int amount = bypassed ? 0 : tenths;
    auto inside = meter.reduced (2.0f, 2.0f);
    auto digits = inside.removeFromTop (inside.h - 3.0f);
    const auto colour = rgba (bypassed ? 0xffa5ada2 : 0xfff6f3e5);
    auto* font = pen.ctx.fonts->pillBold;
    if (digits.w >= 38.0f)
        pen.text (font, 8.0f, digits.removeFromLeft (12.0f), colour, "GR", kDefaultSquash, dw::Align::left);
    char reading[24];
    std::snprintf (reading, sizeof (reading), "%.1f dB", static_cast<double> (amount) / 10.0);
    pen.text (font, 8.0f, digits, colour, reading, digits.w < 25.0f ? 0.6f : kDefaultSquash, dw::Align::right);

    static constexpr int kSegments = 6;
    const float width = inside.w / static_cast<float> (kSegments);
    const float progress = std::min (1.0f, static_cast<float> (amount) / 200.0f);
    for (int segment = 0; segment < kSegments; ++segment)
    {
        const auto part = inside.removeFromLeft (width);
        const Box cap { part.x, part.y, width - 0.7f, part.h };
        pen.fill (cap, rgba (0xff4c554a));
        const float lit = std::clamp (progress * kSegments - static_cast<float> (segment), 0.0f, 1.0f);
        if (lit > 0.0f) pen.fill ({ cap.x, cap.y, cap.w * lit, cap.h }, rgba (0xffefc574));
    }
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
    int grTenths = 0, needleStep = 0;
    float columnGrDb = 0.0f;
    std::optional<bool> vcaAbove;

    Rect pill, area, header, meter, keyArea;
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
    // The Opto face's PEAK REDUCTION caption on two lines, and how far it narrows.
    bool wraps = false;
    float wrapSquash = 1.0f;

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
    if (live && (ImGui::IsItemClicked (ImGuiMouseButton_Left) || (hovered && ImGui::IsMouseReleased (ImGuiMouseButton_Right))))
        strip.showMenu (menus::sidechainMenu (strip.frame.session, strip.frame.controller,
                                              face.channel ? console::Strip::channel : console::Strip::bus, face.index));
    pen.fill (badge, keyed ? static_cast<ImU32> (imgui::consolePalette().armOn) : rgba (0xff2a2e2c), 3.0f);
    if (live && hovered) pen.fill (badge, rgba (0xffffffff, ImGui::IsItemActive() ? 0.22f : 0.12f), 3.0f);
    if (face.keyListen) pen.stroke (badge.reduced (0.5f), rgba (0xffffffff), 3.0f, 1.0f);
    else if (! keyed) pen.stroke (badge.reduced (0.5f), rgba (0xff5a625e), 3.0f, 1.0f);
    pen.text (ctx.fonts->pillBold, 7.5f, badge.reduced (1.0f, 0.0f), rgba (keyed ? 0xffffffff : 0xffa8b0ac), text.c_str(),
              0.55f);
    strip.note ("comp.key", { static_cast<int> (std::lround (badge.x)), static_cast<int> (std::lround (badge.y)),
                             static_cast<int> (std::lround (badge.w)), static_cast<int> (std::lround (badge.h)) });
}

// The header's two halves: the status light, which switches the compressor in or
// out, and the label, which opens its editor. A frame of its own only as the
// compact pill.
template <typename Strip>
void drawHeader (Strip& strip, const Face& face, bool pill)
{
    auto& ctx = strip.ctx();
    const auto pen = penFor (strip);
    const Rect& r = pill ? face.pill : face.header;
    if (r.isEmpty()) return;
    const Box local (r);
    const auto bounds = local.reduced (0.75f);
    const bool live = strip.frame.interactive;
    const auto colours = compFaceColours (face.face);
    const bool stacked = pill && compactCompFaceHeight (r.w) > 20;
    static constexpr float kStackedHeader = 16.0f;

    if (pill) paintCoat (pen, bounds, face.face, true);

    const float labelPad = stacked ? 1.5f : 3.0f;
    const float defaultIndicatorWidth = std::max (1.0f, std::round (local.w * 0.2f));
    const float indicatorWidth = face.editor == EditorKind::masterComp && ! pill
        ? std::clamp (static_cast<float> (face.labelX) - local.x - labelPad, 1.0f, defaultIndicatorWidth)
        : defaultIndicatorWidth;
    // The full face's sidechain badge takes the header's right end.
    const float keyCut = ! pill && face.sidechain() && ! face.keyArea.isEmpty()
        ? std::max (0.0f, local.right() - static_cast<float> (face.keyArea.x)) : 0.0f;
    const Box indicatorArea { local.x, local.y, indicatorWidth, local.h };
    const Box editorArea { local.x + indicatorWidth, local.y, local.w - indicatorWidth - keyCut, local.h };

    const auto half = [&] (const char* id, const Box& area)
    {
        dw::hitArea (ctx, id, pen.tl (area), pen.br (area));
        const bool clicked = live && ImGui::IsItemClicked (ImGuiMouseButton_Left);
        const bool menu = live && ImGui::IsItemHovered() && ImGui::IsMouseReleased (ImGuiMouseButton_Right);
        const float alpha = ImGui::IsItemActive() ? 0.18f : ImGui::IsItemHovered() ? 0.09f : 0.0f;
        if (live && alpha > 0.0f)
        {
            ctx.dl->PushClipRect (pen.tl (area), pen.br (area), true);
            pen.fill (bounds, rgba (0xffffffff, alpha), 4.0f);
            ctx.dl->PopClipRect();
        }
        if (menu) strip.showMenu (compMenuFor (strip, face));
        return clicked;
    };
    if (half ("##comp.enabled", indicatorArea))
        send (strip, face.enabledKind, face.index, 0, face.enabled ? 0.0f : 1.0f);
    if (half ("##comp.editor", editorArea) && strip.frame.services.toggleEditor)
        strip.frame.services.toggleEditor ({ face.editor, face.index });

    const Box indicatorRow = stacked ? Box { indicatorArea.x, indicatorArea.y, indicatorArea.w, kStackedHeader } : indicatorArea;
    float size = std::clamp (std::min (indicatorRow.w - 8.0f, indicatorRow.h - 6.0f), 5.0f, 9.0f);
    if (stacked) size = std::min (size, std::max (1.0f, indicatorRow.w - 2.0f));
    const float cx = indicatorRow.centreX() + (defaultIndicatorWidth - indicatorWidth) * 0.5f;
    const float cy = indicatorRow.centreY();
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

    auto labelSpace = editorArea.reduced (labelPad, 0.0f);
    if (stacked)
    {
        labelSpace.h = kStackedHeader;
        auto meterRow = Box { bounds.x, bounds.y + kStackedHeader, bounds.w, bounds.h - kStackedHeader }.reduced (1.25f, 0.35f);
        paintDigitalMeter (pen, meterRow.withSizeKeepingCentre (std::min (54.0f, meterRow.w), meterRow.h), face.bypassed,
                           face.grTenths);
    }
    else if (pill)
    {
        const float meterWidth = std::clamp (bounds.w * 0.295f, 25.0f, 47.0f);
        paintDigitalMeter (pen, labelSpace.removeFromRight (meterWidth).reduced (0.0f, 2.0f), face.bypassed, face.grTenths);
        labelSpace.removeFromRight (3.0f);
    }
    if (pill && face.showsKey())
    {
        const auto badge = labelSpace.removeFromRight (std::min (14.0f, labelSpace.w * 0.42f));
        drawKeyBadge (strip, face, badge.withSizeKeepingCentre (badge.w, 10.0f));
        labelSpace.removeFromRight (2.0f);
    }

    const float left = std::max (labelSpace.x, static_cast<float> (face.labelX));
    headerLegend (ctx, ctx.fonts->pillBold, pen.s (stacked && r.w < 40 ? 8.0f : 10.5f), pen.at (left, 0.0f).x,
                  pen.at (0.0f, labelSpace.y).y, pen.at (0.0f, labelSpace.bottom()).y,
                  pen.s (labelSpace.right() - left), rgba (colours.ink), colours.title);

    strip.note ("comp.enabled", Rect { r.x, r.y, static_cast<int> (indicatorWidth), r.h });
    strip.note ("comp.editor", Rect { r.x + static_cast<int> (indicatorWidth), r.y,
                                      r.w - static_cast<int> (indicatorWidth) - static_cast<int> (std::lround (keyCut)), r.h });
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
    const auto ink = rgba (compFaceColours (face.face).ink);
    auto* font = strip.ctx().fonts->pillBold;
    const auto label = Box (control.cell->label).reduced (1.0f, 0.0f);
    if (control.param != CompParamId::OptoPeakReduction)
    {
        pen.text (font, face.captionSize, label, ink, control.caption, 0.55f);
        return;
    }
    // Narrowed by the layout's own measure, so the caption and the cell agree.
    const auto squashed = [&] (const Box& b, const char* str)
    {
        const auto tl = pen.tl (b), br = pen.br (b);
        const float room = br.x - tl.x;
        if (font == nullptr || room <= 0.0f) return;
        const float size = pen.s (face.captionSize);
        const float width = font->CalcTextSizeA (size, FLT_MAX, 0.0f, str).x;
        const float squash = width > room ? std::min (face.wrapSquash, room / width) : face.wrapSquash;
        const float centre = (tl.x + br.x) * 0.5f;
        const int first = strip.ctx().dl->VtxBuffer.Size;
        dw::text (strip.ctx(), font, size, { tl.x, (tl.y + br.y - size) * 0.5f }, br.x - tl.x, ink, str);
        for (int i = first; i < strip.ctx().dl->VtxBuffer.Size; ++i)
            strip.ctx().dl->VtxBuffer[i].pos.x = centre + (strip.ctx().dl->VtxBuffer[i].pos.x - centre) * squash;
    };
    if (! face.wraps)
    {
        squashed (label, "PEAK REDUCTION");
        return;
    }
    auto lines = label;
    squashed (lines.removeFromTop (label.h * 0.5f), "PEAK");
    squashed (lines, "REDUCTION");
}

template <typename Strip>
void drawControl (Strip& strip, const Face& face, const Control& control)
{
    if (control.cell == nullptr || control.cell->knob.isEmpty()) return;
    auto& ctx = strip.ctx();
    const auto pen = penFor (strip);
    const bool live = strip.frame.interactive;
    const auto colours = compFaceColours (face.face);
    drawCaption (strip, face, control);

    const Box cell (control.cell->knob);
    // JUCE's dial fills its bounds less 2 px; DAF's dome sits 2 px inside the radius.
    const float radius = std::min (cell.w, static_cast<float> (kCompDialHeight)) * 0.5f;
    const auto& spec = compParamSpec (control.param);
    const float value = face.params->get (control.param);
    auto range = dw::Range (spec.hostMin, spec.hostMax);
    if (spec.integer) range = range.withInterval (1.0f);
    dw::KnobStyle style;
    style.fill = rgba (colours.knob);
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
    entryStyle.colour = rgba (colours.ink);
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
    const auto colours = compFaceColours (face.face);
    pen.text (ctx.fonts->pillBold, face.captionSize, Box (face.ratio->label).reduced (1.0f, 0.0f), rgba (colours.ink),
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
        pen.text (ctx.fonts->pillBold, 8.5f, area.reduced (2.0f, 0.0f), rgba (selectedSide ? 0xff20231e : 0xff464a44), str, 0.6f);
    };
    legend ("COMPRESS", { bounds.x, bounds.y, slotLeft - bounds.x, bounds.h }, ! limit);
    legend ("LIMIT", { slotRight, bounds.y, bounds.right() - slotRight, bounds.h }, limit);
    strip.note ("comp.limit", *face.limit);
}

// The gain reduction column beside the fader, its handle on the right. A press
// sets the threshold where it lands and engages the compressor; a double-click
// returns the threshold to its default on its release and leaves the compressor
// as it was before the first press. A channel's column reads the level scale's
// -60..0 dB whatever the mode, so the handle sits beside the fader's own tick.
template <typename Strip>
void drawColumn (Strip& strip, const Face& face, ColumnGesture& gesture)
{
    if (face.meter.isEmpty()) return;
    auto& ctx = strip.ctx();
    const auto pen = penFor (strip);
    const Box meter (face.meter);
    const bool captioned = meter.h >= 60.0f;
    auto hit = face.meter.reduced (1);
    if (captioned) hit.removeFromTop (10);
    const Box b (hit);
    const float gap = std::max (1.0f, b.w * 0.04f);
    const float handleWidth = std::clamp (b.w * 0.38f, 10.0f, 18.0f);
    auto bar = b;
    const auto handle = bar.removeFromRight (handleWidth);
    bar.removeFromRight (gap);
    if (captioned && bar.w > 4.0f)
    {
        const float captionWidth = std::max (bar.w + 2.0f, 16.0f);
        pen.text (ctx.fonts->pillBold, 8.0f, { bar.centreX() - captionWidth * 0.5f, meter.y, captionWidth, 9.0f },
                  rgba (kGrCaption), "GR", kDefaultSquash);
    }

    pen.fill (bar, rgba (0xff141418), 2.0f);
    pen.stroke (bar, rgba (0xff2a2a30), 2.0f, 0.6f);
    pen.fill (bar, rgba (0xff060608), 1.5f);
    const float grFrac = std::clamp (std::abs (face.columnGrDb) / 24.0f, 0.0f, 1.0f);
    if (grFrac > 0.001f && bar.h > 2.0f)
    {
        const Box lit { bar.x + 1.0f, bar.y + 1.0f, bar.w - 2.0f, (bar.h - 2.0f) * grFrac };
        const ImU32 top = dw::brighter (rgba (kCompGold), 0.25f), bottom = dw::brighter (rgba (kHfRed), 0.1f);
        pen.gradient (lit, true, dw::lerpColour (top, bottom, (lit.y - bar.y) / bar.h),
                      dw::lerpColour (top, bottom, (lit.bottom() - bar.y) / bar.h));
    }
    static constexpr int kSegments = 24;
    for (int i = 1; i < kSegments; ++i)
    {
        const float y = bar.y + bar.h * static_cast<float> (i) / kSegments;
        pen.fill ({ bar.x + 1.0f, y - 0.4f, bar.w - 2.0f, 0.8f }, rgba (0xff020203));
    }
    pen.stroke (bar, rgba (0xff2a2a30), 1.5f, 0.5f);

    static constexpr comp::Domain kLevelScale { -60.0f, 0.0f };
    const auto modeAxis = comp::thresholdAxis (face.mode);
    const auto axis = face.channel ? kLevelScale : modeAxis;
    const float frac = comp::valueToFrac (axis, comp::thresholdAxisValue (*face.params, face.mode));
    const float travel = std::max (1.0f, bar.h - 4.0f);
    const float y = bar.bottom() - 2.0f - frac * travel;
    const bool engaged = face.enabled;
    ctx.dl->PushClipRect (pen.tl (meter), pen.br (meter), true);
    pen.line (bar.x - 1.0f, y, bar.right() + 1.0f, y, rgba (0xfff8c878, engaged ? 0.75f : 0.40f), 1.1f);
    const ImVec2 base0 { handle.right(), y - 11.0f }, base1 { handle.right(), y + 11.0f }, tip { handle.x - 2.0f, y };
    ctx.dl->AddTriangleFilled (pen.at (base0.x, base0.y + 1.0f), pen.at (tip.x + 1.0f, tip.y + 1.0f),
                               pen.at (base1.x, base1.y + 1.0f), rgba (0xff000000, 0.45f));
    const ImU32 handleFill = engaged ? dw::brighter (rgba (kCompGold), 0.3f) : rgba (kGrCaption);
    ctx.dl->AddTriangleFilled (pen.at (base0.x, base0.y), pen.at (tip.x, tip.y), pen.at (base1.x, base1.y), handleFill);
    ctx.dl->AddTriangle (pen.at (base0.x, base0.y), pen.at (tip.x, tip.y), pen.at (base1.x, base1.y), rgba (0xff0a0a0a),
                         pen.s (1.4f));
    ctx.dl->PopClipRect();

    dw::hitArea (ctx, "##comp.threshold.handle", pen.tl (b), pen.br (b));
    if (strip.frame.interactive)
    {
        const auto role = comp::roleParam (face.mode, comp::Role::Threshold);
        const auto setAt = [&] (float pointerY)
        {
            const float t = std::clamp ((bar.bottom() - 2.0f - pointerY) / travel, 0.0f, 1.0f);
            const float roleT = comp::valueToFrac (modeAxis, comp::fracToValue (axis, t));
            const float host = comp::fracToValue (comp::hostDomain (role.id), role.reversed ? 1.0f - roleT : roleT);
            if (std::abs (host - face.params->get (role.id)) > 1.0e-6f)
                send (strip, face.paramKind, face.index, static_cast<int> (role.id), host);
            else if (! face.enabled)
                send (strip, face.enabledKind, face.index, 0, 1.0f);
        };
        const float pointerY = strip.frame.pointer().y - static_cast<float> (strip.area.y);
        if (ImGui::IsItemActivated())
            gesture.resetHeld = false;
        if (ImGui::IsItemActive() && ImGui::IsMouseDoubleClicked (ImGuiMouseButton_Left))
        {
            gesture.resetHeld = true;
            gesture.resetTarget = role.id;
        }
        else if (ImGui::IsItemClicked (ImGuiMouseButton_Left))
        {
            gesture.bypassedBeforePress = ! face.enabled;
            setAt (pointerY);
        }
        else if (! gesture.resetHeld && ImGui::IsItemActive() && ImGui::IsMouseDragging (ImGuiMouseButton_Left, 0.0f))
        {
            setAt (pointerY);
        }
        if (gesture.resetHeld && ImGui::IsItemDeactivated())
        {
            gesture.resetHeld = false;
            send (strip, face.resetKind, face.index, static_cast<int> (gesture.resetTarget), 1.0f);
            if (gesture.bypassedBeforePress) send (strip, face.enabledKind, face.index, 0, 0.0f);
        }
        if (ImGui::IsItemHovered() && ImGui::IsMouseReleased (ImGuiMouseButton_Right))
        {
            if (face.channel)
                strip.showMenu (menus::learnMenu (strip.frame.session, MidiBindingTarget::TrackCompThresh, face.index));
            else
                strip.menuShown = true;
        }
    }
    strip.note ("gr.handle", hit);
    strip.note ("gr", face.meter);
}

template <typename Strip>
void drawFace (Strip& strip, const Face& face, ColumnGesture& gesture)
{
    const bool compact = face.area.isEmpty();
    if (compact)
    {
        drawHeader (strip, face, true);
        if (! face.pill.isEmpty()) strip.note ("comp", face.pill);
    }
    else
    {
        const auto pen = penFor (strip);
        const auto panel = Box (face.area).reduced (0.5f);
        paintCoat (pen, panel, face.face, false);
        const auto glass = Box (compMeterGlassBounds (face.area));
        if (face.face == CompressorFace::vca)
            paintJewels (pen, Box (face.area), glass, Box (compFooterBounds (face.area)), face.vcaAbove);
        paintNeedleMeter (pen, glass, face.face, face.bypassed, face.needleStep);
        drawHeader (strip, face, false);
        for (int i = 0; i < face.controlCount; ++i)
            drawControl (strip, face, face.controls[(std::size_t) i]);
        drawRatio (strip, face, face.channel ? "fetRatio" : "ratio");
        drawLimit (strip, face);
        if (face.sidechain() && ! face.keyArea.isEmpty())
            drawKeyBadge (strip, face, Box (face.keyArea));
        strip.note ("comp", face.area);
    }
    drawColumn (strip, face, gesture);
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

// The needle only moves on the full face; compact mode draws the pill alone.
void foldDisplay (imgui::StampHash& hash, bool compact, bool bypassed, int tenths, int needle, const GrColumn& column)
{
    hash.add (bypassed).add (tenths).add (static_cast<int> (std::lround (column.grDb * 4.0f)));
    if (! compact) hash.add (needle / kCompNeedleRepaintSteps);
}

int channelMode (CompressorFace face) noexcept
{
    if (face == CompressorFace::fet) return comp::kFetMode;
    if (face == CompressorFace::vca) return comp::kVcaMode;
    return comp::kOptoMode;
}

Face outputFace (const CompParams& params, bool enabled, const OutputDisplay& shown, int index)
{
    Face face;
    face.index = index;
    face.params = &params;
    face.enabled = enabled;
    face.bypassed = shown.compBypassed;
    face.grTenths = shown.grTenths;
    face.needleStep = shown.needleStep;
    face.columnGrDb = shown.grColumn.grDb;
    return face;
}

template <typename Layout>
void outputControls (Face& face, const Layout& layout)
{
    face.pill = layout.compCompactPill;
    face.area = layout.compArea;
    face.header = layout.compHeader;
    face.meter = layout.compMeter;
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

void CompSection::layoutInput (ChannelLayoutInput& input) const
{
    static const float peakReductionWidth = imgui::measuredBoldTextWidth ("PEAK REDUCTION", 9.0f);
    static const float reductionWidth = imgui::measuredBoldTextWidth ("REDUCTION", 9.0f);
    input.peakReductionWidth = peakReductionWidth;
    input.reductionWidth = reductionWidth;
}

void CompSection::draw (StripContext& strip)
{
    const auto& layout = strip.layout;
    const auto& source = strip.frame.session.track (strip.track).strip;
    const auto& shown = strip.frame.model.channel (strip.track);

    Face face;
    face.face = shown.compFace;
    face.mode = channelMode (shown.compFace);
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
    face.needleStep = shown.needleStep;
    face.columnGrDb = shown.grColumn.grDb;
    face.vcaAbove = shown.vcaAboveThreshold;
    face.keySource = source.compKeySource.load (kRelaxed);
    face.keyListen = source.compKeyListen.load (kRelaxed);
    face.pill = layout.compCompactPill;
    face.area = layout.compArea;
    face.header = layout.compHeader;
    face.meter = layout.compMeter;
    face.captionSize = 9.0f;
    face.keyArea = layout.compKey;
    face.labelX = layout.headerLabelX;
    face.wraps = layout.peakReductionWraps;
    face.wrapSquash = layout.peakReductionScale;

    const bool narrow = layout.narrowCaptions;
    const auto thresh = MidiBindingTarget::TrackCompThresh;
    const auto makeup = MidiBindingTarget::TrackCompMakeup;
    if (face.mode == comp::kOptoMode)
    {
        face.controls[0] = { &layout.compPrimary, "peakReduction", CompParamId::OptoPeakReduction, "PEAK REDUCTION", true, true, thresh };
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
    else
    {
        face.controls[0] = { &layout.compPrimary, "vcaThreshold", CompParamId::VcaThreshold, "THRESH", true, true, thresh };
        face.controls[1] = { &layout.vcaRatio, "vcaCompression", CompParamId::VcaCompression, narrow ? "COMP" : "COMPRESSION" };
        face.controls[2] = { &layout.vcaOutput, "vcaOutput", CompParamId::VcaOutput, narrow ? "OUT" : "OUTPUT", false, true, makeup };
        face.controlCount = 3;
    }
    drawFace (strip, face, columnGesture);
}

void CompSection::stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model, int track) const
{
    const auto& source = session.track (track).strip;
    const auto& shown = model.channel (track);
    foldFace (hash, source.comp, channelMode (shown.compFace), source.compEnabled.load (kRelaxed));
    hash.add (source.compKeySource.load (kRelaxed)).add (source.compKeyListen.load (kRelaxed));
    foldDisplay (hash, model.compact(), shown.compBypassed, shown.grTenths, shown.needleStep, shown.grColumn);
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
    drawFace (bus, face, columnGesture);
}

void BusCompSection::stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model, int bus) const
{
    const auto& strip = session.bus (bus).strip;
    const auto& shown = model.bus (bus);
    foldFace (hash, strip.comp, comp::kBusMode, strip.compEnabled.load (kRelaxed));
    hash.add (strip.compKeySource.load (kRelaxed)).add (strip.compKeyListen.load (kRelaxed));
    foldDisplay (hash, model.compact(), shown.compBypassed, shown.grTenths, shown.needleStep, shown.grColumn);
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
    drawFace (master, face, columnGesture);
}

void MasterCompSection::stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model,
                               const ConsoleController&) const
{
    const auto& params = session.master();
    const auto& shown = model.master();
    foldFace (hash, params.comp, comp::kBusMode, params.compEnabled.load (kRelaxed));
    foldDisplay (hash, model.compact(), shown.compBypassed, shown.grTenths, shown.needleStep, shown.grColumn);
}
} // namespace duskstudio::console
