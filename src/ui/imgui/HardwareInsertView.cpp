#include "HardwareInsertView.h"
#include "DuskTheme.h"
#include "PanelControls.h"
#include "PanelText.h"
#include "../a11y/AccessibilityBridge.h"
#include "../../foundation/MessageThread.h"

#include <DearImGui/imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <iterator>
#include <utility>

namespace duskstudio::imgui
{
namespace
{
namespace dw = DuskWidgets;
namespace hw = hwinsert;
using Clock = std::chrono::steady_clock;

constexpr unsigned int kFill = 0x1a1a20ff;
constexpr unsigned int kTitle = 0xffffffff;
constexpr unsigned int kCaption = 0xc0c0c8ff;
constexpr unsigned int kBox = 0x202024ff;
constexpr unsigned int kBoxHover = 0x2a2a30ff;
constexpr unsigned int kBoxEdge = 0x404048ff;
constexpr unsigned int kBoxOpenEdge = 0x8090a0ff;
constexpr unsigned int kValue = 0xe0e0e4ff;
constexpr unsigned int kArrow = 0xa0a0a8ff;
constexpr unsigned int kStatusPlain = 0x909094ff;
constexpr unsigned int kStatusFailed = 0xe06060ff;
constexpr unsigned int kStatusDetected = 0x70d090ff;
constexpr unsigned int kFocus = 0x6a5aa0ff;
constexpr float kTitleSize = 17.0f;
constexpr float kCaptionSize = 12.0f;
constexpr float kValueSize = 12.0f;
constexpr float kStatusSize = 11.0f;

ImU32 rgba (unsigned int hex)
{
    return IM_COL32 ((hex >> 24) & 0xff, (hex >> 16) & 0xff, (hex >> 8) & 0xff, hex & 0xff);
}

class HardwareInsertViewImpl final : public DuskPanelView
{
public:
    HardwareInsertViewImpl (std::shared_ptr<hw::Controller> c, bool isModal, HardwareInsertViewHost h)
        : controller (std::move (c)), modal (isModal), host (std::move (h))
    {
    }

    ImVec2 preferredSize() const override
    {
        const auto wanted = hw::layout (controller->monoShown(), modal);
        return ImVec2 (static_cast<float> (wanted.width), static_cast<float> (wanted.height));
    }

    bool wantsPlate() const override { return false; }
    // Modal hardware insert follows Appearance; the inline aux-lane form stays dark with its lane.
    bool followsAppearance() const override { return modal; }
    bool marksMissingGlyphs() const override { return true; }
    bool capturesKeyboard() const override { return keyboardActive; }
    // Escape is Cancel here, so the view takes it rather than letting the window close.
    bool escapeDismisses() const override { return false; }
    bool takeDismissRequest() override { return std::exchange (dismissRequested, false); }
    // Space presses the control the focus ring is on rather than starting the transport.
    bool claimsShortcut (ShellShortcut shortcut) const override
    {
        return shortcut == ShellShortcut::playStop && reportedFocus.has_value();
    }

    bool keepsKey (const KeyChord& chord) const override
    {
        static constexpr ImGuiKey kept[] { ImGuiKey_Tab, ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Space,
                                           ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow,
                                           ImGuiKey_RightArrow };
        return ! chord.command() && ! chord.alt
            && std::find (std::begin (kept), std::end (kept), chord.key) != std::end (kept);
    }

    std::optional<std::uint64_t> liveStamp() override
    {
        controller->poll();
        const auto open = listOpen();
        StampHash stamp;
        stamp.add (controller->stamp()).add (hovered).add (keyboardActive).add (open.has_value())
             .add (static_cast<int> (open.value_or (hw::Control::done)));
        return stamp.value;
    }

