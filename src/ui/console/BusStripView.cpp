#include "BusStripView.h"

#include "ConsoleMenus.h"
#include "ConsoleParameters.h"
#include "ValueText.h"
#include "../imgui/DuskTheme.h"
#include "../imgui/PanelText.h"
#include "../../foundation/Text.h"
#include "../../session/MidiBindings.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>

namespace duskstudio::console
{
namespace
{
namespace dw = DuskWidgets;
constexpr auto kRelaxed = std::memory_order_relaxed;

constexpr ImU32 kEqGreen = IM_COL32 (0x80, 0xc0, 0x90, 0xff);
constexpr ImU32 kValueInk = IM_COL32 (0xd0, 0xd0, 0xd0, 0xff);
constexpr int kKnobValueHeight = 14;
const char* const kAutoLabels[] = { "OFF", "READ", "WRITE", "TOUCH" };
const char* const kKnobCaptions[] = { "HPF", "L", "M", "H" };

ImU32 fromArgb (std::uint32_t c, float alpha = 1.0f)
{
    const auto a = static_cast<int> (std::lround (static_cast<float> (c >> 24) * std::clamp (alpha, 0.0f, 1.0f)));
    return IM_COL32 ((c >> 16) & 255, (c >> 8) & 255, c & 255, a);
}

const dw::Range& faderRange()
{
    static const auto range = dw::Range::withMidPoint (ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb,
                                                       -12.0f);
    return range;
}

bool parseFader (const char* text, float& value, void*)
{
    const auto typed = text != nullptr ? valuetext::typedFader (text) : std::nullopt;
    if (! typed || ! std::isfinite (*typed)) return false;
    value = static_cast<float> (*typed);
    return true;
}

bool parseKnob (const char* text, float& value, void* user)
{
    return text != nullptr && buseq::parse (static_cast<int> (reinterpret_cast<std::intptr_t> (user)), text, value);
}

bool rightReleasedOverItem()
{
    return ImGui::IsItemHovered() && ImGui::IsMouseReleased (ImGuiMouseButton_Right);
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

// A knob cell's dial: the square above its value line.
Rect knobDome (const Rect& cell)
{
    const auto well = cell.withTrimmedBottom (kKnobValueHeight);
    const int size = std::min (well.w, well.h);
    return { well.x + (well.w - size) / 2, well.y + (well.h - size) / 2, size, size };
}

Rect knobValue (const Rect& cell)
{
    return { cell.x, cell.bottom() - kKnobValueHeight, cell.w, kKnobValueHeight };
}

const KnobCell& eqCell (const BusLayout& layout, int knob)
{
    switch (knob)
    {
        case buseq::hpf: return layout.eqHpf;
        case buseq::lf:  return layout.eqLf;
        case buseq::mid: return layout.eqMid;
        default:         return layout.eqHf;
    }
}

} // namespace

namespace buseq
{
const char* name (int knob) noexcept
{
    static constexpr const char* kNames[] { "hpf", "lf", "mid", "hf" };
    return kNames[std::clamp (knob, 0, (int) knobCount - 1)];
}

const dw::Range& gainRange()
{
    static const auto range = dw::Range (-9.0f, 9.0f).withInterval (0.01f);
    return range;
}

const dw::Range& hpfRange()
{
    static const auto range = dw::Range::withMidPoint (BusParams::kHpfMinHz, BusParams::kHpfMaxHz, 245.0f)
                                  .withInterval (1.0f);
    return range;
}

Parameter parameterFor (int bus, int knob) noexcept
{
    if (knob == hpf) return { Parameter::Kind::busHpf, bus, 0 };
    return { Parameter::Kind::busEqGain, bus, knob - lf };
}


float value (const Session& session, int bus, int knob)
{
    return readParameter (session, parameterFor (bus, knob));
}

std::string text (int knob, float v, bool withUnit)
{
    if (knob == hpf)
    {
        if (v <= BusParams::kHpfOffHz + 0.5f) return "OFF";
        return valuetext::frequency (v);
    }
    return dusk::text::format (withUnit ? "%.1f dB" : "%.1f", (double) v);
}

bool parse (int knob, const std::string& typed, float& v)
{
    const auto trimmed = dusk::text::trim (typed);
    if (knob == hpf)
    {
        const bool number = std::any_of (trimmed.begin(), trimmed.end(),
                                         [] (char c) { return std::isdigit ((unsigned char) c) != 0; });
        if (! number && dusk::text::toLowerCase (trimmed) != "off") return false;
        const double hz = valuetext::frequencyFromText (trimmed, BusParams::kHpfOffHz);
        if (! std::isfinite (hz)) return false;
        v = std::clamp ((float) hz, BusParams::kHpfMinHz, BusParams::kHpfMaxHz);
        return true;
    }
    const char* start = trimmed.c_str() + (! trimmed.empty() && trimmed.front() == '+' ? 1 : 0);
    char* end = nullptr;
    const double db = std::strtod (start, &end);
    if (end == start || ! std::isfinite (db)) return false;
    v = std::clamp ((float) db, -9.0f, 9.0f);
    return true;
}
} // namespace buseq

ImVec2 BusContext::topLeft (const Rect& r) const noexcept
{
    return frame.toWindow (static_cast<float> (area.x + r.x), static_cast<float> (area.y + r.y));
}

ImVec2 BusContext::bottomRight (const Rect& r) const noexcept
{
    return frame.toWindow (static_cast<float> (area.x + r.right()), static_cast<float> (area.y + r.bottom()));
}

std::string BusContext::id (const std::string& control) const
{
    return "bus." + std::to_string (bus) + "." + control;
}

void BusContext::note (const std::string& control, const Rect& r) const
{
    if (! r.isEmpty()) frame.bounds[id (control)] = inConsole (r);
}

void BusContext::showMenu (dusk::MenuModel menu) const
{
    if (! frame.showMenu || menu.empty()) return;
    menuShown = true;
    const auto at = frame.pointer();
    frame.showMenu (std::move (menu), at.x, at.y);
}

BusStripView::BusStripView (int bus) : index (bus) {}

BusLayout BusStripView::layoutFor (const ConsoleModel& model, const Rect& area) const
{
    BusLayoutInput input;
    input.width = area.w;
    input.height = area.h;
    input.compact = model.compact();
    return layoutBus (input);
}

void BusStripView::startRename (const Session& session)
{
    const auto& name = session.bus (index).name;
    const auto length = std::min (name.size(), nameBuffer.size() - 1);
    std::memcpy (nameBuffer.data(), name.data(), length);
    nameBuffer[length] = '\0';
    renaming = true;
    renameFocus = true;
}

bool BusStripView::capturesKeyboard() const noexcept
{
    return renaming || typing || (compSection != nullptr && compSection->capturesKeyboard());
}

void BusStripView::sessionReplaced()
{
    renaming = false;
    typing = false;
    faderHeld = panHeld = false;
    if (compSection != nullptr) compSection->sessionReplaced();
}

void BusStripView::letGo (ConsoleController& controller)
{
    renaming = false;
    typing = false;
    if (std::exchange (faderHeld, false))
        controller.submit (Command::setControlOf (Strip::bus, index, AutomationParam::FaderDb, Gesture::end));
    if (std::exchange (panHeld, false))
        controller.submit (Command::setControlOf (Strip::bus, index, AutomationParam::Pan, Gesture::end));
}

void BusStripView::sendControl (BusContext& bus, AutomationParam control, Gesture gesture, float amount) const
{
    bus.frame.controller.submit (Command::setControlOf (Strip::bus, index, control, gesture, amount));
}

void BusStripView::sendParameter (BusContext& bus, Parameter::Kind kind, int sub, float amount) const
{
    bus.frame.controller.submit (Command::setParameterOf ({ kind, index, sub }, amount));
}

void BusStripView::draw (ConsoleFrame& frame, const Rect& area)
{
    const auto layout = layoutFor (frame.model, area);
    BusContext bus { frame, index, area, layout };
    bus.readLocked = frame.session.bus (index).strip.automationMode.load (kRelaxed) == (int) AutomationMode::Read;
    typing = false;

    ImGui::PushID ("bus");
    ImGui::PushID (index);
    drawBody (bus);
    drawName (bus);
    drawVu (bus);
    drawEq (bus);
    drawComp (bus);
    drawSwitches (bus);
    drawPanAndFader (bus);
    drawMeter (bus);

    // Last, so every control above takes the pointer first; a right release on the
    // body away from them opens the colour menu, as the JUCE strip's does.
    if (frame.interactive)
    {
        const Rect whole { 0, 0, area.w, area.h };
        dw::hitArea (frame.ctx, "##body", bus.topLeft (whole), bus.bottomRight (whole));
        if (rightReleasedOverItem() && ! bus.menuShown) openColourMenu (bus);
    }
    ImGui::PopID();
    ImGui::PopID();
}

void BusStripView::drawBody (BusContext& bus)
{
    auto& ctx = bus.ctx();
    const Rect card = Rect { 0, 0, bus.area.w, bus.area.h }.reduced (2, 4);
    const auto tl = bus.topLeft (card), br = bus.bottomRight (card);
    const auto colour = bus.frame.session.bus (index).colour;
    const auto& palette = imgui::consolePalette();
    const bool light = imgui::lightAppearance();
    const auto rim = light ? dw::lerpColour (fromArgb (colour), palette.moduleInk, 0.52f) : fromArgb (colour, 0.45f);
    const auto fill = light ? dw::lerpColour (palette.stripFill, IM_COL32_WHITE, 0.18f) : palette.stripFill;
    ctx.dl->AddRectFilled (tl, br, fill, ctx.s (5.0f));
    ctx.dl->AddRectFilled (tl, { br.x, tl.y + ctx.s (4.0f) }, fromArgb (colour, light ? 1.0f : 0.85f), ctx.s (2.0f));
    insetOutline (ctx, tl, br, 0.0f, rim, 5.0f, light ? 2.0f : 1.5f);
}

void BusStripView::drawName (BusContext& bus)
{
    auto& ctx = bus.ctx();
    const auto& session = bus.frame.session;
    const auto& r = bus.layout.name;
    const auto tl = bus.topLeft (r), br = bus.bottomRight (r);
    if (renaming)
    {
        // Its own id: under the hit area's, the field would take over the
        // double-click's held press and close again when it lets go.
        const auto result = dw::textField (ctx, "##renameField", tl, br, nameBuffer.data(), nameBuffer.size(), renameFocus);
        renameFocus = false;
        if (result.committed)
        {
            renaming = false;
            const auto name = dusk::text::trim (nameBuffer.data());
            if (! name.empty() && name != session.bus (index).name && bus.frame.services.renameBus)
                bus.frame.services.renameBus (index, name);
        }
        else if (result.cancelled)
        {
            renaming = false;
        }
    }
    else
    {
        static constexpr const char* kEllipsis = "\xe2\x80\xa6";
        const auto& name = session.bus (index).name;
        const float size = ctx.s (12.0f), width = br.x - tl.x;
        auto* font = ctx.fonts->titleBold;
        auto shown = imgui::panelText (name, font, size, width, kEllipsis);
        imgui::GlyphTally glyphs;
        glyphs.add (font, shown);
        if (glyphs.missing > 0)
        {
            font = imgui::nameFace (*ctx.fonts);
            shown = imgui::panelText (name, font, size, width, kEllipsis);
        }
        dw::text (ctx, font, size, { tl.x, (tl.y + br.y) * 0.5f - ctx.s (6.5f) }, width,
                  ctx.theme->textBright, shown.c_str());
        if (bus.frame.interactive)
        {
            dw::hitArea (ctx, "##name", tl, br);
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked (ImGuiMouseButton_Left))
                startRename (session);
            else if (rightReleasedOverItem())
                openColourMenu (bus);
        }
    }
    bus.note ("name", r);
}

void BusStripView::drawVu (BusContext& bus)
{
    const auto& r = bus.layout.vu;
    if (r.isEmpty()) return;
    const auto& shown = bus.frame.model.bus (index);
    dw::NeedleReading reading;
    reading.deflection = (shown.vuL.position + 1.0f) * 0.5f;
    reading.second = (shown.vuR.position + 1.0f) * 0.5f;
    reading.hasSecond = true;
    reading.peak = shown.vuPeakLit;
    // The scale's numbers are bold and its legend is not, as on the JUCE meter.
    auto style = dw::consoleVuStyle();
    style.font = bus.ctx().fonts->captionBold;
    style.legendFont = bus.ctx().fonts->caption;
    dw::needleMeter (bus.ctx(), bus.topLeft (r), bus.bottomRight (r), reading, dw::consoleVuScale(), style);
    bus.note ("vu", r);
}

void BusStripView::drawEq (BusContext& bus)
{
    auto& ctx = bus.ctx();
    const auto& layout = bus.layout;
    const auto& palette = imgui::consolePalette();
    const bool on = bus.frame.session.bus (index).strip.eqEnabled.load (kRelaxed);
    const bool compact = layout.eqArea.isEmpty();
    const auto& pill = compact ? layout.eqCompactPill : layout.eqHeader;
    if (pill.isEmpty()) return;

    if (! compact)
    {
        const auto tl = bus.topLeft (layout.eqArea), br = bus.bottomRight (layout.eqArea);
        insetOutline (ctx, tl, br, 0.5f, palette.moduleRim, 3.0f, 0.8f);
    }

    dw::PillStyle style;
    style.framed = compact;
    style.font = ctx.fonts->pillBold;
    const auto ptl = bus.topLeft (pill), pbr = bus.bottomRight (pill);
    const auto r = headerPill (ctx, "##eqPill", ptl, pbr, "EQ", on, style,
                               bus.topLeft ({ layout.headerLabelX, 0, 0, 0 }).x,
                               bus.topLeft ({ bus.area.w / 2, 0, 0, 0 }).x);
    if (bus.frame.interactive)
    {
        if (r.toggled) sendParameter (bus, Parameter::Kind::busEqEnabled, 0, on ? 0.0f : 1.0f);
        if (r.labelClicked && bus.frame.services.toggleEditor)
            bus.frame.services.toggleEditor ({ EditorKind::busEq, index });
        if (r.rightClicked) openEqMenu (bus);
    }
    bus.note ("eq", compact ? pill : layout.eqArea);
    bus.note ("eq.enabled", leftPart (pill, 0.2f));
    bus.note ("eq.editor", rightPart (pill, 0.2f));

    if (! compact)
        for (int knob = 0; knob < buseq::knobCount; ++knob)
            drawEqKnob (bus, knob);
}

void BusStripView::drawEqKnob (BusContext& bus, int knob)
{
    const auto& cell = eqCell (bus.layout, knob);
    if (cell.knob.isEmpty()) return;
    auto& ctx = bus.ctx();
    const auto& palette = imgui::consolePalette();
    const ImU32 colour = knob == buseq::hpf ? palette.filterWhite : kEqGreen;
    const bool live = bus.frame.interactive;

    if (! cell.label.isEmpty())
    {
        const auto tl = bus.topLeft (cell.label), br = bus.bottomRight (cell.label);
        const auto ink = imgui::lightAppearance() ? (knob == buseq::hpf ? palette.moduleInk : palette.eqAccent) : colour;
        dw::text (ctx, ctx.fonts->captionBold, ctx.s (8.5f), { tl.x, tl.y }, br.x - tl.x, ink, kKnobCaptions[knob]);
    }

    const auto& range = knob == buseq::hpf ? buseq::hpfRange() : buseq::gainRange();
    const float fallback = knob == buseq::hpf ? BusParams::kHpfOffHz : 0.0f;
    const float value = buseq::value (bus.frame.session, index, knob);
    const auto dome = knobDome (cell.knob);
    const auto tl = bus.topLeft (dome), br = bus.bottomRight (dome);
    dw::KnobStyle style;
    style.fill = colour;
    const auto id = std::string ("##") + buseq::name (knob);
    const auto r = dw::knob (ctx, id.c_str(), { (tl.x + br.x) * 0.5f, (tl.y + br.y) * 0.5f },
                             std::max (ctx.s (4.0f), (br.x - tl.x) * 0.5f), value, range, fallback, style);
    const auto parameter = buseq::parameterFor (index, knob);
    if (live && r.changed) sendParameter (bus, parameter.kind, parameter.sub, r.value);
    if (live && r.rightClicked)
    {
        bus.showMenu (menus::busEqLearnMenu (bus.frame.session, index, knob - buseq::lf));
    }
    if (r.dragging && ctx.drag != nullptr)
    {
        const auto dragged = buseq::text (knob, r.value);
        std::snprintf (ctx.drag->bubbleText, sizeof (ctx.drag->bubbleText), "%s", dragged.c_str());
        ctx.drag->bubbleAt = { br.x, (tl.y + br.y) * 0.5f };
    }
    bus.note (std::string ("eq.") + buseq::name (knob), dome);

    const auto valueCell = knobValue (cell.knob);
    const auto readout = buseq::text (knob, value);
    dw::ValueCodec codec;
    codec.parse = parseKnob;
    codec.user = reinterpret_cast<void*> (static_cast<std::intptr_t> (knob));
    // The value line: a 15 px face, squeezed at most to 0.7.
    dw::ValueEntryStyle entryStyle;
    entryStyle.font = ctx.fonts->valueLarge;
    entryStyle.fontSize = 15.0f;
    entryStyle.minFit = 0.7f;
    entryStyle.colour = imgui::lightAppearance() ? ctx.theme->textValue : kValueInk;
    auto entryCtx = ctx;
    if (! live) entryCtx.entry = nullptr;
    const auto valueId = id + ".value";
    const auto typed = dw::valueEntry (entryCtx, valueId.c_str(), bus.topLeft (valueCell), bus.bottomRight (valueCell),
                                       value, readout.c_str(), codec, entryStyle);
    typing = typing || typed.editing;
    if (live && typed.committed) sendParameter (bus, parameter.kind, parameter.sub, typed.value);
    bus.note (std::string ("eq.") + buseq::name (knob) + ".value", valueCell);
}

void BusStripView::drawComp (BusContext& bus)
{
    if (compSection != nullptr)
    {
        compSection->draw (bus);
        return;
    }

    // Until the Bus face fills the slot, it shows where the compressor goes and
    // opens its editor from the header.
    auto& ctx = bus.ctx();
    const auto& layout = bus.layout;
    const auto& palette = imgui::consolePalette();
    const bool compact = layout.compArea.isEmpty();
    const auto& area = compact ? layout.compCompactPill : layout.compArea;
    if (area.isEmpty()) return;
    const auto tl = bus.topLeft (area), br = bus.bottomRight (area);
    ctx.dl->AddRect (tl, br, palette.moduleRim, ctx.s (3.0f), 0, ctx.s (0.8f));
    const auto& header = compact ? area : layout.compHeader;
    const auto htl = bus.topLeft (header), hbr = bus.bottomRight (header);
    dw::text (ctx, ctx.fonts->pillBold, ctx.s (10.5f), { htl.x, htl.y + ctx.s (2.0f) }, hbr.x - htl.x,
              palette.moduleDimInk, "COMP");
    if (bus.frame.interactive)
    {
        dw::hitArea (ctx, "##compEditor", htl, hbr);
        if (ImGui::IsItemClicked (ImGuiMouseButton_Left) && bus.frame.services.toggleEditor)
            bus.frame.services.toggleEditor ({ EditorKind::busComp, index });
    }
    bus.note ("comp", area);
    bus.note ("comp.editor", header);
}

void BusStripView::drawSwitches (BusContext& bus)
{
    const auto& palette = imgui::consolePalette();
    auto& ctx = bus.ctx();
    const auto& layout = bus.layout;
    const auto& source = bus.frame.session.bus (index).strip;
    const bool live = bus.frame.interactive;
    const int mode = std::clamp (source.automationMode.load (kRelaxed), 0, 3);

    const auto toggle = [&] (const char* id, const Rect& r, const char* label, bool on, ImU32 onFill, bool locked)
    {
        dw::ButtonStyle style;
        style.onFill = onFill;
        style.offFill = kSwitchOffFill;
        style.offText = kSwitchLegend;
        style.onText = kSwitchLegend;
        style.fontSize = buttonLegendSize (r.h);
        if (locked) lockedLook (style);
        return outlinedButton (ctx, id, bus.topLeft (r), bus.bottomRight (r), label, on, style, bus.frame.model.compact());
    };

    if (! layout.mute.isEmpty())
    {
        // READ and TOUCH play the lane's mute; OFF and WRITE show the switch, which
        // the lane's value trails by a block.
        const bool laneDriven = mode == (int) AutomationMode::Read || mode == (int) AutomationMode::Touch;
        const bool mute = laneDriven ? bus.frame.model.bus (index).mute : source.mute.load (kRelaxed);
        const auto r = toggle ("##mute", layout.mute, "M", mute, palette.muteOn, bus.readLocked);
        if (live && ! bus.readLocked && r.clicked) sendControl (bus, AutomationParam::Mute, Gesture::value, mute ? 0.0f : 1.0f);
        if (live && r.rightClicked) openLearnMenu (bus, (int) MidiBindingTarget::BusMute, index);
        bus.note ("mute", layout.mute);
    }
    if (! layout.solo.isEmpty())
    {
        const bool solo = source.solo.load (kRelaxed);
        const auto r = toggle ("##solo", layout.solo, "S", solo, palette.soloOn, false);
        if (live && r.clicked) sendParameter (bus, Parameter::Kind::busSolo, 0, solo ? 0.0f : 1.0f);
        if (live && r.rightClicked) openLearnMenu (bus, (int) MidiBindingTarget::BusSolo, index);
        bus.note ("solo", layout.solo);
    }
    if (! layout.autoMode.isEmpty())
    {
        auto style = imgui::automationModeStyle (mode, *ctx.theme);
        style.offFill = buttonFill (style.offFill);
        style.fontSize = buttonLegendSize (layout.autoMode.h);
        const auto tl = bus.topLeft (layout.autoMode), br = bus.bottomRight (layout.autoMode);
        const auto r = outlinedButton (ctx, "##automation", tl, br, kAutoLabels[mode], false, style,
                                       bus.frame.model.compact());
        const int picked = drawStripDropdown (bus.frame, Strip::bus, index, "automation", tl, br,
                                               r.clicked || r.rightClicked, mode, { "Off", "Read", "Write", "Touch" });
        if (picked >= 0) sendParameter (bus, Parameter::Kind::busAutomationMode, 0, static_cast<float> (picked));
        bus.note ("automation", layout.autoMode);
    }
}

void BusStripView::drawPanAndFader (BusContext& bus)
{
    auto& ctx = bus.ctx();
    const auto& layout = bus.layout;
    const auto& palette = imgui::consolePalette();
    const auto& shown = bus.frame.model.bus (index);
    const bool live = bus.frame.interactive && ! bus.readLocked;
    bool panDragging = false, faderDragging = false;

    if (! layout.panLabel.isEmpty())
    {
        const auto tl = bus.topLeft (layout.panLabel), br = bus.bottomRight (layout.panLabel);
        const auto ink = imgui::lightAppearance() ? palette.panCaption : palette.panRed;
        dw::text (ctx, ctx.fonts->pillBold, ctx.s (10.5f), tl, br.x - tl.x, ink, "PAN");
    }
    if (! layout.panKnob.isEmpty())
    {
        const auto dome = knobDome (layout.panKnob);
        const auto tl = bus.topLeft (dome), br = bus.bottomRight (dome);
        dw::KnobStyle style;
        style.fill = palette.panRed;
        const auto r = dw::knob (ctx, "##pan", { (tl.x + br.x) * 0.5f, (tl.y + br.y) * 0.5f },
                                 std::max (ctx.s (4.0f), (br.x - tl.x) * 0.5f), shown.pan,
                                 dw::Range (-1.0f, 1.0f), 0.0f, style);
        panDragging = r.dragging;
        const auto valueCell = knobValue (layout.panKnob);
        const auto ink = imgui::lightAppearance() ? ctx.theme->textValue : kValueInk;
        drawKnobValue (ctx, bus.topLeft (valueCell), bus.bottomRight (valueCell), lockedInk (ink, bus.readLocked),
                       valuetext::pan (shown.pan).c_str());
        if (r.dragging && ctx.drag != nullptr)
        {
            std::snprintf (ctx.drag->bubbleText, sizeof (ctx.drag->bubbleText), "%s", valuetext::pan (r.value).c_str());
            ctx.drag->bubbleAt = { br.x, (tl.y + br.y) * 0.5f };
        }
        if (live)
        {
            if (r.dragging && ! panHeld)
            {
                panHeld = true;
                sendControl (bus, AutomationParam::Pan, Gesture::begin, shown.pan);
            }
            if (r.changed)
            {
                if (! panHeld) sendControl (bus, AutomationParam::Pan, Gesture::begin, shown.pan);
                sendControl (bus, AutomationParam::Pan, Gesture::value, r.value);
                if (! panHeld) sendControl (bus, AutomationParam::Pan, Gesture::end, 0.0f);
            }
        }
        if (bus.frame.interactive && r.rightClicked) openLearnMenu (bus, (int) MidiBindingTarget::BusPan, index);
        bus.note ("pan", dome);
    }

    if (! layout.fader.isEmpty())
    {
        const auto text = valuetext::fader (shown.faderDb);
        dw::FaderStyle style;
        style.valueText = text.c_str();
        FaderScaleTicks ticks;
        thinFaderScale (style, ticks, layout.fader.h, ctx.scale);
        const auto scale = takeFaderScale (style);
        const auto r = dw::fader (ctx, "##fader", bus.topLeft (layout.fader), bus.bottomRight (layout.fader),
                                  shown.faderDb, faderRange(), 0.0f, style);
        faderDragging = r.dragging;
        drawOutputFaderScale (ctx, bus.topLeft (layout.fader), bus.bottomRight (layout.fader), faderRange(), style, scale,
                              r.value);
        if (live)
        {
            if (r.dragging && ! faderHeld)
            {
                faderHeld = true;
                sendControl (bus, AutomationParam::FaderDb, Gesture::begin, shown.faderDb);
            }
            if (r.changed)
            {
                if (! faderHeld) sendControl (bus, AutomationParam::FaderDb, Gesture::begin, shown.faderDb);
                sendControl (bus, AutomationParam::FaderDb, Gesture::value, r.value);
                if (! faderHeld) sendControl (bus, AutomationParam::FaderDb, Gesture::end, 0.0f);
            }
        }
        if (bus.frame.interactive && r.rightClicked) openLearnMenu (bus, (int) MidiBindingTarget::BusFader, index);
        bus.note ("fader", layout.fader);
    }

    // Outside the controls' own blocks, so a drag ends with its release even when
    // the layout lost the control under it.
    if (panHeld && ! panDragging)
    {
        panHeld = false;
        sendControl (bus, AutomationParam::Pan, Gesture::end, 0.0f);
    }
    if (faderHeld && ! faderDragging)
    {
        faderHeld = false;
        sendControl (bus, AutomationParam::FaderDb, Gesture::end, 0.0f);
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
        style.colour = lockedInk (ctx.theme->textValue, bus.readLocked);
        const auto r = dw::valueEntry (readoutCtx, "##faderValue", bus.topLeft (layout.faderValue),
                                       bus.bottomRight (layout.faderValue), shown.faderDb, text.c_str(), codec, style);
        typing = typing || r.editing;
        if (live && r.committed)
        {
            const float db = std::clamp (r.value, ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb);
            sendControl (bus, AutomationParam::FaderDb, Gesture::begin, shown.faderDb);
            sendControl (bus, AutomationParam::FaderDb, Gesture::value, db);
            sendControl (bus, AutomationParam::FaderDb, Gesture::end, 0.0f);
        }
        bus.note ("fader.value", layout.faderValue);
    }
}

void BusStripView::drawMeter (BusContext& bus)
{
    auto& ctx = bus.ctx();
    const auto& layout = bus.layout;
    const auto& shown = bus.frame.model.bus (index);
    if (! layout.meter.isEmpty())
    {
        const auto tl = bus.topLeft (layout.meter), br = bus.bottomRight (layout.meter);
        const float half = (br.x - tl.x - ctx.s (1.0f)) * 0.5f;
        dw::meter (ctx, tl, { tl.x + half, br.y }, shown.meterL.displayed, shown.meterL.peak);
        dw::meter (ctx, { br.x - half, tl.y }, br, shown.meterR.displayed, shown.meterR.peak);
        bus.note ("meter", layout.meter);
    }
    if (! layout.peakReadout.isEmpty())
    {
        const auto tl = bus.topLeft (layout.peakReadout), br = bus.bottomRight (layout.peakReadout);
        const float hold = std::max (shown.meterL.peak, shown.meterR.peak);
        drawPeakReadout (ctx, tl, br, 10.0f, hold, shown.peakReadout.text);
        bus.note ("peak", layout.peakReadout);
    }
}

void BusStripView::openColourMenu (BusContext& bus)
{
    bus.showMenu (menus::busNameMenu (bus.frame.services, index));
}

void BusStripView::openEqMenu (BusContext& bus)
{
    bus.showMenu (menus::busEqSectionMenu (bus.frame.controller, bus.frame.services, index));
}

void BusStripView::openLearnMenu (BusContext& bus, int target, int learnIndex)
{
    bus.showMenu (menus::learnMenu (bus.frame.session, static_cast<MidiBindingTarget> (target), learnIndex));
}

void BusStripView::stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model) const
{
    const auto& source = session.bus (index);
    const auto& strip = source.strip;
    const auto& shown = model.bus (index);
    const auto meterStep = [] (float db) { return static_cast<int> (std::lround (std::max (db, -100.0f) * 2.0f)); };
    const auto needleStep = [] (float position) { return static_cast<int> (std::lround (position * 512.0f)); };
    hash.add (source.name).add (source.colour)
        .add (strip.automationMode.load (kRelaxed)).add (strip.eqEnabled.load (kRelaxed))
        .add (strip.compEnabled.load (kRelaxed)).add (strip.mute.load (kRelaxed)).add (strip.solo.load (kRelaxed));
    for (int knob = 0; knob < buseq::knobCount; ++knob)
        hash.add (buseq::value (session, index, knob));
    hash.add (meterStep (shown.meterL.displayed)).add (meterStep (shown.meterL.peak))
        .add (meterStep (shown.meterR.displayed)).add (meterStep (shown.meterR.peak))
        .add (std::string (shown.peakReadout.text))
        .add (needleStep (shown.vuL.position)).add (needleStep (shown.vuR.position)).add (shown.vuPeakLit)
        .add (shown.faderDb).add (shown.pan).add (shown.mute)
        .add (renaming).add (typing).add (faderHeld).add (panHeld);
    if (compSection != nullptr) compSection->stamp (hash, session, model, index);
}
} // namespace duskstudio::console
