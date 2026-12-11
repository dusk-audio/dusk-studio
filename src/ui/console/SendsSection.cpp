#include "SendsSection.h"

#include "ConsoleMenus.h"
#include "ValueText.h"
#include "../AuxSendText.h"
#include "../imgui/DuskTheme.h"
#include "../imgui/PanelText.h"
#include "../../foundation/Text.h"

#include <algorithm>
#include <cctype>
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
using P = ChannelStripParams;

AutomationParam sendControl (int send) noexcept
{
    return (AutomationParam) ((int) AutomationParam::AuxSend1 + send);
}

void submitSend (ConsoleController& controller, int track, int send, Gesture gesture, float db)
{
    controller.submit (Command::setControlOf (Strip::channel, track, sendControl (send), gesture, db));
}

// A click, a typed value or a reset: one whole gesture, so TOUCH records it as a
// drag that let go at once.
void setSend (ConsoleController& controller, int track, int send, float fromDb, float toDb)
{
    submitSend (controller, track, send, Gesture::begin, fromDb);
    submitSend (controller, track, send, Gesture::value, toDb);
    submitSend (controller, track, send, Gesture::end, 0.0f);
}

std::string sendId (int send, const char* suffix = "")
{
    return "aux.send" + std::to_string (send + 1) + suffix;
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
} // namespace

namespace sends
{
const dw::Range& knobRange()
{
    static const auto range = dw::Range::withMidPoint ((float) P::kAuxSendMinDb, (float) P::kAuxSendMaxDb, -12.0f)
                                  .withInterval (0.1f);
    return range;
}

float knobDb (float stored) noexcept
{
    return std::clamp (stored, P::kAuxSendMinDb, P::kAuxSendMaxDb);
}

float storedDb (float knob) noexcept
{
    return auxSendIsOff (knob) ? P::kAuxSendOffDb : std::clamp (knob, P::kAuxSendMinDb, P::kAuxSendMaxDb);
}

bool parseTyped (const char* text, float& value, void*)
{
    if (text == nullptr) return false;
    const std::string typed (text);
    const bool off = dusk::text::toLowerCase (dusk::text::trim (typed)) == "off";
    const bool number = std::any_of (typed.begin(), typed.end(), [] (char c) { return std::isdigit ((unsigned char) c) != 0; });
    if (! off && ! number) return false;
    value = knobDb ((float) auxSendFromText (typed));
    return true;
}

ImU32 colour (int send) noexcept
{
    return imgui::consolePalette().auxFill[std::clamp (send, 0, 3)];
}

ImU32 captionColour (int send, const dw::Theme& theme) noexcept
{
    if (imgui::isLightTheme (theme))
    {
        static constexpr ImU32 ink[] {
            IM_COL32 (20, 65, 116, 255), IM_COL32 (68, 37, 92, 255),
            IM_COL32 (89, 56, 9, 255), IM_COL32 (22, 65, 36, 255)
        };
        return ink[std::clamp (send, 0, 3)];
    }
    return dw::brighter (colour (send), 0.2f);
}

ImU32 outline (bool preFader) noexcept
{
    return preFader ? imgui::consolePalette().auxPreOutline : 0;
}

std::string auxName (const std::string& typed)
{
    const auto name = dusk::text::trim (typed);
    std::size_t end = 0;
    for (int chars = 0; end < name.size() && chars < kAuxNameMaxChars; ++chars)
    {
        ++end;
        while (end < name.size() && (static_cast<unsigned char> (name[end]) & 0xc0) == 0x80) ++end;
    }
    return name.substr (0, end);
}

void fittedText (const dw::Context& ctx, ImFont* font, float size, ImVec2 tl, ImVec2 br, ImU32 ink, const char* text)
{
    const float width = br.x - tl.x;
    if (font == nullptr || text == nullptr || *text == 0 || width <= 0.0f) return;
    const float natural = font->CalcTextSizeA (size, FLT_MAX, 0.0f, text).x;
    std::string clipped;
    if (natural > width)
    {
        const float fit = width / natural;
        size *= std::max (0.5f, fit);
        if (fit < 0.5f)
        {
            clipped = imgui::panelText (text, font, size, width, "\xe2\x80\xa6");
            text = clipped.c_str();
        }
    }
    dw::text (ctx, font, size, { tl.x, tl.y + (br.y - tl.y - size) * 0.5f }, width, ink, text);
}
} // namespace sends

void SendsSection::startRename (const Session& session, int lane)
{
    if (lane < 0 || lane >= P::kNumAuxSends) return;
    std::snprintf (nameBuffer.data(), nameBuffer.size(), "%s", session.auxLane (lane).name.c_str());
    renaming = lane;
    renameFocus = true;
}

void SendsSection::sessionReplaced()
{
    renaming = -1;
    typing = false;
    held.fill (false);
}