    // A control by its name, "title", or "status" for the line beside Ping.
    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override
    {
        if (drawnScale <= 0.0f)
            return false;
        std::optional<hw::Rect> target;
        if (control == "title")
            target = laid.title;
        else if (control == "status")
            target = laid.status;
        else if (const auto named = hw::controlNamed (control))
            target = laid.area (*named);
        if (! target.has_value())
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
        laid = hw::layout (controller->monoShown(), modal);
        drawnOrigin = origin;
        drawnScale = ctx.scale;
        keyboardWasActive = keyboardActive;

        const bool light = isLightTheme (*ctx.theme);
        const auto& palette = consolePalette (light);
        const auto& theme = *ctx.theme;
        const ImU32 fillColour = light ? theme.panelFill : rgba (kFill);
        const ImU32 titleColour = light ? theme.textBright : rgba (kTitle);
        const ImU32 captionColour = light ? theme.textDim : rgba (kCaption);
        const ImU32 focusColour = light ? palette.focusRing : rgba (kFocus);
        const ImU32 statusPlainColour = light ? theme.textDim : rgba (kStatusPlain);
        const ImU32 statusFailedColour = light ? IM_COL32 (0xa8, 0x20, 0x20, 0xff) : rgba (kStatusFailed);
        const ImU32 statusDetectedColour = light ? palette.eqAccent : rgba (kStatusDetected);

        auto& dl = *ctx.dl;
        const ImVec2 end (origin.x + body.x, origin.y + body.y);
        dl.AddRectFilled (origin, end, fillColour);
        if (light && modal)
            dl.AddRect (ImVec2 (origin.x + 0.5f, origin.y + 0.5f), ImVec2 (end.x - 0.5f, end.y - 0.5f),
                        theme.panelBorder, 0.0f, 0, ctx.s (1.0f));

        auto fonts = *ctx.fonts;
        fonts.band = fonts.label = fonts.textEntry != nullptr ? fonts.textEntry : ImGui::GetFont();
        auto form = ctx;
        form.fonts = &fonts;
        ImFont* const face = nameFace (fonts);

        text (ctx, fonts.title != nullptr ? fonts.title : face, "I/O", laid.title, kTitleSize, titleColour, 0);
        for (const auto* row : { &laid.outputGain, &laid.output, &laid.input, &laid.inputGain, &laid.ping,
                                 &laid.latency, &laid.dryWet, &laid.format })
            text (ctx, face, row->caption, row->captionArea, kCaptionSize, captionColour, 1);

        const ScopedFormStyle style (form);
        ImGui::PushStyleColor (ImGuiCol_NavCursor, ImGui::ColorConvertU32ToFloat4 (focusColour));
        takePointer();
        slider (form, "##hw-output-volume", laid.outputGain.control, controller->outputGainDb(), hw::kGainMinDb,
                hw::kGainMaxDb, "%.1f dB", 0.0f, [this] (float v) { controller->setOutputGainDb (v); });
        box (ctx, face, hw::Control::output, controller->outputText());
        box (ctx, face, hw::Control::input, controller->inputText());
        slider (form, "##hw-input-volume", laid.inputGain.control, controller->inputGainDb(), hw::kGainMinDb,
                hw::kGainMaxDb, "%.1f dB", 0.0f, [this] (float v) { controller->setInputGainDb (v); });

        if (button (form, "##hw-ping", laid.ping.control, controller->pinging() ? "Pinging..." : "Ping"))
            controller->ping();
        formTooltip ("Send a chirp out the SEND, capture the RETURN, measure round-trip latency in samples. "
                     "Make sure the outboard is connected.");
        const auto& status = controller->status();
        text (ctx, face, status.text, laid.status, kStatusSize,
              status.tone == hw::Tone::failed ? statusFailedColour
                  : status.tone == hw::Tone::detected ? statusDetectedColour : statusPlainColour, -1);

        slider (form, "##hw-latency", laid.latency.control, static_cast<float> (controller->routing().latencySamples),
                0.0f, static_cast<float> (hw::kMaxLatencySamples), "%.0f sam", 0.0f,
                [this] (float v) { controller->setLatency (static_cast<int> (std::lround (v))); });
        slider (form, "##hw-dry-wet", laid.dryWet.control, controller->dryWetPercent(), 0.0f, 100.0f, "%.1f %%",
                std::nullopt, [this] (float v) { controller->setDryWetPercent (v); });

        static constexpr const char* kFormats[] { "Stereo", "Mid/Side", "Mono" };
        const int format = controller->format();
        for (std::size_t i = 0; i < laid.formats.size(); ++i)
        {
            const auto& r = laid.formats[i];
            const float height = ImGui::GetFrameHeight();
            ImGui::SetCursorScreenPos (ImVec2 (at (r.x, r.y).x,
                                               at (r.x, r.y).y + (static_cast<float> (r.height) * ctx.scale - height) * 0.5f));
            if (ImGui::RadioButton (kFormats[i], format == static_cast<int> (i)))
                controller->setFormat (static_cast<int> (i));
        }

        if (modal)
        {
            if (button (form, "##hw-cancel", laid.cancel, "Cancel"))
                cancel();
            if (button (form, "##hw-done", laid.done, "Done"))
                dismissRequested = true;
            if (! keyboardWasActive && ! listOpen().has_value() && ImGui::IsKeyPressed (ImGuiKey_Escape, false))
                cancel();
        }
        ImGui::PopStyleColor();

        keyboardActive = ImGui::IsAnyItemActive() || ImGui::GetIO().WantTextInput;
        reportFocus();
    }

private:
    ImVec2 at (int x, int y) const
    {
        return ImVec2 (drawnOrigin.x + static_cast<float> (x) * drawnScale,
                       drawnOrigin.y + static_cast<float> (y) * drawnScale);
    }

