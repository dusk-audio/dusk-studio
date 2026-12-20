#include "AuxSendsView.h"

#include "DuskTheme.h"
#include "../AuxSendText.h"
#include "../console/SendsSection.h"

#include <algorithm>
#include <cstdio>
#include <cmath>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;
namespace sends = console::sends;
using console::Gesture;
using P = ChannelStripParams;
constexpr auto kRelaxed = std::memory_order_relaxed;

constexpr float kInset = 10.0f;
constexpr float kTitleHeight = 16.0f;
constexpr float kTitleGap = 4.0f;
constexpr float kCaptionHeight = 14.0f;
constexpr ImU32 kTitleColour = IM_COL32 (0xe0, 0xe0, 0xe4, 0xff);
} // namespace

AuxSendsView::AuxSendsView (const Session& s, int t, AuxSendsActions a)
    : session (s), trackIndex (std::clamp (t, 0, SessionLayout::kNumTracks - 1)), actions (std::move (a))
{
}

float AuxSendsView::shownDb (int send) const noexcept
{
    return session.track (trackIndex).strip.liveAuxSendDb[(size_t) send].load (kRelaxed);
}

bool AuxSendsView::locked() const noexcept
{
    return session.track (trackIndex).automationMode.load (kRelaxed) == (int) AutomationMode::Read;
}

void AuxSendsView::startRename (int lane)
{
    std::snprintf (nameBuffer.data(), nameBuffer.size(), "%s", session.auxLane (lane).name.c_str());
    renaming = lane;
    renameFocus = true;
}

void AuxSendsView::sessionReplaced()
{
    renaming = -1;
    entry = {};
    held.fill (false);
}

std::optional<std::uint64_t> AuxSendsView::liveStamp()
{
    const auto& strip = session.track (trackIndex).strip;
    StampHash hash;
    hash.add (session.track (trackIndex).name).add (locked()).add (renaming).add (entry.editing);
    for (int send = 0; send < P::kNumAuxSends; ++send)
        hash.add (static_cast<int> (std::lround (std::max (shownDb (send), P::kAuxSendOffDb) * 10.0f)))
            .add (strip.auxSendPreFader[(size_t) send].load (kRelaxed))
            .add (session.auxLane (send).name)
            .add (held[(size_t) send]);
    return hash.value;
}

void AuxSendsView::draw (dw::Context& ctx, ImVec2 origin, ImVec2 size)
{
    ctx.entry = &entry;
    const float scale = ctx.scale;
    const auto at = [origin, scale] (float x, float y) { return ImVec2 { origin.x + x * scale, origin.y + y * scale }; };
    const float width = size.x / scale, height = size.y / scale;

    const bool light = isLightTheme (*ctx.theme);
    sends::fittedText (ctx, ctx.fonts->titleBold, ctx.s (12.0f), at (kInset, kInset), at (width - kInset, kInset + kTitleHeight),
                       light ? ctx.theme->textBright : kTitleColour, session.track (trackIndex).name.c_str());

    const float top = kInset + kTitleHeight + kTitleGap;
    const float columnWidth = (width - 2.0f * kInset) / (float) P::kNumAuxSends;
    const float columnHeight = std::max (1.0f, height - kInset - top);
    for (int send = 0; send < P::kNumAuxSends; ++send)
    {
        const float x = kInset + columnWidth * (float) send;
        const float knob = std::max (8.0f, std::min (columnWidth - 4.0f, columnHeight - 2.0f * kCaptionHeight - 4.0f));
        const float knobX = x + (columnWidth - knob) * 0.5f;
        const float knobY = top + kCaptionHeight + (columnHeight - 2.0f * kCaptionHeight - knob) * 0.5f;
        Column column;
        column.nameTl = at (x, top);
        column.nameBr = at (x + columnWidth, top + kCaptionHeight);
        column.knobTl = at (knobX, knobY);
        column.knobBr = at (knobX + knob, knobY + knob);
        column.valueTl = at (x, top + columnHeight - kCaptionHeight);
        column.valueBr = at (x + columnWidth, top + columnHeight);
        columns[(size_t) send] = column;
        ImGui::PushID (send);
        drawColumn (ctx, send, column);
        ImGui::PopID();
    }
}