void SendsSection::letGo (ConsoleController& controller, int track)
{
    renaming = -1;
    for (int send = 0; send < P::kNumAuxSends; ++send)
        if (std::exchange (held[(size_t) send], false))
            submitSend (controller, track, send, Gesture::end, 0.0f);
}

void SendsSection::draw (StripContext& strip)
{
    typing = false;
    if (! strip.layout.auxRow.isEmpty())
    {
        drawRow (strip);
        return;
    }
    // The pill stands in for the row, whose knobs and names went with it.
    letGo (strip.frame.controller, strip.track);
    if (! strip.layout.auxCompactPill.isEmpty())
        drawPill (strip);
}

void SendsSection::drawRow (StripContext& strip)
{
    const auto& palette = imgui::consolePalette();
    auto& ctx = strip.ctx();
    const auto& row = strip.layout.auxRow;
    const auto tl = strip.topLeft (row), br = strip.bottomRight (row);
    insetOutline (ctx, tl, br, 0.5f, palette.moduleRim, 3.0f, 0.8f);
    for (int send = 0; send < P::kNumAuxSends; ++send)
    {
        drawName (strip, send);
        drawSend (strip, send);
    }
    strip.note ("aux", row);
}

void SendsSection::drawName (StripContext& strip, int send)
{
    const auto& cell = strip.layout.auxIndex[(size_t) send];
    if (cell.isEmpty()) return;
    auto& ctx = strip.ctx();
    const auto& session = strip.frame.session;
    const auto tl = strip.topLeft (cell), br = strip.bottomRight (cell);
    const auto id = "##auxName" + std::to_string (send);
    if (renaming == send)
    {
        // Under the hit area's id the field would take over the double-click's held
        // press and close again when it lets go.
        const auto field = id + "Edit";
        const auto result = dw::textField (ctx, field.c_str(), tl, br, nameBuffer.data(), nameBuffer.size(), renameFocus);
        renameFocus = false;
        if (result.committed)
        {
            renaming = -1;
            const auto name = sends::auxName (nameBuffer.data());
            if (! name.empty() && name != session.auxLane (send).name && strip.frame.services.renameAux)
                strip.frame.services.renameAux (send, name);
        }
        else if (result.cancelled)
        {
            renaming = -1;
        }
    }
    else
    {
        sends::fittedText (ctx, ctx.fonts->captionBold, ctx.s (8.5f), tl, br, sends::captionColour (send, *ctx.theme),
                           session.auxLane (send).name.c_str());
        if (strip.frame.interactive)
        {
            dw::hitArea (ctx, id.c_str(), tl, br);
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked (ImGuiMouseButton_Left))
                startRename (session, send);
        }
    }
    strip.note (sendId (send, ".name"), cell);
}

void SendsSection::drawSend (StripContext& strip, int send)
{
    const auto& knobCell = strip.layout.auxKnob[(size_t) send];
    if (knobCell.isEmpty()) return;
    auto& ctx = strip.ctx();
    auto& controller = strip.frame.controller;
    const int track = strip.track;
    const auto& source = strip.frame.session.track (track).strip;
    const bool pre = source.auxSendPreFader[(size_t) send].load (kRelaxed);
    const float shownDb = strip.frame.model.channel (track).auxSendDb[(size_t) send];
    const bool live = strip.frame.interactive && ! strip.readLocked;

    const auto tl = strip.topLeft (knobCell), br = strip.bottomRight (knobCell);
    const ImVec2 centre { (tl.x + br.x) * 0.5f, (tl.y + br.y) * 0.5f };
    dw::KnobStyle style;
    style.fill = sends::colour (send);
    style.outline = sends::outline (pre);
    const auto id = "##" + sendId (send);
    const float knob = sends::knobDb (shownDb);
    const auto r = dw::knob (ctx, id.c_str(), centre, std::max ((br.x - tl.x) * 0.5f, ctx.s (4.0f)), knob,
                             sends::knobRange(), (float) P::kAuxSendMinDb, style);
    auto& isHeld = held[(size_t) send];
    if (live)
    {
        if (r.dragging && ! isHeld)
        {
            isHeld = true;
            submitSend (controller, track, send, Gesture::begin, shownDb);
        }
        if (r.changed)
        {
            if (isHeld) submitSend (controller, track, send, Gesture::value, sends::storedDb (r.value));
            else setSend (controller, track, send, shownDb, sends::storedDb (r.value));
        }
    }
    if (isHeld && ! r.dragging)
    {
        isHeld = false;
        submitSend (controller, track, send, Gesture::end, 0.0f);
    }
    if (r.dragging && ctx.drag != nullptr)
    {
        const auto dragged = valuetext::send (sends::storedDb (r.value));
        std::snprintf (ctx.drag->bubbleText, sizeof (ctx.drag->bubbleText), "%s", dragged.c_str());
        ctx.drag->bubbleAt = { br.x, centre.y };
    }
    if (strip.frame.interactive && r.rightClicked) openSendMenu (strip, send);
    strip.note (sendId (send), knobCell);

    const auto& valueCell = strip.layout.auxValue[(size_t) send];
    if (valueCell.isEmpty()) return;
    const auto caption = auxSendCaption (shownDb, pre);
    dw::ValueCodec codec;
    codec.parse = sends::parseTyped;
    dw::ValueEntryStyle entryStyle;
    entryStyle.font = ctx.fonts->labelBold;
    entryStyle.fontSize = 9.0f;
    entryStyle.minFit = 0.5f;
    entryStyle.colour = sends::captionColour (send, *ctx.theme);
    // The value keeps 5 px clear at each side, so "-20 PRE" sets smaller than a plain number.
    if (entryStyle.font != nullptr)
    {
        const float room = ctx.s (static_cast<float> (valueCell.w) - 10.0f);
        const float natural = entryStyle.font->CalcTextSizeA (ctx.s (entryStyle.fontSize), FLT_MAX, 0.0f,
                                                              caption.c_str()).x;
        if (room > 0.0f && natural > room) entryStyle.fontSize *= std::max (0.7f, room / natural);
    }
    auto entryCtx = ctx;
    if (! live) entryCtx.entry = nullptr;
    const auto valueId = id + ".value";
    const auto typed = dw::valueEntry (entryCtx, valueId.c_str(), strip.topLeft (valueCell),
                                       strip.bottomRight (valueCell), knob, caption.c_str(), codec, entryStyle);
    typing = typing || typed.editing;
    if (live && typed.committed) setSend (controller, track, send, shownDb, sends::storedDb (typed.value));
    strip.note (sendId (send, ".value"), valueCell);
}