    // align: -1 left, 0 centre, 1 right.
    void text (const dw::Context& ctx, ImFont* font, const std::string& shown, const hw::Rect& r, float size,
               ImU32 colour, int align) const
    {
        if (shown.empty() || font == nullptr)
            return;
        const float px = ctx.s (size);
        const float room = static_cast<float> (r.width) * drawnScale;
        const auto cut = panelText (shown, font, px, room, "...");
        const float width = font->CalcTextSizeA (px, FLT_MAX, 0.0f, cut.c_str()).x;
        const auto tl = at (r.x, r.y);
        const float x = align < 0 ? tl.x : align > 0 ? tl.x + room - width : tl.x + (room - width) * 0.5f;
        const float y = tl.y + (static_cast<float> (r.height) * drawnScale - px) * 0.5f;
        ctx.dl->AddText (font, px, ImVec2 (std::round (x), std::round (y)), colour, cut.c_str());
    }

    template <typename Set>
    void slider (dw::Context& ctx, const char* id, const hw::Rect& r, float value, float minimum, float maximum,
                 const char* format, std::optional<float> reset, Set set)
    {
        const auto moved = formSlider (ctx, id, at (r.x, r.y), at (r.x + r.width, r.y + r.height),
                                       value, minimum, maximum, format);
        if (reset.has_value() && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked (ImGuiMouseButton_Left))
            set (*reset);
        else if (moved.changed)
            set (value);
    }

    void reportFocus()
    {
        static constexpr hw::Control kStops[] { hw::Control::outputGain, hw::Control::output, hw::Control::input,
                                                hw::Control::inputGain, hw::Control::ping, hw::Control::latency,
                                                hw::Control::dryWet, hw::Control::stereo, hw::Control::midSide,
                                                hw::Control::mono, hw::Control::cancel, hw::Control::done };
        std::optional<hw::Control> now;
        if (GImGui->NavCursorVisible && GImGui->NavId != 0)
            for (const auto control : kStops)
            {
                const auto label = control == hw::Control::stereo ? std::string ("Stereo")
                                 : control == hw::Control::midSide ? std::string ("Mid/Side")
                                 : control == hw::Control::mono ? std::string ("Mono")
                                 : "##hw-" + hw::controlName (control);
                if (ImGui::GetID (label.c_str()) == GImGui->NavId)
                    now = control;
            }
        if (now != reportedFocus)
        {
            reportedFocus = now;
            if (host.focusMoved)
                host.focusMoved (now);
        }
    }

