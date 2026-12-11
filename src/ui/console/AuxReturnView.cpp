#include "AuxReturnView.h"

#include "SendsSection.h"
#include "ValueText.h"
#include "../a11y/AccessibilityBridge.h"
#include "../imgui/DuskTheme.h"
#include "../imgui/PanelText.h"
#include "../../foundation/Text.h"
#include "../../session/MidiBindings.h"

// The focus ring, Tab stops and key ownership are only in Dear ImGui's internal
// header, which this target's warning set would otherwise flag.
#if defined (__GNUC__)
 #pragma GCC diagnostic push
 #pragma GCC diagnostic ignored "-Wsign-conversion"
#endif
#include <DearImGui/imgui_internal.h>
#if defined (__GNUC__)
 #pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <utility>

namespace duskstudio::console
{
namespace
{
namespace dw = DuskWidgets;
using Control = AuxReturnView::Control;

constexpr ImU32 kLaneFill = IM_COL32 (0x18, 0x18, 0x20, 0xff);
constexpr ImU32 kPlateFill = IM_COL32 (0x14, 0x14, 0x18, 0xff);
constexpr ImU32 kPlateEdge = IM_COL32 (0x2a, 0x2a, 0x2e, 0xff);
constexpr ImU32 kName = IM_COL32 (0xff, 0xff, 0xff, 0xff);
constexpr ImU32 kBox = IM_COL32 (0x20, 0x20, 0x24, 0xff);
constexpr ImU32 kBoxHover = IM_COL32 (0x2a, 0x2a, 0x30, 0xff);
constexpr ImU32 kBoxEdge = IM_COL32 (0x40, 0x40, 0x48, 0xff);
constexpr ImU32 kBoxText = IM_COL32 (0xe0, 0xe0, 0xe4, 0xff);
constexpr ImU32 kArrow = IM_COL32 (0xa0, 0xa0, 0xa8, 0xff);
constexpr ImU32 kMeterBack = IM_COL32 (0x1c, 0x1c, 0x22, 0xff);
constexpr ImU32 kMeterEdge = IM_COL32 (0x34, 0x34, 0x3c, 0xff);
constexpr ImU32 kZeroTick = IM_COL32 (0xd0, 0x40, 0x40, 0xc0);
constexpr ImU32 kMinus20Tick = IM_COL32 (0xff, 0xff, 0xff, 0x60);
constexpr ImU32 kMeterLegend = IM_COL32 (0x70, 0x70, 0x7a, 0xff);
constexpr ImU32 kFocus = IM_COL32 (0x6a, 0x5a, 0xa0, 0xff);
// What READ lays over the fader and M, which then take no input.
constexpr ImU32 kLockedVeil = IM_COL32 (0x14, 0x14, 0x18, 0x80);
constexpr float kKeyStepDb = 0.5f;
constexpr float kFineKeyStepDb = 0.1f;

constexpr ImU32 kHelpFill = IM_COL32 (0x20, 0x20, 0x28, 0xff);
constexpr ImU32 kHelpEdge = IM_COL32 (0x8e, 0x98, 0x9b, 0xff);
constexpr ImU32 kHelpText = IM_COL32 (0xe0, 0xe0, 0xe0, 0xff);
constexpr const char* kMuteHelp = "Mute this AUX return lane";
constexpr const char* kAutomationHelp = "Automation mode: Off / Read / Write / Touch";
constexpr const char* kOutputHelp = "Send this AUX lane to a hardware output pair for a headphone / cue mix. "
                                    "Enable extra outputs in Audio settings first.";

constexpr Control kStops[] { Control::name, Control::mute, Control::automation, Control::output, Control::fader };

ImU32 fromArgb (std::uint32_t c)
{
    return IM_COL32 ((c >> 16) & 255, (c >> 8) & 255, c & 255, (c >> 24) & 255);
}

const dw::Range& faderRange()
{
    static const auto range = dw::Range::withMidPoint (ChannelStripParams::kFaderMinDb, ChannelStripParams::kFaderMaxDb,
                                                       -12.0f).withInterval (0.1f);
    return range;
}

bool parseFader (const char* text, float& value, void*)
{
    value = static_cast<float> (valuetext::faderFromText (text != nullptr ? text : ""));
    return std::isfinite (value);
}

const char* stopId (Control control)
{
    switch (control)
    {
        case Control::name: return "##stop-name";
        case Control::mute: return "##stop-mute";
        case Control::automation: return "##stop-automation";
        case Control::output: return "##stop-output";
        case Control::fader: return "##stop-fader";
        case Control::faderValue:
        case Control::meter: break;
    }
    return "##stop-meter";
}

const char* controlName (Control control)
{
    switch (control)
    {
        case Control::name: return "name";
        case Control::mute: return "mute";
        case Control::automation: return "automation";
        case Control::output: return "output";
        case Control::fader: return "fader";
        case Control::faderValue: return "fader.value";
        case Control::meter: break;
    }
    return "meter";
}

std::optional<Control> controlNamed (const std::string& name)
{
    for (const auto control : { Control::name, Control::mute, Control::automation, Control::output, Control::fader,
                                Control::faderValue, Control::meter })
        if (name == controlName (control)) return control;
    return std::nullopt;
}

const Rect& areaOf (const auxlane::ReturnLayout& laid, Control control)
{
    switch (control)
    {
        case Control::name: return laid.name;
        case Control::mute: return laid.mute;
        case Control::automation: return laid.automation;
        case Control::output: return laid.output;
        case Control::fader: return laid.fader;
        case Control::faderValue: return laid.faderValue;
        case Control::meter: break;
    }
    return laid.meter;
}

bool rightReleasedOver (ImVec2 tl, ImVec2 br)
{
    return ImGui::IsMouseHoveringRect (tl, br) && ImGui::IsMouseReleased (ImGuiMouseButton_Right);
}

std::string meterText (float fraction)
{
    if (fraction <= 0.0f) return "-INF dB";
    const float db = auxlane::kMeterMinDb + fraction * (auxlane::kMeterMaxDb - auxlane::kMeterMinDb);
    return dusk::text::format ("%.1f dB", static_cast<double> (db));
}
} // namespace

AuxReturnView::AuxReturnView (std::shared_ptr<auxlane::ReturnController> c, AuxReturnViewHost h)
    : controller (std::move (c)), host (std::move (h))
{
    laid = controller->layout();
}

ImVec2 AuxReturnView::preferredSize() const
{
    const auto plate = controller->layout().plate;
    return { static_cast<float> (plate.w), static_cast<float> (plate.h) };
}

ImVec2 AuxReturnView::at (int x, int y) const noexcept
{
    return { drawnOrigin.x + static_cast<float> (x) * drawnScale, drawnOrigin.y + static_cast<float> (y) * drawnScale };
}

void AuxReturnView::startRename()
{
    std::snprintf (nameBuffer.data(), nameBuffer.size(), "%s", controller->auxLane().name.c_str());
    renaming = true;
    renameFocus = true;
}

bool AuxReturnView::pressesOnKey() const noexcept
{
    return reportedFocus.has_value() && *reportedFocus != Control::fader;
}

bool AuxReturnView::claimsShortcut (imgui::ShellShortcut shortcut) const
{
    return shortcut == imgui::ShellShortcut::playStop && pressesOnKey();
}

bool AuxReturnView::keepsKey (const imgui::KeyChord& chord) const
{
    if (chord.command() || chord.alt) return false;
    if (chord.key == ImGuiKey_Tab) return true;
    if (reportedFocus == Control::fader) return chord.key == ImGuiKey_UpArrow || chord.key == ImGuiKey_DownArrow;
    static constexpr ImGuiKey kPressKeys[] { ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Space };
    return pressesOnKey()
        && std::find (std::begin (kPressKeys), std::end (kPressKeys), chord.key) != std::end (kPressKeys);
}

void AuxReturnView::focusLost()
{
    if (! faderHeld) return;
    faderHeld = false;
    controller->endFader();
}

void AuxReturnView::commitEdits()
{
    if (renaming)
    {
        renaming = false;
        controller->rename (sends::auxName (nameBuffer.data()));
    }
    if (entry.editing != 0)
    {
        float db = 0.0f;
        // The field opens on the rounded readout, so only typed text may move the fader.
        if (entry.edited && entry.text[0] != 0 && ! controller->readLocked() && parseFader (entry.text, db, nullptr))
            controller->setFaderDb (db);
        entry = {};
    }
    focusLost();
}

void AuxReturnView::sessionReplaced()
{
    renaming = false;
    entry = {};
    focusLost();
}

std::optional<std::uint64_t> AuxReturnView::liveStamp()
{
    controller->sample();
    const float meterPixels = static_cast<float> (laid.meter.h) * std::max (1.0f, drawnScale);
    imgui::StampHash hash;
    for (const float fraction : { controller->meterLeft(), controller->meterRight() })
        hash.add (static_cast<int> (std::lround (fraction * meterPixels))).add (auxlane::meterZone (fraction));
    hash.add (controller->auxLane().name).add (controller->outputLabel())
        .add (controller->automationMode()).add (controller->muteShown()).add (controller->faderDb())
        .add (renaming).add (typing).add (faderHeld).add (entry.editing)
        .add (reportedFocus.has_value()).add (static_cast<int> (reportedFocus.value_or (Control::meter)))
        .add (hoveredHelp);
    // The help waits for the pointer to rest, which takes frames the stamp would not ask for.
    if (awaitingHelp) return std::nullopt;
    return hash.value;
}

void AuxReturnView::draw (dw::Context& ctx, ImVec2 origin, ImVec2 size)
{
    drawnOrigin = origin;
    drawnScale = ctx.scale;
    controller->setSize (static_cast<int> (std::lround (size.x / ctx.scale)),
                         static_cast<int> (std::lround (size.y / ctx.scale)));
    laid = controller->layout();
    ctx.entry = &entry;
    typing = false;
    hoveredHelp = nullptr;
    awaitingHelp = false;

    auto& dl = *ctx.dl;
    dl.AddRectFilled (origin, { origin.x + size.x, origin.y + size.y }, kLaneFill);
    dl.AddRectFilled (topLeft (laid.plate), bottomRight (laid.plate), kPlateFill, ctx.s (4.0f));
    dl.AddRect (topLeft (laid.plate), bottomRight (laid.plate), kPlateEdge, ctx.s (4.0f), 0, ctx.s (1.0f));

    ImGui::PushID ("auxReturn");
    ImGui::PushStyleColor (ImGuiCol_NavCursor, ImGui::ColorConvertU32ToFloat4 (kFocus));
    drawName (ctx);
    drawSwitches (ctx);
    drawFader (ctx);
    drawMeter (ctx);
    reportFocus();
    ImGui::PopStyleColor();
    ImGui::PopID();
    drawHelp (ctx);
}

void AuxReturnView::drawHelp (dw::Context& ctx)
{
    if (hoveredHelp == nullptr) return;
    ImFont* const font = ctx.fonts->label != nullptr ? ctx.fonts->label : ImGui::GetFont();
    const float px = ctx.s (11.0f), pad = ctx.s (5.0f);
    const float wrap = std::max (ctx.s (40.0f), ctx.s (static_cast<float> (laid.plate.w - 12)) - 2.0f * pad);
    const auto text = font->CalcTextSizeA (px, wrap, wrap, hoveredHelp);
    const auto box = auxlane::helpBox (laid, hoveredRect, static_cast<int> (std::ceil ((text.x + 2.0f * pad) / drawnScale)),
                                       static_cast<int> (std::ceil ((text.y + 2.0f * pad) / drawnScale)));
    const auto tl = topLeft (box), br = bottomRight (box);
    ctx.dl->AddRectFilled (tl, br, kHelpFill, ctx.s (3.0f));
    ctx.dl->AddRect ({ tl.x + 0.5f, tl.y + 0.5f }, { br.x - 0.5f, br.y - 0.5f }, kHelpEdge, ctx.s (3.0f), 0,
                     ctx.s (1.0f));
    ctx.dl->AddText (font, px, { std::round (tl.x + pad), std::round (tl.y + pad) }, kHelpText, hoveredHelp, nullptr,
                     wrap);
    shownHelpBox = box;
}

bool AuxReturnView::stop (Control control, const Rect& r)
{
    if (r.isEmpty()) return false;
    const ImRect bounds (topLeft (r), bottomRight (r));
    ImGui::ItemAdd (bounds, ImGui::GetID (stopId (control)));
    return ImGui::IsItemFocused()
        && (ImGui::IsKeyPressed (ImGuiKey_Enter, false) || ImGui::IsKeyPressed (ImGuiKey_KeypadEnter, false)
            || ImGui::IsKeyPressed (ImGuiKey_Space, false));
}

void AuxReturnView::ring (Control control, const Rect& r)
{
    if (! r.isEmpty()) ImGui::RenderNavCursor (ImRect (topLeft (r), bottomRight (r)), ImGui::GetID (stopId (control)));
}

void AuxReturnView::reportFocus()
{
    std::optional<Control> now;
    if (GImGui->NavCursorVisible && GImGui->NavId != 0)
        for (const auto control : kStops)
            if (ImGui::GetID (stopId (control)) == GImGui->NavId) now = control;
    reportedFocus = now;
}

void AuxReturnView::hover (const char* help, const Rect& r)
{
    if (! ImGui::IsMouseHoveringRect (topLeft (r), bottomRight (r))) return;
    if (ImGui::IsItemHovered (ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
    {
        hoveredHelp = help;
        hoveredRect = r;
    }
    else if (! ImGui::IsAnyMouseDown() && ! GImGui->NavCursorVisible)
    {
        awaitingHelp = true;
    }
}

void AuxReturnView::pressList (Control control)
{
    // The view hears of a press a little after the menu's watch for presses outside
    // it has, so the list can have closed just before the press that closed it.
    static constexpr auto kSeenLate = std::chrono::milliseconds (250);
    const auto at = std::exchange (pressedAt, std::nullopt);
    auto wasOpen = lists->open;
    if (wasOpen.has_value())
    {
        lists->open.reset();
        if (host.closeMenu) host.closeMenu();
    }
    else if (at.has_value() && lists->dismissed.has_value() && lists->dismissedAt + kSeenLate >= *at)
    {
        wasOpen = lists->dismissed;
    }
    lists->dismissed.reset();
    if (wasOpen == control || ! host.showMenu) return;
    auto menu = control == Control::automation ? controller->automationMenu() : controller->outputMenu();
    if (menu.empty()) return;
    const auto& r = control == Control::automation ? laid.automation : laid.output;
    lists->open = control;
    host.showMenu (std::move (menu), r.x, r.y, r.bottom(), [weak = std::weak_ptr<Lists> (lists), control] (int id)
    {
        const auto watched = weak.lock();
        if (watched == nullptr || watched->open != control) return;
        if (id != 0)
        {
            watched->open.reset();
            return;
        }
        watched->dismissed = std::exchange (watched->open, std::nullopt);
        watched->dismissedAt = std::chrono::steady_clock::now();
    });
}

void AuxReturnView::showMenuAtPointer (dusk::MenuModel menu)
{
    const auto mouse = ImGui::GetIO().MousePos;
    const int x = static_cast<int> (std::lround ((mouse.x - drawnOrigin.x) / drawnScale));
    const int y = static_cast<int> (std::lround ((mouse.y - drawnOrigin.y) / drawnScale));
    if (host.showMenu && ! menu.empty()) host.showMenu (std::move (menu), x, y, y, {});
}

void AuxReturnView::drawName (dw::Context& ctx)
{
    const auto& r = laid.name;
    if (r.isEmpty()) return;
    const auto tl = topLeft (r), br = bottomRight (r);
    if (renaming)
    {
        // Its own id: under the hit area's, the field would take over the
        // double-click's held press and close again when it lets go.
        const auto result = dw::textField (ctx, "##renameField", tl, br, nameBuffer.data(), nameBuffer.size(),
                                           renameFocus);
        renameFocus = false;
        if (result.committed)
        {
            renaming = false;
            controller->rename (sends::auxName (nameBuffer.data()));
        }
        else if (result.cancelled)
        {
            renaming = false;
        }
        return;
    }

    static constexpr const char* kEllipsis = "\xe2\x80\xa6";
    const auto& name = controller->auxLane().name;
    const float size = ctx.s (14.0f), width = br.x - tl.x;
    auto* font = ctx.fonts->titleBold;
    auto shown = imgui::panelText (name, font, size, width, kEllipsis);
    imgui::GlyphTally glyphs;
    glyphs.add (font, shown);
    if (glyphs.missing > 0)
    {
        font = imgui::nameFace (*ctx.fonts);
        shown = imgui::panelText (name, font, size, width, kEllipsis);
    }
    if (font != nullptr)
        ctx.dl->AddText (font, size, { std::round (tl.x), std::round ((tl.y + br.y - size) * 0.5f) }, kName, shown.c_str());
    const bool keyed = stop (Control::name, r);
    dw::hitArea (ctx, "##name", tl, br);
    if (keyed || (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked (ImGuiMouseButton_Left))) startRename();
    ring (Control::name, r);
}

void AuxReturnView::drawSwitches (dw::Context& ctx)
{
    const bool locked = controller->readLocked();

    if (! laid.mute.isEmpty())
    {
        const auto tl = topLeft (laid.mute), br = bottomRight (laid.mute);
        const bool muted = controller->muteShown();
        const bool keyed = stop (Control::mute, laid.mute);
        dw::ButtonStyle style;
        style.onFill = imgui::consolePalette().muteOn;
        style.fontSize = 11.0f;
        if (locked) ImGui::BeginDisabled();
        const auto r = dw::textButton (ctx, "##mute", tl, br, "M", muted, style);
        if (locked) ImGui::EndDisabled();
        hover (kMuteHelp, laid.mute);
        if (! locked && (r.clicked || keyed)) controller->setMuted (! muted);
        if (rightReleasedOver (tl, br)) showMenuAtPointer (controller->learnMenu (MidiBindingTarget::AuxLaneMute));
        if (locked) ctx.dl->AddRectFilled (tl, br, kLockedVeil, ctx.s (2.0f));
        ring (Control::mute, laid.mute);
    }

    if (! laid.automation.isEmpty())
    {
        const bool keyed = stop (Control::automation, laid.automation);
        const int mode = controller->automationMode();
        const auto r = dw::textButton (ctx, "##automation", topLeft (laid.automation), bottomRight (laid.automation),
                                       auxlane::automationLabel (mode), false, imgui::automationModeStyle (mode, *ctx.theme));
        if (ImGui::IsItemActivated()) pressedAt = std::chrono::steady_clock::now();
        hover (kAutomationHelp, laid.automation);
        if (keyed) pressedAt.reset();
        if (r.clicked || r.rightClicked || keyed) pressList (Control::automation);
        ring (Control::automation, laid.automation);
    }

    if (! laid.output.isEmpty())
    {
        const auto tl = topLeft (laid.output), br = bottomRight (laid.output);
        const bool keyed = stop (Control::output, laid.output);
        const bool over = dw::hitArea (ctx, "##output", tl, br);
        if (ImGui::IsItemActivated()) pressedAt = std::chrono::steady_clock::now();
        const bool clicked = over && ImGui::IsItemDeactivated();
        hover (kOutputHelp, laid.output);
        auto& dl = *ctx.dl;
        dl.AddRectFilled (tl, br, over ? kBoxHover : kBox, ctx.s (3.0f));
        dl.AddRect ({ tl.x + 0.5f, tl.y + 0.5f }, { br.x - 0.5f, br.y - 0.5f }, kBoxEdge, ctx.s (3.0f), 0,
                    ctx.s (1.0f));
        const float arrowX = br.x - ctx.s (9.0f);
        const float arrowY = (tl.y + br.y) * 0.5f;
        dl.AddTriangleFilled ({ arrowX - ctx.s (3.5f), arrowY - ctx.s (1.5f) },
                              { arrowX + ctx.s (3.5f), arrowY - ctx.s (1.5f) }, { arrowX, arrowY + ctx.s (2.5f) },
                              kArrow);
        ImFont* const font = ctx.fonts->label != nullptr ? ctx.fonts->label : ImGui::GetFont();
        const float px = ctx.s (11.0f);
        const float room = std::max (0.0f, arrowX - ctx.s (6.0f) - (tl.x + ctx.s (5.0f)));
        const auto shown = imgui::panelText (controller->outputLabel(), font, px, room, "...");
        dl.AddText (font, px, { std::round (tl.x + ctx.s (5.0f)), std::round ((tl.y + br.y - px) * 0.5f) }, kBoxText,
                    shown.c_str());
        if (keyed) pressedAt.reset();
        if (clicked || keyed) pressList (Control::output);
        ring (Control::output, laid.output);
    }
}

void AuxReturnView::drawFader (dw::Context& ctx)
{
    const bool locked = controller->readLocked();
    const float shown = controller->faderDb();
    if (std::abs (shown - valueTextDb) > 1.0e-4f)
    {
        valueTextDb = shown;
        valueText = valuetext::fader (shown);
    }

    if (! laid.fader.isEmpty())
    {
        const auto tl = topLeft (laid.fader), br = bottomRight (laid.fader);
        stop (Control::fader, laid.fader);
        // Up and Down belong to the ringed fader rather than to moving the ring.
        const auto stopItem = ImGui::GetItemID();
        if (! locked && ImGui::IsItemFocused() && GImGui->NavCursorVisible)
        {
            const float step = ImGui::GetIO().KeyShift ? kFineKeyStepDb : kKeyStepDb;
            for (const auto key : { ImGuiKey_UpArrow, ImGuiKey_DownArrow })
            {
                ImGui::SetKeyOwner (key, stopItem);
                if (ImGui::IsKeyPressed (key, ImGuiInputFlags_Repeat, stopItem))
                    controller->setFaderDb (shown + (key == ImGuiKey_UpArrow ? step : -step));
            }
        }

        dw::FaderStyle style;
        style.valueText = valueText.c_str();
        style.gutterLeft = tl.x + ctx.s (2.0f);
        if (locked) ImGui::BeginDisabled();
        const auto r = dw::fader (ctx, "##fader", tl, br, shown, faderRange(), 0.0f, style);
        drawnFaderRange = std::array<float, 2> { faderRange().fromNorm (0.0f), faderRange().fromNorm (1.0f) };
        if (locked) ImGui::EndDisabled();
        if (! locked)
        {
            if (r.dragging && ! faderHeld)
            {
                faderHeld = true;
                controller->beginFader();
            }
            if (r.changed)
            {
                if (faderHeld) controller->moveFader (r.value);
                else controller->setFaderDb (r.value);
            }
        }
        if (faderHeld && ! r.dragging)
        {
            faderHeld = false;
            controller->endFader();
        }
        if (rightReleasedOver (tl, br)) showMenuAtPointer (controller->learnMenu (MidiBindingTarget::AuxLaneFader));
        if (locked) ctx.dl->AddRectFilled (tl, br, kLockedVeil, ctx.s (2.0f));
        ring (Control::fader, laid.fader);
    }

    if (! laid.faderValue.isEmpty())
    {
        dw::ValueCodec codec;
        codec.parse = parseFader;
        dw::ValueEntryStyle entryStyle;
        entryStyle.fontSize = 10.0f;
        auto readout = ctx;
        if (locked) readout.entry = nullptr;
        const auto r = dw::valueEntry (readout, "##faderValue", topLeft (laid.faderValue),
                                       bottomRight (laid.faderValue), shown, valueText.c_str(), codec, entryStyle);
        typing = typing || r.editing;
        if (! locked && r.committed) controller->setFaderDb (r.value);
    }
}

void AuxReturnView::drawMeter (dw::Context& ctx)
{
    const auto& r = laid.meter;
    if (r.isEmpty()) return;
    auto& dl = *ctx.dl;
    const auto tl = topLeft (r), br = bottomRight (r);
    dl.AddRectFilled (tl, br, kMeterBack, ctx.s (2.0f));
    dl.AddRect ({ tl.x + 0.5f, tl.y + 0.5f }, { br.x - 0.5f, br.y - 0.5f }, kMeterEdge, ctx.s (2.0f), 0, ctx.s (1.0f));

    const float w = br.x - tl.x, h = br.y - tl.y;
    const float columnWidth = (w - ctx.s (2.0f)) * 0.5f;
    drawnMeter = { controller->meterLeft(), controller->meterRight() };
    for (int column = 0; column < 2; ++column)
    {
        const float fraction = drawnMeter[(std::size_t) column];
        const float x = tl.x + ctx.s (1.0f) + columnWidth * static_cast<float> (column);
        if (fraction > 0.0f)
            dl.AddRectFilled ({ x, br.y - h * fraction }, { x + columnWidth, br.y },
                              fromArgb (auxlane::meterColour (fraction)));
    }

    const float zeroY = tl.y + h * (1.0f - auxlane::meterFraction (0.0f));
    dl.AddLine ({ tl.x, zeroY }, { br.x, zeroY }, kZeroTick, ctx.s (1.0f));
    const float minus20Y = tl.y + h * (1.0f - auxlane::meterFraction (-20.0f));
    dl.AddLine ({ tl.x, minus20Y }, { br.x, minus20Y }, kMinus20Tick, ctx.s (1.0f));

    ImFont* const font = ctx.fonts->caption != nullptr ? ctx.fonts->caption : ImGui::GetFont();
    const float px = ctx.s (9.0f);
    const float legendY = br.y - ctx.s (12.0f);
    dw::text (ctx, font, px, { tl.x + ctx.s (1.0f), legendY }, columnWidth, kMeterLegend, "L");
    dw::text (ctx, font, px, { tl.x + ctx.s (1.0f) + columnWidth, legendY }, columnWidth, kMeterLegend, "R");
}

bool AuxReturnView::controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const
{
    const auto named = controlNamed (control);
    if (drawnScale <= 0.0f || ! named.has_value()) return false;
    const auto& r = areaOf (laid, *named);
    if (r.isEmpty()) return false;
    min = topLeft (r);
    max = bottomRight (r);
    return true;
}

bool AuxReturnView::controlPointForScenario (const std::string& control, ImVec2& point, float position) const
{
    ImVec2 min, max;
    if (! controlRectForScenario (control, min, max)) return false;
    // Along a vertical control, from its bottom; across any other.
    const float along = std::clamp (position, 0.0f, 1.0f);
    if (control == "fader" || control == "meter")
        point = { (min.x + max.x) * 0.5f, max.y - (max.y - min.y) * along };
    else
        point = { min.x + (max.x - min.x) * along, (min.y + max.y) * 0.5f };
    return true;
}

std::string auxReturnNodeId (int lane, Control control)
{
    const std::string prefix = "aux." + std::to_string (lane) + ".";
    if (control == Control::fader) return prefix + "return";
    if (control == Control::faderValue) return prefix + "return.value";
    return prefix + controlName (control);
}

std::vector<a11y::Node> auxReturnNodes (const auxlane::ReturnController& c)
{
    const auto laid = c.layout();
    const int lane = c.lane();
    const std::string an = "Aux " + std::to_string (lane + 1);
    const std::string group = "aux." + std::to_string (lane);
    const bool locked = c.readLocked();
    const auto boundsOf = [] (const Rect& r)
    {
        return a11y::Bounds { (double) r.x, (double) r.y, (double) r.w, (double) r.h };
    };
    std::vector<a11y::Node> nodes;
    const auto add = [&] (Control control, a11y::Role role, std::string label, std::string help, unsigned actions)
        -> a11y::Node&
    {
        a11y::Node node;
        node.id = auxReturnNodeId (lane, control);
        node.parent = group;
        node.role = role;
        node.label = std::move (label);
        node.help = std::move (help);
        node.bounds = boundsOf (areaOf (laid, control));
        node.actions = actions;
        nodes.push_back (std::move (node));
        return nodes.back();
    };

    a11y::Node root;
    root.id = group;
    root.label = an;
    root.help = "Aux send/return lane " + std::to_string (lane + 1);
    root.bounds = boundsOf (laid.plate);
    nodes.push_back (std::move (root));

    add (Control::name, a11y::Role::text, an + " name", "Type a name to rename the lane",
         (unsigned) a11y::Action::setValueText).valueText = c.auxLane().name;

    auto& mute = add (Control::mute, a11y::Role::toggle, an + " mute", kMuteHelp,
                      (a11y::Action::press | a11y::Action::toggle) | a11y::Action::showMenu);
    mute.checked = c.muteShown();
    mute.valueText = c.muteShown() ? "On" : "Off";
    mute.enabled = ! locked;

    add (Control::automation, a11y::Role::button, an + " automation mode", kAutomationHelp,
         a11y::Action::press | a11y::Action::showMenu).valueText = auxlane::automationName (c.automationMode());
    add (Control::output, a11y::Role::button, an + " output", kOutputHelp,
         a11y::Action::press | a11y::Action::showMenu).valueText = c.outputLabel();

    auto& fader = add (Control::fader, a11y::Role::slider, an + " return fader", "Return level in decibels",
                       ((a11y::Action::setValue | a11y::Action::setValueText) | a11y::Action::increment)
                           | a11y::Action::decrement | a11y::Action::showMenu);
    fader.value = c.faderDb();
    fader.minimum = ChannelStripParams::kFaderMinDb;
    fader.maximum = ChannelStripParams::kFaderMaxDb;
    fader.step = 0.1;
    fader.valueText = valuetext::fader (c.faderDb());
    fader.enabled = ! locked;

    add (Control::meter, a11y::Role::meter, an + " output meter", "The lane's level before the master",
         0u).valueText = meterText (std::max (c.meterLeft(), c.meterRight()));
    return nodes;
}

a11y::ActionResult performAuxReturnAction (auxlane::ReturnController& c, const AuxReturnViewHost& host,
                                           const std::string& id, a11y::Action action, double value,
                                           const std::string& text)
{
    std::optional<Control> control;
    for (const auto candidate : kStops)
        if (auxReturnNodeId (c.lane(), candidate) == id) control = candidate;
    if (! control.has_value()) return a11y::ActionResult::unknownNode;

    const auto laid = c.layout();
    const auto menuAt = [&host] (dusk::MenuModel menu, const Rect& r)
    {
        if (host.showMenu && ! menu.empty()) host.showMenu (std::move (menu), r.x, r.y, r.bottom(), {});
    };
    if (*control == Control::name)
    {
        if (action != a11y::Action::setValueText) return a11y::ActionResult::unsupported;
        c.rename (sends::auxName (text));
        return a11y::ActionResult::done;
    }
    if (*control == Control::automation || *control == Control::output)
    {
        if (action != a11y::Action::press && action != a11y::Action::showMenu) return a11y::ActionResult::unsupported;
        menuAt (*control == Control::automation ? c.automationMenu() : c.outputMenu(), areaOf (laid, *control));
        return a11y::ActionResult::done;
    }
    if (action == a11y::Action::showMenu)
    {
        const bool mute = *control == Control::mute;
        menuAt (c.learnMenu (mute ? MidiBindingTarget::AuxLaneMute : MidiBindingTarget::AuxLaneFader),
                mute ? laid.mute : laid.fader);
        return a11y::ActionResult::done;
    }
    if (*control == Control::mute)
    {
        if (action != a11y::Action::press && action != a11y::Action::toggle) return a11y::ActionResult::unsupported;
        if (c.readLocked()) return a11y::ActionResult::disabled;
        c.setMuted (! c.muteShown());
        return a11y::ActionResult::done;
    }

    float db = c.faderDb();
    if (action == a11y::Action::setValue)
        db = static_cast<float> (value);
    else if (action == a11y::Action::setValueText)
        db = static_cast<float> (valuetext::faderFromText (text));
    else if (action == a11y::Action::increment || action == a11y::Action::decrement)
        db += action == a11y::Action::increment ? 0.1f : -0.1f;
    else
        return a11y::ActionResult::unsupported;
    if (! std::isfinite (db)) return a11y::ActionResult::badValue;
    if (c.readLocked()) return a11y::ActionResult::disabled;
    c.setFaderDb (db);
    return a11y::ActionResult::done;
}

void attachAuxReturnAccessibility (a11y::AccessibilityBridge& bridge,
                                   std::shared_ptr<auxlane::ReturnController> controller, AuxReturnViewHost host)
{
    std::weak_ptr<auxlane::ReturnController> weak = controller;
    bridge.setRefresh ([weak, &bridge, published = std::make_shared<std::vector<a11y::Node>>()]
    {
        const auto self = weak.lock();
        if (self == nullptr) return;
        auto nodes = auxReturnNodes (*self);
        if (! published->empty() && a11y::sameTree (nodes, *published)) return;
        *published = nodes;
        bridge.setTree (std::move (nodes), 1);
    });
    bridge.setActionHandler ([weak, host] (const std::string& id, std::uint64_t, a11y::Action action, double value,
                                           const std::string& text)
    {
        const auto self = weak.lock();
        return self != nullptr ? performAuxReturnAction (*self, host, id, action, value, text)
                               : a11y::ActionResult::unknownNode;
    });
}
} // namespace duskstudio::console