void SendsSection::drawPill (StripContext& strip)
{
    auto& ctx = strip.ctx();
    const auto& pill = strip.layout.auxCompactPill;
    const int track = strip.track;
    const bool on = ! strip.frame.session.track (track).strip.auxSendsBypassed.load (kRelaxed);
    dw::PillStyle style;
    style.font = ctx.fonts->pillBold;
    const auto r = headerPill (ctx, "##auxPill", strip.topLeft (pill), strip.bottomRight (pill), "AUX", on, style,
                               strip.topLeft ({ strip.layout.headerLabelX, 0, 0, 0 }).x,
                               strip.topLeft ({ strip.area.w / 2, 0, 0, 0 }).x);
    if (strip.frame.interactive)
    {
        if (r.toggled)
            strip.frame.controller.submit (
                Command::setParameterOf ({ Parameter::Kind::auxSendsEnabled, track, 0 }, on ? 0.0f : 1.0f));
        if (r.labelClicked && strip.frame.services.toggleEditor)
            strip.frame.services.toggleEditor ({ EditorKind::channelSends, track });
        if (r.rightClicked) openSectionMenu (strip);
    }
    strip.note ("aux", pill);
    strip.note ("aux.enabled", leftPart (pill, 0.2f));
    strip.note ("aux.editor", rightPart (pill, 0.2f));
}

void SendsSection::openSendMenu (StripContext& strip, int send)
{
    const auto showMenu = strip.frame.showMenu;
    const auto at = strip.frame.pointer();
    std::function<void (dusk::MenuModel)> showLearn;
    if (showMenu) showLearn = [showMenu, at] (dusk::MenuModel learn) { showMenu (std::move (learn), at.x, at.y); };
    strip.showMenu (menus::sendMenu (strip.frame.session, strip.frame.model, strip.frame.controller, strip.track, send,
                                     std::move (showLearn)));
}

void SendsSection::openSectionMenu (StripContext& strip)
{
    std::function<void()> openEditor;
    if (const auto toggle = strip.frame.services.toggleEditor)
        openEditor = [toggle, track = strip.track] { toggle ({ EditorKind::channelSends, track }); };
    strip.showMenu (menus::sendsMenu (strip.frame.session, strip.frame.model, strip.frame.controller, strip.track,
                                      std::move (openEditor)));
}

void SendsSection::stamp (imgui::StampHash& hash, const Session& session, const ConsoleModel& model, int track) const
{
    const auto& source = session.track (track).strip;
    const auto& shown = model.channel (track);
    hash.add (source.auxSendsBypassed.load (kRelaxed));
    for (int send = 0; send < P::kNumAuxSends; ++send)
    {
        hash.add (static_cast<int> (std::lround (std::max (shown.auxSendDb[(size_t) send], P::kAuxSendOffDb) * 10.0f)))
            .add (source.auxSendPreFader[(size_t) send].load (kRelaxed))
            .add (session.auxLane (send).name)
            .add (held[(size_t) send]);
    }
    hash.add (renaming).add (typing);
}
} // namespace duskstudio::console
