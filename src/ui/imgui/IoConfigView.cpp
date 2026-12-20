#include "IoConfigView.h"
#include "DuskTheme.h"
#include "PanelText.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <utility>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;
namespace io = ioconfig;

constexpr unsigned int kFill = 0x202024ff;
constexpr unsigned int kTitle = 0xe0e0e6ff;
constexpr unsigned int kCaption = 0x909094ff;
constexpr unsigned int kBox = 0x202024ff;
constexpr unsigned int kBoxHover = 0x2a2a30ff;
constexpr unsigned int kBoxEdge = 0x404048ff;
constexpr unsigned int kBoxOpenEdge = 0x8090a0ff;
constexpr unsigned int kValue = 0xd0d0d0ff;
constexpr unsigned int kArrow = 0xa0a0a8ff;
constexpr unsigned int kFocus = 0x6a5aa0ff;
constexpr unsigned int kLampRim = 0x202024ff;
constexpr unsigned int kLampOff = 0x2a4a30ff;
constexpr unsigned int kLampOn = 0x7afb8aff;
constexpr float kTitleSize = 14.0f;
constexpr float kCaptionSize = 11.0f;
constexpr float kActivitySize = 10.0f;
constexpr float kValueSize = 13.0f;
constexpr const char* kActivityControl = "activity";
constexpr const char* kFocusControl = "focus";

ImU32 rgba (unsigned int hex)
{
    return IM_COL32 ((hex >> 24) & 0xff, (hex >> 16) & 0xff, (hex >> 8) & 0xff, hex & 0xff);
}

std::size_t slot (io::Field field)
{
    return static_cast<std::size_t> (field);
}

class IoConfigViewImpl final : public DuskPanelView
{
public:
    explicit IoConfigViewImpl (IoConfigContent shown) : content (std::move (shown)) {}

    ImVec2 preferredSize() const override
    {
        const auto wanted = io::layout (current().mode);
        return ImVec2 (static_cast<float> (wanted.width), static_cast<float> (wanted.height));
    }

    bool wantsPlate() const override { return false; }
    bool followsAppearance() const override { return true; }
    bool marksMissingGlyphs() const override { return true; }

    bool keepsKey (const KeyChord& chord) const override
    {
        static constexpr ImGuiKey kept[] { ImGuiKey_Tab, ImGuiKey_Enter, ImGuiKey_KeypadEnter,
                                           ImGuiKey_UpArrow, ImGuiKey_DownArrow };
        return ! chord.command() && ! chord.alt
            && std::find (std::begin (kept), std::end (kept), chord.key) != std::end (kept);
    }

    std::optional<std::uint64_t> liveStamp() override
    {
        const auto state = current();
        StampHash stamp;
        stamp.add (state.title).add (state.mode).add (state.activityLit).add (state.listOpen.has_value())
             .add (state.listOpen.value_or (io::Field::mode)).add (focused).add (ringShown).add (hovered);
        for (const auto& value : state.values)
            stamp.add (value);
        return stamp.value;
    }

