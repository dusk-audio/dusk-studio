#include "PluginPickerView.h"
#include "DuskTheme.h"
#include "PanelControls.h"
#include "PanelText.h"
#include "../a11y/AccessibilityBridge.h"

#include <DearImGui/imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <charconv>
#include <system_error>
#include <cmath>
#include <cstring>
#include <iterator>
#include <optional>
#include <utility>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;
namespace pp = pluginpicker;

constexpr unsigned int kFill = 0x1a1a22ff;
constexpr unsigned int kTitle = 0xffffffff;
constexpr unsigned int kListFill = 0x141418ff;
constexpr unsigned int kHeaderFill = 0x1f1f26ff;
constexpr unsigned int kHeaderText = 0x9090a0ff;
constexpr unsigned int kRowHover = 0x2a2a36ff;
constexpr unsigned int kRowText = 0xdddde0ff;
constexpr unsigned int kEmptyText = 0x70707aff;
constexpr unsigned int kTrack = 0x202028ff;
constexpr unsigned int kThumb = 0x5a5a68ff;
constexpr unsigned int kFieldFill = 0x14141aff;
constexpr unsigned int kFieldEdge = 0x34343cff;
constexpr unsigned int kFieldText = 0xe0e0e4ff;
constexpr unsigned int kHint = 0x707078ff;
constexpr unsigned int kFocus = 0x6a5aa0ff;
constexpr float kTitleSize = 15.0f;
constexpr float kHeaderSize = 11.0f;
constexpr float kRowSize = 12.5f;
constexpr float kEmptySize = 12.0f;
constexpr std::size_t kFilterBytes = 256;
constexpr const char* kGroupHelp = "Toggle plugin list grouping between manufacturer and type.";
constexpr const char* kNoMatch = "No plugins match filter.";

ImU32 rgba (unsigned int hex)
{
    return IM_COL32 ((hex >> 24) & 0xff, (hex >> 16) & 0xff, (hex >> 8) & 0xff, hex & 0xff);
}

class PluginPickerViewImpl final : public DuskPanelView
{
public:
    PluginPickerViewImpl (std::shared_ptr<pp::Model> m, PluginPickerViewHost h)
        : model (std::move (m)), host (std::move (h)), field (kFilterBytes, '\0')
    {
    }

    ImVec2 preferredSize() const override
    {
        return ImVec2 (static_cast<float> (pp::kPanelWidth), static_cast<float> (pp::kPanelHeight));
    }

    bool wantsPlate() const override { return false; }
    bool followsAppearance() const override { return true; }
    bool marksMissingGlyphs() const override { return true; }
    bool capturesKeyboard() const override { return keyboardActive; }
    bool escapeDismisses() const override { return false; }
    bool takeDismissRequest() override { return std::exchange (dismissRequested, false); }
    // Space presses the button the focus ring is on, or is typed into the filter.
    bool claimsShortcut (ShellShortcut shortcut) const override
    {
        return shortcut == ShellShortcut::playStop && (keyboardActive || ringShown);
    }

    bool keepsKey (const KeyChord& chord) const override
    {
        static constexpr ImGuiKey kept[] { ImGuiKey_Tab, ImGuiKey_Enter, ImGuiKey_KeypadEnter };
        return ! chord.command() && ! chord.alt
            && std::find (std::begin (kept), std::end (kept), chord.key) != std::end (kept);
    }

    std::optional<std::uint64_t> liveStamp() override
    {
        StampHash stamp;
        stamp.add (model->stamp()).add (hovered.value_or (SIZE_MAX)).add (keyboardActive).add (ringShown);
        return stamp.value;
    }

    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override
    {
        const auto target = model->controlArea (control);
        if (drawnScale <= 0.0f || ! target.has_value())
            return false;
        min = at (target->x, target->y);
        max = at (target->x + target->width, target->y + target->height);
        return true;
    }

    bool controlPointForScenario (const std::string& control, ImVec2& point, float position) const override
    {
        ImVec2 min, max;
        if (! controlRectForScenario (control, min, max))
            return false;
        point = ImVec2 (min.x + (max.x - min.x) * std::clamp (position, 0.0f, 1.0f), (min.y + max.y) * 0.5f);
        return true;
    }