    void cancel()
    {
        controller->revert();
        dismissRequested = true;
    }

    // The form button only answers the pointer, so a navigation stop laid under it
    // gives Tab a place to land and Return or Space a press.
    bool button (dw::Context& form, const char* id, const hw::Rect& r, const char* label)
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

    // A list opens when the button comes up, so the menu never appears under a held
    // button, which the window would take for a press outside the menu.
    void takePointer()
    {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        hovered = -1;
        if (ImGui::IsMousePosValid (&mouse))
            for (const auto control : { hw::Control::output, hw::Control::input })
                if (laid.area (control)->contains ((mouse.x - drawnOrigin.x) / drawnScale,
                                                   (mouse.y - drawnOrigin.y) / drawnScale))
                    hovered = static_cast<int> (control);
        if (ImGui::IsMouseClicked (ImGuiMouseButton_Left))
        {
            pressedOn = hovered;
            pressedAt = Clock::now();
        }
        if (! ImGui::IsMouseReleased (ImGuiMouseButton_Left) || ! pressedAt.has_value())
            return;
        const auto downAt = std::exchange (pressedAt, std::nullopt);
        if (pressedOn < 0)
            report (std::nullopt, downAt);
        else if (hovered == pressedOn)
            report (static_cast<hw::Control> (hovered), downAt);
    }

    void report (std::optional<hw::Control> control, std::optional<Clock::time_point> downAt)
    {
        if (host.pressed)
            host.pressed (control, downAt);
    }

    std::optional<hw::Control> listOpen() const
    {
        return host.listOpen ? host.listOpen() : std::nullopt;
    }

    // The box itself is an ImGui item so Tab reaches it and Return or Space opens its list.
    void box (const dw::Context& ctx, ImFont* face, hw::Control control, const std::string& value)
    {
        const auto r = *laid.area (control);
        const auto tl = at (r.x, r.y);
        const auto br = at (r.x + r.width, r.y + r.height);
        ImGui::SetCursorScreenPos (tl);
        const auto name = "##hw-" + hw::controlName (control);
        ImGui::InvisibleButton (name.c_str(), ImVec2 (br.x - tl.x, br.y - tl.y), ImGuiButtonFlags_EnableNav);
        if (ImGui::IsItemActivated() && ! ImGui::IsMouseDown (ImGuiMouseButton_Left))
            report (control, std::nullopt);
        const auto stop = ImGui::GetItemID();

        const bool light = isLightTheme (*ctx.theme);
        const auto& palette = consolePalette (light);
        const auto& theme = *ctx.theme;
        const ImU32 boxColour = light ? theme.fieldFill : rgba (kBox);
        const ImU32 boxHoverColour = light ? dw::lerpColour (theme.fieldFill, palette.moduleInk, 0.08f) : rgba (kBoxHover);
        const ImU32 boxEdgeColour = light ? theme.pillBorder : rgba (kBoxEdge);
        const ImU32 boxOpenEdgeColour = light ? IM_COL32 (0x2f, 0x52, 0x76, 0xff) : rgba (kBoxOpenEdge);
        const ImU32 arrowColour = light ? theme.textDim : rgba (kArrow);
        const ImU32 valueColour = light ? theme.textValue : rgba (kValue);

        const bool open = listOpen() == control;
        auto& dl = *ctx.dl;
        dl.AddRectFilled (tl, br, hovered == static_cast<int> (control) ? boxHoverColour : boxColour, ctx.s (3.0f));
        dl.AddRect (ImVec2 (tl.x + 0.5f, tl.y + 0.5f), ImVec2 (br.x - 0.5f, br.y - 0.5f),
                    open ? boxOpenEdgeColour : boxEdgeColour, ctx.s (3.0f), 0, ctx.s (1.0f));
        const float arrowX = br.x - ctx.s (12.0f);
        const float arrowY = (tl.y + br.y) * 0.5f;
        dl.AddTriangleFilled (ImVec2 (arrowX - ctx.s (4.0f), arrowY - ctx.s (2.0f)),
                              ImVec2 (arrowX + ctx.s (4.0f), arrowY - ctx.s (2.0f)),
                              ImVec2 (arrowX, arrowY + ctx.s (3.0f)), arrowColour);
        hw::Rect valueArea { r.x + 6, r.y, std::max (0, r.width - 26), r.height };
        text (ctx, face, value, valueArea, kValueSize, valueColour, -1);
        ImGui::RenderNavCursor (ImRect (tl, br), stop);
    }