void AuxSendsView::drawColumn (dw::Context& ctx, int send, const Column& column)
{
    const auto& strip = session.track (trackIndex).strip;
    const bool pre = strip.auxSendPreFader[(size_t) send].load (kRelaxed);
    const float db = shownDb (send);
    const bool live = ! locked();
    const auto submit = [this, send] (Gesture gesture, float amount)
    {
        if (actions.send) actions.send (send, gesture, amount);
    };

    if (renaming == send)
    {
        const auto result = dw::textField (ctx, "##nameEdit", column.nameTl, column.nameBr, nameBuffer.data(),
                                           nameBuffer.size(), renameFocus);
        renameFocus = false;
        if (result.committed)
        {
            renaming = -1;
            const auto name = sends::auxName (nameBuffer.data());
            if (! name.empty() && name != session.auxLane (send).name && actions.rename) actions.rename (send, name);
        }
        else if (result.cancelled)
        {
            renaming = -1;
        }
    }
    else
    {
        sends::fittedText (ctx, ctx.fonts->labelBold, ctx.s (11.0f), column.nameTl, column.nameBr,
                           sends::captionColour (send, *ctx.theme), session.auxLane (send).name.c_str());
        dw::hitArea (ctx, "##name", column.nameTl, column.nameBr);
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked (ImGuiMouseButton_Left)) startRename (send);
    }

    const bool light = isLightTheme (*ctx.theme);
    const ImVec2 centre { (column.knobTl.x + column.knobBr.x) * 0.5f, (column.knobTl.y + column.knobBr.y) * 0.5f };
    dw::KnobStyle style;
    style.fill = consolePalette (light).moduleKnob;
    style.outline = sends::outline (pre);
    const float knob = sends::knobDb (db);
    const auto r = dw::knob (ctx, "##send", centre, (column.knobBr.x - column.knobTl.x) * 0.5f, knob, sends::knobRange(),
                             (float) P::kAuxSendMinDb, style);
    auto& isHeld = held[(size_t) send];
    if (live)
    {
        if (r.dragging && ! isHeld)
        {
            isHeld = true;
            submit (Gesture::begin, db);
        }
        if (r.changed)
        {
            if (! isHeld) submit (Gesture::begin, db);
            submit (Gesture::value, sends::storedDb (r.value));
            if (! isHeld) submit (Gesture::end, 0.0f);
        }
    }
    if (isHeld && ! r.dragging)
    {
        isHeld = false;
        submit (Gesture::end, 0.0f);
    }
    if (r.dragging && ctx.drag != nullptr)
    {
        const auto dragged = auxSendValueText (sends::storedDb (r.value));
        std::snprintf (ctx.drag->bubbleText, sizeof (ctx.drag->bubbleText), "%s", dragged.c_str());
        ctx.drag->bubbleAt = { column.knobBr.x, centre.y };
    }

    const auto caption = auxSendCaption (db, pre);
    dw::ValueCodec codec;
    codec.parse = sends::parseTyped;
    dw::ValueEntryStyle entryStyle;
    entryStyle.font = ctx.fonts->labelBold;
    entryStyle.minFit = 0.5f;
    entryStyle.colour = light ? ctx.theme->textValue : IM_COL32 (0xd8, 0xd8, 0xd8, 0xff);
    auto entryCtx = ctx;
    if (! live) entryCtx.entry = nullptr;
    const auto typed = dw::valueEntry (entryCtx, "##value", column.valueTl, column.valueBr, knob, caption.c_str(), codec,
                                       entryStyle);
    if (live && typed.committed)
    {
        submit (Gesture::begin, db);
        submit (Gesture::value, sends::storedDb (typed.value));
        submit (Gesture::end, 0.0f);
    }
}

bool AuxSendsView::rectFor (const std::string& control, ImVec2& min, ImVec2& max) const
{
    if (control.rfind ("send", 0) != 0 || control.size() < 5) return false;
    const int send = control[4] - '1';
    if (send < 0 || send >= P::kNumAuxSends) return false;
    const auto& column = columns[(size_t) send];
    const auto suffix = control.substr (5);
    if (suffix.empty()) { min = column.knobTl; max = column.knobBr; }
    else if (suffix == ".name") { min = column.nameTl; max = column.nameBr; }
    else if (suffix == ".value") { min = column.valueTl; max = column.valueBr; }
    else return false;
    return max.x > min.x && max.y > min.y;
}

bool AuxSendsView::controlPointForScenario (const std::string& control, ImVec2& point, float position) const
{
    ImVec2 min, max;
    if (! rectFor (control, min, max)) return false;
    point = { (min.x + max.x) * 0.5f, min.y + (max.y - min.y) * std::clamp (position, 0.0f, 1.0f) };
    return true;
}

bool AuxSendsView::controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const
{
    return rectFor (control, min, max);
}
} // namespace duskstudio::imgui