    void draw (dw::Context& ctx, ImVec2 origin, ImVec2 body) override
    {
        // A window shorter than the panel, at a large zoom, keeps the actions in view
        // and gives the list less room.
        if (ctx.scale > 0.0f)
            model->fitTo (static_cast<int> (std::lround (body.x / ctx.scale)),
                          static_cast<int> (std::lround (body.y / ctx.scale)));
        const auto& laid = model->laidOut();
        drawnOrigin = origin;
        drawnScale = ctx.scale;
        keyboardWasActive = keyboardActive;

        const bool light = isLightTheme (*ctx.theme);
        const auto& palette = consolePalette (light);
        const auto& theme = *ctx.theme;
        const ImU32 fillColour = light ? theme.panelFill : rgba (kFill);
        const ImU32 titleColour = light ? theme.textBright : rgba (kTitle);
        const ImU32 focusColour = light ? palette.focusRing : rgba (kFocus);

        ctx.dl->AddRectFilled (origin, ImVec2 (origin.x + body.x, origin.y + body.y), fillColour);
        auto fonts = *ctx.fonts;
        fonts.band = fonts.label = fonts.textEntry != nullptr ? fonts.textEntry : ImGui::GetFont();
        auto form = ctx;
        form.fonts = &fonts;
        ImFont* const face = nameFace (fonts);

        text (ctx, fonts.title != nullptr ? fonts.title : face, model->title(), laid.title, kTitleSize, titleColour);

        const ScopedFormStyle style (form);
        ImGui::PushStyleColor (ImGuiCol_NavCursor, ImGui::ColorConvertU32ToFloat4 (focusColour));
        drawFilter (ctx, light);
        if (button (form, "##picker-group", laid.group, model->groupingText().c_str()))
            model->toggleGrouping();
        formTooltip (kGroupHelp);
        drawList (ctx, face, light);
        for (const auto& action : laid.actions)
        {
            const auto id = "##picker-" + pp::actionName (action.action);
            if (button (form, id.c_str(), action.area, pp::actionLabel (action.action).c_str()) && host.pressed)
                host.pressed (action.action);
        }
        ImGui::PopStyleColor();

        if (! keyboardWasActive && ImGui::IsKeyPressed (ImGuiKey_Escape, false))
            dismissRequested = true;
        keyboardActive = ImGui::IsAnyItemActive() || ImGui::GetIO().WantTextInput;
        ringShown = GImGui->NavCursorVisible && GImGui->NavId != 0;
    }

private:
    ImVec2 at (int x, int y) const
    {
        return ImVec2 (drawnOrigin.x + static_cast<float> (x) * drawnScale,
                       drawnOrigin.y + static_cast<float> (y) * drawnScale);
    }

    void text (const dw::Context& ctx, ImFont* font, const std::string& shown, const pp::Rect& r, float size,
               ImU32 colour, bool centred = false) const
    {
        if (shown.empty() || font == nullptr)
            return;
        const float px = ctx.s (size);
        const float room = static_cast<float> (r.width) * drawnScale;
        const auto cut = panelText (shown, font, px, room, "...");
        const float width = font->CalcTextSizeA (px, FLT_MAX, 0.0f, cut.c_str()).x;
        const auto tl = at (r.x, r.y);
        const float x = centred ? tl.x + (room - width) * 0.5f : tl.x;
        const float y = tl.y + (static_cast<float> (r.height) * drawnScale - px) * 0.5f;
        ctx.dl->AddText (font, px, ImVec2 (std::round (x), std::round (y)), colour, cut.c_str());
    }

    // The form button answers only the pointer, so a navigation stop laid under it gives
    // Tab a place to land and Return or Space a press.
    bool button (dw::Context& form, const char* id, const pp::Rect& r, const char* label)
    {
        const ImRect bounds (at (r.x, r.y), at (r.x + r.width, r.y + r.height));
        const ImGuiID stop = ImGui::GetID (id);
        ImGui::ItemAdd (bounds, stop);
        const bool keyed = ImGui::IsItemFocused()
            && (ImGui::IsKeyPressed (ImGuiKey_Enter, false) || ImGui::IsKeyPressed (ImGuiKey_KeypadEnter, false)
                || ImGui::IsKeyPressed (ImGuiKey_Space, false));
        const bool clicked = formButton (form, (std::string (id) + "-face").c_str(), bounds.Min, bounds.Max, label);
        ImGui::RenderNavCursor (bounds, stop);
        return clicked || keyed;
    }