    std::shared_ptr<hw::Controller> controller;
    bool modal = true;
    HardwareInsertViewHost host;
    hw::Layout laid = hw::layout (false, true);
    ImVec2 drawnOrigin { 0.0f, 0.0f };
    float drawnScale = 0.0f;
    int hovered = -1;
    int pressedOn = -1;
    std::optional<Clock::time_point> pressedAt;
    bool keyboardActive = false, keyboardWasActive = false;
    bool dismissRequested = false;
    std::optional<hw::Control> reportedFocus;
};

a11y::Bounds boundsOf (const hw::Rect& r)
{
    return { static_cast<double> (r.x), static_cast<double> (r.y), static_cast<double> (r.width),
             static_cast<double> (r.height) };
}

struct Level
{
    hw::Control control;
    double minimum, maximum, step;
};

constexpr Level kLevels[] { { hw::Control::outputGain, hw::kGainMinDb, hw::kGainMaxDb, 0.1 },
                            { hw::Control::inputGain, hw::kGainMinDb, hw::kGainMaxDb, 0.1 },
                            { hw::Control::latency, 0.0, hw::kMaxLatencySamples, 1.0 },
                            { hw::Control::dryWet, 0.0, 100.0, 0.1 } };

double levelOf (const hw::Controller& c, hw::Control control)
{
    if (control == hw::Control::outputGain) return c.outputGainDb();
    if (control == hw::Control::inputGain) return c.inputGainDb();
    if (control == hw::Control::latency) return c.routing().latencySamples;
    return c.dryWetPercent();
}

void setLevel (hw::Controller& c, hw::Control control, double value)
{
    if (control == hw::Control::outputGain) c.setOutputGainDb (static_cast<float> (value));
    else if (control == hw::Control::inputGain) c.setInputGainDb (static_cast<float> (value));
    else if (control == hw::Control::latency) c.setLatency (static_cast<int> (std::lround (value)));
    else c.setDryWetPercent (static_cast<float> (value));
}

std::string levelText (const hw::Controller& c, hw::Control control)
{
    if (control == hw::Control::outputGain) return hw::gainText (c.outputGainDb());
    if (control == hw::Control::inputGain) return hw::gainText (c.inputGainDb());
    if (control == hw::Control::latency) return hw::latencyText (c.routing().latencySamples);
    return hw::dryWetText (c.dryWetPercent());
}
} // namespace

HardwareInsertPanel::HardwareInsertPanel (std::shared_ptr<hw::Controller> c, bool isModal, Host shownHost)
    : shown (std::move (c)), modal (isModal), host (std::move (shownHost))
{
}

HardwareInsertPanel::~HardwareInsertPanel()
{
    shown->stopFollowing();
}

std::shared_ptr<HardwareInsertPanel> HardwareInsertPanel::create (std::shared_ptr<hw::Controller> controller,
                                                                  bool modal, Host host)
{
    return std::shared_ptr<HardwareInsertPanel> (new HardwareInsertPanel (std::move (controller), modal, std::move (host)));
}

std::unique_ptr<DuskPanelView> makeHardwareInsertView (std::shared_ptr<hw::Controller> controller, bool modal,
                                                      HardwareInsertViewHost host)
{
    return std::make_unique<HardwareInsertViewImpl> (std::move (controller), modal, std::move (host));
}

std::unique_ptr<DuskPanelView> HardwareInsertPanel::makeView()
{
    std::weak_ptr<HardwareInsertPanel> weak = weak_from_this();
    HardwareInsertViewHost viewHost;
    viewHost.pressed = [weak] (std::optional<hw::Control> control, std::optional<Clock::time_point> downAt)
    {
        dusk::callAsync ([weak, control, downAt]
        {
            if (auto owner = weak.lock())
                owner->press (control, downAt);
        });
    };
    viewHost.listOpen = [weak]
    {
        const auto owner = weak.lock();
        return owner != nullptr ? owner->listOpen() : std::nullopt;
    };
    viewHost.focusMoved = [weak] (std::optional<hw::Control> control)
    {
        if (auto owner = weak.lock())
            owner->focus = control;
    };
    return makeHardwareInsertView (shown, modal, std::move (viewHost));
}

hw::Layout HardwareInsertPanel::layout() const
{
    return hw::layout (shown->monoShown(), modal);
}

void HardwareInsertPanel::press (std::optional<hw::Control> control, std::optional<Clock::time_point> downAt)
{
    // The panel hears of a press a little after the window's watch for presses outside
    // the list has, so the list can have closed just before the press that closed it.
    static constexpr auto kSeenLate = std::chrono::milliseconds (250);
    auto wasOpen = open;
    if (wasOpen.has_value())
    {
        open.reset();
        if (host.closeList)
            host.closeList();
    }
    else if (downAt.has_value() && dismissed.has_value() && dismissedAt + kSeenLate >= *downAt)
        wasOpen = dismissed;
    dismissed.reset();
    if (control.has_value() && control != wasOpen
        && (*control == hw::Control::output || *control == hw::Control::input))
        openList (*control);
}

void HardwareInsertPanel::listClosed()
{
    if (! open.has_value())
        return;
    dismissed = std::exchange (open, std::nullopt);
    dismissedAt = Clock::now();
}

void HardwareInsertPanel::openList (hw::Control control)
{
    if (! host.dropList)
        return;
    const auto r = *layout().area (control);
    auto menu = control == hw::Control::output ? shown->outputMenu() : shown->inputMenu();
    open = control;
    host.dropList (std::move (menu), r.x, r.y, r.y + r.height,
                   [weak = weak_from_this(), control] (int id)
    {
        auto self = weak.lock();
        if (self == nullptr)
            return;
        if (id == 0)
        {
            self->listClosed();
            return;
        }
        self->open.reset();
        if (control == hw::Control::output)
            self->shown->pickOutput (id);
        else
            self->shown->pickInput (id);
    });
}

void HardwareInsertPanel::attachAccessibility (a11y::AccessibilityBridge& bridge)
{
    std::weak_ptr<HardwareInsertPanel> weak = weak_from_this();
    bridge.setRefresh ([weak, &bridge]
    {
        if (auto self = weak.lock())
            bridge.setTree (hardwareInsertNodes (*self->shown, self->modal), 1);
    });
    bridge.setActionHandler ([weak] (const std::string& id, std::uint64_t, a11y::Action action, double value,
                                     const std::string&)
    {
        auto self = weak.lock();
        std::optional<hw::Control> control;
        for (const auto candidate : { hw::Control::outputGain, hw::Control::output, hw::Control::input,
                                      hw::Control::inputGain, hw::Control::ping, hw::Control::latency,
                                      hw::Control::dryWet, hw::Control::stereo, hw::Control::midSide,
                                      hw::Control::mono, hw::Control::cancel, hw::Control::done })
            if (hardwareInsertNodeId (candidate) == id)
                control = candidate;
        if (self == nullptr || ! control.has_value())
            return a11y::ActionResult::unknownNode;
        auto& c = *self->shown;
        for (const auto& level : kLevels)
        {
            if (level.control != *control)
                continue;
            const double now = levelOf (c, *control);
            if (action == a11y::Action::setValue)
                setLevel (c, *control, value);
            else if (action == a11y::Action::increment || action == a11y::Action::decrement)
                setLevel (c, *control, now + (action == a11y::Action::increment ? level.step : -level.step));
            else
                return a11y::ActionResult::unsupported;
            return a11y::ActionResult::done;
        }
        if (action != a11y::Action::press && action != a11y::Action::showMenu)
            return a11y::ActionResult::unsupported;
        if (*control == hw::Control::output || *control == hw::Control::input)
            dusk::callAsync ([weak, control] { if (auto owner = weak.lock()) owner->press (control); });
        else if (*control == hw::Control::ping)
            c.ping();
        else if (*control == hw::Control::stereo)
            c.setFormat (hw::kStereo);
        else if (*control == hw::Control::midSide)
            c.setFormat (hw::kMidSide);
        else if (*control == hw::Control::mono)
            c.setFormat (hw::kMono);
        else
        {
            if (*control == hw::Control::cancel)
                c.revert();
            if (self->host.finished)
                dusk::callAsync (self->host.finished);
        }
        return a11y::ActionResult::done;
    });
}

std::string hardwareInsertNodeId (hw::Control control)
{
    return "hw." + hw::controlName (control);
}

std::vector<a11y::Node> hardwareInsertNodes (const hw::Controller& c, bool modal)
{
    const auto laid = hw::layout (c.monoShown(), modal);
    std::vector<a11y::Node> nodes;
    const auto add = [&] (hw::Control control, a11y::Role role, std::string label)
    {
        a11y::Node node;
        node.id = hardwareInsertNodeId (control);
        node.role = role;
        node.label = std::move (label);
        node.bounds = boundsOf (*laid.area (control));
        nodes.push_back (std::move (node));
        return &nodes.back();
    };
    const auto level = [&] (const Level& l, std::string label)
    {
        auto* node = add (l.control, a11y::Role::slider, std::move (label));
        node->value = levelOf (c, l.control);
        node->minimum = l.minimum;
        node->maximum = l.maximum;
        node->step = l.step;
        node->valueText = levelText (c, l.control);
        node->actions = a11y::Action::setValue | a11y::Action::increment | a11y::Action::decrement;
    };
    const auto list = [&] (hw::Control control, std::string label, std::string value)
    {
        auto* node = add (control, a11y::Role::button, std::move (label));
        node->valueText = std::move (value);
        node->actions = a11y::Action::press | a11y::Action::showMenu;
    };
    const auto button = [&] (hw::Control control, std::string label)
    {
        add (control, a11y::Role::button, std::move (label))->actions = static_cast<unsigned> (a11y::Action::press);
    };

    level (kLevels[0], "Output volume");
    list (hw::Control::output, "Output", c.outputText());
    list (hw::Control::input, "Input", c.inputText());
    level (kLevels[1], "Input volume");
    button (hw::Control::ping, c.pinging() ? "Pinging" : "Ping");
    if (! c.status().text.empty())
    {
        a11y::Node status;
        status.id = "hw.status";
        status.role = a11y::Role::text;
        status.label = "Latency detection";
        status.valueText = c.status().text;
        status.bounds = boundsOf (laid.status);
        nodes.push_back (std::move (status));
    }
    level (kLevels[2], "Latency offset");
    level (kLevels[3], "Dry/Wet");
    const hw::Control formats[] { hw::Control::stereo, hw::Control::midSide, hw::Control::mono };
    static constexpr const char* kFormatNames[] { "Stereo", "Mid/Side", "Mono" };
    for (std::size_t i = 0; i < laid.formats.size(); ++i)
    {
        auto* node = add (formats[i], a11y::Role::radio, kFormatNames[i]);
        node->checked = c.format() == static_cast<int> (i);
        node->actions = static_cast<unsigned> (a11y::Action::press);
    }
    if (modal)
    {
        button (hw::Control::cancel, "Cancel");
        button (hw::Control::done, "Done");
    }
    return nodes;
}
} // namespace duskstudio::imgui