    // A row by its control name, "activity" for the MIDI lamp, "focus" for the row the
    // focus ring is drawn on, or "at:<x>,<y>" for fractions of the body.
    bool controlPointForScenario (const std::string& control, ImVec2& point, float) const override
    {
        ImVec2 min, max;
        if (control.rfind ("at:", 0) == 0)
        {
            if (drawnScale <= 0.0f)
                return false;
            char* end = nullptr;
            const float x = std::strtof (control.c_str() + 3, &end);
            if (end == nullptr || *end != ',')
                return false;
            const float y = std::strtof (end + 1, nullptr);
            point = ImVec2 (drawnOrigin.x + static_cast<float> (laid.width) * x * drawnScale,
                            drawnOrigin.y + static_cast<float> (laid.height) * y * drawnScale);
            return true;
        }
        if (! controlRectForScenario (control, min, max))
            return false;
        point = ImVec2 ((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
        return true;
    }

    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override
    {
        if (drawnScale <= 0.0f)
            return false;
        const io::Rect* target = nullptr;
        if (control == kActivityControl)
            target = laid.activity.width > 0 ? &laid.activity : nullptr;
        if (control == kFocusControl && ringShown && focused >= 0 && focused < static_cast<int> (laid.rows.size()))
            target = &laid.rows[static_cast<std::size_t> (focused)].box;
        for (const auto& row : laid.rows)
            if (target == nullptr && io::controlName (row.field) == control)
                target = &row.box;
        if (target == nullptr)
            return false;
        min = at (drawnOrigin, drawnScale, target->x, target->y);
        max = at (drawnOrigin, drawnScale, target->x + target->width, target->y + target->height);
        return true;
    }

    void draw (dw::Context& ctx, ImVec2 origin, ImVec2 body) override
    {
        const auto state = current();
        laid = io::layout (state.mode);
        drawnOrigin = origin;
        drawnScale = ctx.scale;
        focused = std::clamp (focused, 0, static_cast<int> (laid.rows.size()) - 1);

        takePointer (origin, ctx.scale);
        takeKeys();
        paint (ctx, origin, body, state);
    }

private:
    IoConfigState current() const
    {
        return content.state ? content.state() : IoConfigState {};
    }

    static ImVec2 at (ImVec2 origin, float scale, int x, int y)
    {
        return ImVec2 (origin.x + static_cast<float> (x) * scale, origin.y + static_cast<float> (y) * scale);
    }

    void press (std::optional<io::Field> field, std::optional<std::chrono::steady_clock::time_point> downAt = std::nullopt)
    {
        if (content.pressed)
            content.pressed (field, downAt);
    }

    void takePointer (ImVec2 origin, float scale)
    {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        hovered = -1;
        if (ImGui::IsMousePosValid (&mouse))
        {
            const float x = (mouse.x - origin.x) / scale;
            const float y = (mouse.y - origin.y) / scale;
            for (std::size_t i = 0; i < laid.rows.size(); ++i)
                if (laid.rows[i].box.contains (x, y))
                    hovered = static_cast<int> (i);
        }
        // A list opens when the button comes up, so the menu never appears under a
        // held button, which the window would take for a press outside the menu.
        if (ImGui::IsMouseClicked (ImGuiMouseButton_Left))
        {
            pressedRow = hovered;
            pressedAt = std::chrono::steady_clock::now();
        }
        if (! ImGui::IsMouseReleased (ImGuiMouseButton_Left) || ! pressedAt.has_value())
            return;
        const auto downAt = std::exchange (pressedAt, std::nullopt);
        if (pressedRow < 0)
        {
            press (std::nullopt, downAt);
            return;
        }
        if (hovered != pressedRow)
            return;
        focused = hovered;
        press (laid.rows[static_cast<std::size_t> (hovered)].field, downAt);
    }

    void takeKeys()
    {
        if (laid.rows.empty())
            return;
        const int count = static_cast<int> (laid.rows.size());
        if (ImGui::IsKeyPressed (ImGuiKey_Tab))
        {
            focused = ((focused + (ImGui::GetIO().KeyShift ? -1 : 1)) % count + count) % count;
            ringShown = true;
        }
        if (ImGui::IsKeyPressed (ImGuiKey_Enter, false) || ImGui::IsKeyPressed (ImGuiKey_KeypadEnter, false)
            || ImGui::IsKeyPressed (ImGuiKey_DownArrow, false) || ImGui::IsKeyPressed (ImGuiKey_UpArrow, false))
        {
            ringShown = true;
            press (laid.rows[static_cast<std::size_t> (focused)].field);
        }
    }

    void paint (const dw::Context& ctx, ImVec2 origin, ImVec2 body, const IoConfigState& state) const
    {
        auto& dl = *ctx.dl;
        const float scale = ctx.scale;
        const bool light = isLightTheme (*ctx.theme);
        const auto& palette = consolePalette (light);
        const auto& theme = *ctx.theme;

        const ImU32 fillColour = light ? theme.panelFill : rgba (kFill);
        const ImU32 titleColour = light ? theme.textBright : rgba (kTitle);
        const ImU32 captionColour = light ? theme.textDim : rgba (kCaption);
        const ImU32 boxColour = light ? theme.fieldFill : rgba (kBox);
        const ImU32 boxHoverColour = light ? dw::lerpColour (theme.fieldFill, palette.moduleInk, 0.08f) : rgba (kBoxHover);
        const ImU32 boxEdgeColour = light ? theme.pillBorder : rgba (kBoxEdge);
        const ImU32 boxOpenEdgeColour = light ? IM_COL32 (0x2f, 0x52, 0x76, 0xff) : rgba (kBoxOpenEdge);
        const ImU32 valueColour = light ? theme.textValue : rgba (kValue);
        const ImU32 arrowColour = light ? theme.textDim : rgba (kArrow);
        const ImU32 focusColour = light ? palette.focusRing : rgba (kFocus);
        const ImU32 lampRimColour = light ? theme.pillBorder : rgba (kLampRim);
        const ImU32 lampOffColour = light ? theme.ledOff : rgba (kLampOff);
        const ImU32 lampOnColour = light ? IM_COL32 (0x24, 0x9e, 0x3b, 0xff) : rgba (kLampOn);

        const ImVec2 end (origin.x + body.x, origin.y + body.y);
        dl.AddRectFilled (origin, end, fillColour);
        if (light)
            dl.AddRect (ImVec2 (origin.x + 0.5f, origin.y + 0.5f), ImVec2 (end.x - 0.5f, end.y - 0.5f),
                        theme.panelBorder, 0.0f, 0, ctx.s (1.0f));
        ImFont* const face = nameFace (*ctx.fonts);

        const auto text = [&] (const std::string& shown, const io::Rect& r, float size, ImU32 colour,
                               bool alignRight, float pad)
        {
            const float px = ctx.s (size);
            const float room = std::max (0.0f, static_cast<float> (r.width) * scale - ctx.s (pad) * 2.0f);
            const auto cut = panelText (shown, face, px, room, "...");
            const float width = face != nullptr ? face->CalcTextSizeA (px, FLT_MAX, 0.0f, cut.c_str()).x : 0.0f;
            const auto tl = at (origin, scale, r.x, r.y);
            const float x = alignRight ? tl.x + static_cast<float> (r.width) * scale - ctx.s (pad) - width
                                       : tl.x + ctx.s (pad);
            const float y = tl.y + (static_cast<float> (r.height) * scale - px) * 0.5f;
            dl.AddText (face, px, ImVec2 (std::round (x), std::round (y)), colour, cut.c_str());
        };

        text (state.title, laid.title, kTitleSize, titleColour, false, 0.0f);
        if (laid.activity.width > 0)
        {
            text ("activity", laid.activityCaption, kActivitySize, captionColour, true, 0.0f);
            const auto lampTl = at (origin, scale, laid.activity.x, laid.activity.y);
            const float radius = static_cast<float> (laid.activity.width) * scale * 0.5f - ctx.s (1.5f);
            const ImVec2 centre (lampTl.x + static_cast<float> (laid.activity.width) * scale * 0.5f,
                                 lampTl.y + static_cast<float> (laid.activity.height) * scale * 0.5f);
            dl.AddCircle (centre, radius, lampRimColour, 20, ctx.s (1.0f));
            dl.AddCircleFilled (centre, std::max (0.0f, radius - ctx.s (1.5f)),
                                state.activityLit ? lampOnColour : lampOffColour, 20);
        }

        for (std::size_t i = 0; i < laid.rows.size(); ++i)
        {
            const auto& row = laid.rows[i];
            text (io::caption (row.field, state.mode), row.caption, kCaptionSize, captionColour, true, 0.0f);

            const auto tl = at (origin, scale, row.box.x, row.box.y);
            const auto br = at (origin, scale, row.box.x + row.box.width, row.box.y + row.box.height);
            const bool open = state.listOpen == row.field;
            const int index = static_cast<int> (i);
            dl.AddRectFilled (tl, br, index == hovered ? boxHoverColour : boxColour, ctx.s (3.0f));
            if (ringShown && index == focused && ! open)
                dl.AddRect (tl, br, focusColour, ctx.s (3.0f), 0, ctx.s (2.0f));
            else
                dl.AddRect (ImVec2 (tl.x + 0.5f, tl.y + 0.5f), ImVec2 (br.x - 0.5f, br.y - 0.5f),
                            open ? boxOpenEdgeColour : boxEdgeColour, ctx.s (3.0f), 0, ctx.s (1.0f));

            const float arrowX = br.x - ctx.s (12.0f);
            const float arrowY = (tl.y + br.y) * 0.5f;
            dl.AddTriangleFilled (ImVec2 (arrowX - ctx.s (4.0f), arrowY - ctx.s (2.0f)),
                                  ImVec2 (arrowX + ctx.s (4.0f), arrowY - ctx.s (2.0f)),
                                  ImVec2 (arrowX, arrowY + ctx.s (3.0f)), arrowColour);

            io::Rect valueArea = row.box;
            valueArea.width = std::max (0, valueArea.width - 20);
            text (state.values[slot (row.field)], valueArea, kValueSize, valueColour, false, 6.0f);
        }
    }

    IoConfigContent content;
    io::Layout laid = io::layout (io::kMono);
    // The keys act on Mode from the start, as an alert's Return acts on its default
    // button, but the ring waits for the keyboard, as the alert's does.
    int focused = 0;
    bool ringShown = false;
    int hovered = -1;
    int pressedRow = -1;
    std::optional<std::chrono::steady_clock::time_point> pressedAt;
    ImVec2 drawnOrigin { 0.0f, 0.0f };
    float drawnScale = 0.0f;
};
} // namespace

std::unique_ptr<DuskPanelView> makeIoConfigView (IoConfigContent content)
{
    return std::make_unique<IoConfigViewImpl> (std::move (content));
}

std::string ioConfigNodeId (io::Field field)
{
    return "io." + io::controlName (field);
}

std::optional<io::Field> ioConfigFieldForNode (const std::string& id)
{
    for (const auto field : io::kAllFields)
        if (ioConfigNodeId (field) == id)
            return field;
    return std::nullopt;
}

std::vector<a11y::Node> ioConfigNodes (const IoConfigState& state)
{
    std::vector<a11y::Node> nodes;
    const auto laid = io::layout (state.mode);
    for (const auto& row : laid.rows)
    {
        a11y::Node node;
        node.id = ioConfigNodeId (row.field);
        node.role = a11y::Role::button;
        node.label = io::caption (row.field, state.mode);
        node.valueText = state.values[slot (row.field)];
        node.bounds = { static_cast<double> (row.box.x), static_cast<double> (row.box.y),
                        static_cast<double> (row.box.width), static_cast<double> (row.box.height) };
        node.actions = a11y::Action::press | a11y::Action::showMenu;
        nodes.push_back (std::move (node));
    }
    if (laid.activity.width > 0)
    {
        a11y::Node lamp;
        lamp.id = "io.activity";
        lamp.role = a11y::Role::text;
        lamp.label = "MIDI activity";
        lamp.valueText = state.activityLit ? "MIDI activity: receiving" : "MIDI activity: idle";
        lamp.bounds = { static_cast<double> (laid.activity.x), static_cast<double> (laid.activity.y),
                        static_cast<double> (laid.activity.width), static_cast<double> (laid.activity.height) };
        nodes.push_back (std::move (lamp));
    }
    return nodes;
}
} // namespace duskstudio::imgui