    void drawFilter (const dw::Context& ctx, bool light)
    {
        const auto& palette = consolePalette (light);
        const auto& theme = *ctx.theme;
        const ImU32 fieldFill = light ? theme.fieldFill : rgba (kFieldFill);
        const ImU32 fieldEdge = light ? theme.pillBorder : rgba (kFieldEdge);
        const ImU32 focusColour = light ? palette.focusRing : rgba (kFocus);
        const ImU32 fieldText = light ? theme.textBright : rgba (kFieldText);
        const ImU32 hintColour = light ? IM_COL32 (0x5c, 0x60, 0x66, 0xff) : rgba (kHint);

        const auto& r = model->laidOut().filter;
        const auto tl = at (r.x, r.y);
        const auto br = at (r.x + r.width, r.y + r.height);
        const ImGuiID id = ImGui::GetID ("##picker-filter");
        // Escape while typing leaves the filter as typed and the panel up, as a second
        // Escape would not.
        if (GImGui->ActiveId == id && ImGui::IsKeyPressed (ImGuiKey_Escape, false))
            ImGui::ClearActiveID();
        if (GImGui->ActiveId != id && model->filter() != field.data())
        {
            std::fill (field.begin(), field.end(), '\0');
            std::memcpy (field.data(), model->filter().data(), std::min (model->filter().size(), field.size() - 1));
        }

        ctx.dl->AddRectFilled (tl, br, fieldFill, ctx.s (3.0f));
        ctx.dl->AddRect (ImVec2 (tl.x + 0.5f, tl.y + 0.5f), ImVec2 (br.x - 0.5f, br.y - 0.5f),
                         GImGui->ActiveId == id ? focusColour : fieldEdge, ctx.s (3.0f), 0, ctx.s (1.0f));
        ImFont* const face = ctx.fonts->textEntry != nullptr ? ctx.fonts->textEntry : ImGui::GetFont();
        ImGui::PushFont (face);
        ImGui::PushStyleVar (ImGuiStyleVar_FramePadding,
                             ImVec2 (ctx.s (6.0f), std::max (0.0f, (br.y - tl.y - ImGui::GetFontSize()) * 0.5f)));
        ImGui::PushStyleColor (ImGuiCol_FrameBg, ImVec4 (0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor (ImGuiCol_FrameBgHovered, ImVec4 (0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor (ImGuiCol_FrameBgActive, ImVec4 (0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor (ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4 (fieldText));
        ImGui::PushStyleColor (ImGuiCol_TextDisabled, ImGui::ColorConvertU32ToFloat4 (hintColour));
        ImGui::SetCursorScreenPos (tl);
        ImGui::PushItemWidth (br.x - tl.x);
        // The caret would blink only while frames keep coming; a still one lets the
        // window rest between keys.
        ImGui::GetIO().ConfigInputTextCursorBlink = false;
        if (model->takeFilterFocus())
            ImGui::SetKeyboardFocusHere();
        if (ImGui::InputTextWithHint ("##picker-filter", "Filter...", field.data(), field.size()))
            model->setFilter (field.data());
        ImGui::PopItemWidth();
        ImGui::PopStyleColor (5);
        ImGui::PopStyleVar();
        ImGui::PopFont();
    }

    void drawList (const dw::Context& ctx, ImFont* face, bool light)
    {
        const auto& palette = consolePalette (light);
        const auto& theme = *ctx.theme;
        const ImU32 listFill = light ? theme.fieldFill : rgba (kListFill);
        const ImU32 headerFill = light ? dw::lerpColour (theme.panelFill, palette.moduleInk, 0.08f) : rgba (kHeaderFill);
        const ImU32 headerText = light ? theme.textDim : rgba (kHeaderText);
        const ImU32 rowHover = light ? IM_COL32 (0xb4, 0xc9, 0xdd, 0xff) : rgba (kRowHover);
        const ImU32 rowText = light ? theme.textValue : rgba (kRowText);
        const ImU32 emptyText = light ? theme.textDim : rgba (kEmptyText);

        const auto& laid = model->laidOut();
        const auto& list = laid.list;
        const auto tl = at (list.x, list.y);
        const auto br = at (list.x + list.width, list.y + list.height);
        auto& dl = *ctx.dl;
        dl.AddRectFilled (tl, br, listFill);
        takePointer();

        const auto& shown = model->shown();
        const int rowWidth = list.width - laid.scrollbar.width;
        dl.PushClipRect (tl, br, true);
        for (const auto& placed : model->drawn())
        {
            const auto& entry = shown[placed.index];
            const pp::Rect row { list.x, list.y + placed.y, rowWidth, placed.height };
            if (entry.header)
            {
                dl.AddRectFilled (at (row.x + 4, row.y + 2), at (row.x + row.width - 4, row.y + row.height - 2),
                                  headerFill);
                text (ctx, face, entry.text, { row.x + 12, row.y, row.width - 24, row.height }, kHeaderSize, headerText);
                continue;
            }
            if (hovered == placed.index)
                dl.AddRectFilled (at (row.x, row.y), at (row.x + row.width, row.y + row.height), rowHover);
            text (ctx, face, entry.text, { row.x + 22, row.y, row.width - 44, row.height }, kRowSize, rowText);
        }
        if (shown.empty())
            text (ctx, face, kNoMatch, { list.x + 12, list.y + 12, list.width - 24, list.height - 24 },
                  kEmptySize, emptyText, true);
        dl.PopClipRect();
        drawScrollbar (ctx, light);
        if (light)
            dl.AddRect (ImVec2 (tl.x + 0.5f, tl.y + 0.5f), ImVec2 (br.x - 0.5f, br.y - 0.5f),
                        theme.panelBorder, 0.0f, 0, ctx.s (1.0f));
    }

    void drawScrollbar (const dw::Context& ctx, bool light) const
    {
        const auto& bar = model->laidOut().scrollbar;
        const int most = model->maxScroll();
        if (most <= 0)
            return;
        const auto& palette = consolePalette (light);
        const auto& theme = *ctx.theme;
        const ImU32 trackColour = light ? dw::lerpColour (theme.panelFill, palette.moduleInk, 0.05f) : rgba (kTrack);
        const ImU32 thumbColour = light ? theme.pillDivider : rgba (kThumb);
        const int view = bar.height;
        const int content = view + most;
        const int thumb = std::max (20, view * view / content);
        const int thumbY = (view - thumb) * model->scroll() / most;
        auto& dl = *ctx.dl;
        dl.AddRectFilled (at (bar.x, bar.y), at (bar.x + bar.width, bar.y + view), trackColour);
        dl.AddRectFilled (at (bar.x + 1, bar.y + thumbY), at (bar.x + bar.width - 1, bar.y + thumbY + thumb), thumbColour);
    }

    void takePointer()
    {
        const auto& laid = model->laidOut();
        const auto& io = ImGui::GetIO();
        const ImVec2 mouse = io.MousePos;
        hovered.reset();
        bool overList = false;
        if (ImGui::IsMousePosValid (&mouse))
        {
            const float x = (mouse.x - drawnOrigin.x) / drawnScale;
            const float y = (mouse.y - drawnOrigin.y) / drawnScale;
            overList = laid.list.contains (x, y);
            if (overList && x < static_cast<float> (laid.scrollbar.x))
                if (const auto entry = model->entryAt (static_cast<int> (std::floor (y)) - laid.list.y);
                    entry.has_value() && ! model->shown()[*entry].header)
                    hovered = entry;
        }
        if (overList && (io.MouseWheel < 0.0f || io.MouseWheel > 0.0f))
            wheel (-io.MouseWheel * static_cast<float> (pp::kWheelUnitPixels));

        if (ImGui::IsMouseClicked (ImGuiMouseButton_Left))
            pressedOn = hovered;
        if (! ImGui::IsMouseReleased (ImGuiMouseButton_Left))
            return;
        const auto downOn = std::exchange (pressedOn, std::nullopt);
        if (downOn.has_value() && downOn == hovered && host.picked)
            host.picked (model->shown()[*downOn].row);
    }

    // Whole pixels, the fraction a trackpad's small steps leave carried to the next.
    void wheel (float pixels)
    {
        if ((wheelPending > 0.0f && pixels < 0.0f) || (wheelPending < 0.0f && pixels > 0.0f))
            wheelPending = 0.0f;
        wheelPending += pixels;
        const float whole = std::trunc (wheelPending);
        wheelPending -= whole;
        model->scrollBy (static_cast<int> (whole));
    }

    std::shared_ptr<pp::Model> model;
    PluginPickerViewHost host;
    std::vector<char> field;
    ImVec2 drawnOrigin { 0.0f, 0.0f };
    float drawnScale = 0.0f;
    std::optional<std::size_t> hovered, pressedOn;
    float wheelPending = 0.0f;
    bool keyboardActive = false, keyboardWasActive = false, ringShown = false;
    bool dismissRequested = false;
};

a11y::Bounds boundsOf (const pp::Rect& r)
{
    return { static_cast<double> (r.x), static_cast<double> (r.y), static_cast<double> (r.width),
             static_cast<double> (r.height) };
}

constexpr const char* kFilterNode = "picker.filter";
constexpr const char* kGroupNode = "picker.group";
constexpr const char* kListNode = "picker.list";
constexpr const char* kRowPrefix = "picker.row.";
} // namespace

std::unique_ptr<DuskPanelView> makePluginPickerView (std::shared_ptr<pp::Model> model, PluginPickerViewHost host)
{
    return std::make_unique<PluginPickerViewImpl> (std::move (model), std::move (host));
}

std::vector<a11y::Node> pluginPickerNodes (const pp::Model& model)
{
    const auto& laid = model.laidOut();
    std::vector<a11y::Node> nodes;
    const auto add = [&nodes] (std::string id, a11y::Role role, std::string label, const pp::Rect& r)
    {
        a11y::Node node;
        node.id = std::move (id);
        node.role = role;
        node.label = std::move (label);
        node.bounds = boundsOf (r);
        nodes.push_back (std::move (node));
        return &nodes.back();
    };

    add ("picker.title", a11y::Role::text, model.title(), laid.title);
    auto* filter = add (kFilterNode, a11y::Role::text, "Filter", laid.filter);
    filter->valueText = model.filter();
    filter->actions = a11y::Action::setValueText | a11y::Action::focus;
    auto* group = add (kGroupNode, a11y::Role::button, model.groupingText(), laid.group);
    group->help = kGroupHelp;
    group->actions = static_cast<unsigned> (a11y::Action::press);

    add (kListNode, a11y::Role::group, model.title(), laid.list)->clipsChildren = true;
    const int rowWidth = laid.list.width - laid.scrollbar.width;
    for (const auto& placed : model.drawn())
    {
        const auto& entry = model.shown()[placed.index];
        const pp::Rect area { laid.list.x, laid.list.y + placed.y, rowWidth, placed.height };
        const auto id = entry.header ? "picker.heading." + std::to_string (placed.index)
                                     : kRowPrefix + std::to_string (entry.row);
        auto* node = add (id, entry.header ? a11y::Role::text : a11y::Role::button, entry.text, area);
        node->parent = kListNode;
        if (! entry.header)
            node->actions = static_cast<unsigned> (a11y::Action::press);
    }
    if (model.shown().empty())
        add ("picker.empty", a11y::Role::text, kNoMatch,
             { laid.list.x + 12, laid.list.y + 12, laid.list.width - 24, laid.list.height - 24 })->parent = kListNode;

    for (const auto& button : laid.actions)
        add ("picker." + pp::actionName (button.action), a11y::Role::button, pp::actionLabel (button.action),
             button.area)->actions = static_cast<unsigned> (a11y::Action::press);
    return nodes;
}

void attachPluginPickerAccessibility (a11y::AccessibilityBridge& bridge, std::shared_ptr<pp::Model> model,
                                      PluginPickerViewHost host)
{
    std::weak_ptr<pp::Model> weak = model;
    bridge.setRefresh ([weak, &bridge]
    {
        if (auto shown = weak.lock())
            bridge.setTree (pluginPickerNodes (*shown), 1);
    });
    bridge.setActionHandler ([weak, host] (const std::string& id, std::uint64_t, a11y::Action action, double,
                                           const std::string& text)
    {
        auto shown = weak.lock();
        if (shown == nullptr)
            return a11y::ActionResult::unknownNode;
        if (id == kFilterNode)
        {
            if (action == a11y::Action::focus)
            {
                shown->focusFilter();
                return a11y::ActionResult::done;
            }
            if (action != a11y::Action::setValueText)
                return a11y::ActionResult::unsupported;
            shown->setFilter (text);
            return a11y::ActionResult::done;
        }
        if (action != a11y::Action::press)
            return a11y::ActionResult::unsupported;
        if (id == kGroupNode)
        {
            shown->toggleGrouping();
            return a11y::ActionResult::done;
        }
        if (id.rfind (kRowPrefix, 0) == 0)
        {
            std::size_t row = 0;
            const auto* first = id.data() + std::strlen (kRowPrefix);
            const auto* last = id.data() + id.size();
            const auto parsed = std::from_chars (first, last, row);
            if (parsed.ec != std::errc {} || parsed.ptr != last || row >= shown->rows().size())
                return a11y::ActionResult::unknownNode;
            if (host.picked)
                host.picked (row);
            return a11y::ActionResult::done;
        }
        for (const auto& button : shown->laidOut().actions)
            if (id == "picker." + pp::actionName (button.action))
            {
                if (host.pressed)
                    host.pressed (button.action);
                return a11y::ActionResult::done;
            }
        return a11y::ActionResult::unknownNode;
    });
}
} // namespace duskstudio::imgui
