#pragma once

#include "AuxLaneModel.h"
#include "../a11y/AccessibleTree.h"
#include "../imgui/DuskPanelWindow.h"

#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::a11y { class AccessibilityBridge; }

namespace duskstudio::console
{
struct AuxReturnViewHost
{
    // Drops a menu from a control: `x` and the control's `top` and `bottom` are in
    // design pixels from the strip's top-left, and each item does its own work.
    // Called from inside a frame, so the host shows it after the frame ends. `closed`,
    // when given, runs once the list has gone, with the picked row's id or 0.
    std::function<void (dusk::MenuModel menu, int x, int top, int bottom, std::function<void (int)> closed)> showMenu;
    // Closes the list the strip dropped, as a press outside it does.
    std::function<void()> closeMenu;
};

// The AUX stage's return strip, drawn natively in the lane's left column: the
// lane's name, which a double-click renames, M, the automation mode and the output
// routing, each with its menu, the return fader with its readout, and the output
// meter. Right-click the fader or M for MIDI learn. READ locks the fader and M.
// Tab moves the keyboard between the controls, ringed as it does; Return or Space
// presses the one ringed, and on the fader Up and Down move it by half a decibel, a
// tenth with Shift, while Space still plays.
class AuxReturnView final : public imgui::DuskPanelView
{
public:
    // The controls by name: what controlRectForScenario and the focus ring take.
    enum class Control
    {
        name,
        mute,
        automation,
        output,
        fader,
        faderValue,
        meter
    };

    AuxReturnView (std::shared_ptr<auxlane::ReturnController> controller, AuxReturnViewHost host);

    ImVec2 preferredSize() const override;
    void draw (DuskWidgets::Context& ctx, ImVec2 origin, ImVec2 size) override;
    bool wantsPlate() const override { return false; }
    bool marksMissingGlyphs() const override { return true; }
    bool drawsBoldCaptions() const override { return true; }
    bool escapeDismisses() const override { return false; }
    bool capturesKeyboard() const override { return renaming || typing; }
    bool claimsShortcut (imgui::ShellShortcut shortcut) const override;
    bool keepsKey (const imgui::KeyChord& chord) const override;
    void focusLost() override;
    void sessionReplaced() override;
    std::optional<std::uint64_t> liveStamp() override;

    // "name", "mute", "automation", "output", "fader", "fader.value" or "meter".
    bool controlRectForScenario (const std::string& control, ImVec2& min, ImVec2& max) const override;
    bool controlPointForScenario (const std::string& control, ImVec2& point, float position) const override;

    // The control the focus ring is on, if it shows.
    std::optional<Control> focused() const noexcept { return reportedFocus; }
    // The meter's fill the last frame drew, left and right, 0 to 1.
    std::array<float, 2> drawnMeterForScenario() const noexcept { return drawnMeter; }
    // The fader's foot and top in dB as the last frame drew it; empty before one.
    std::optional<std::array<float, 2>> drawnFaderRangeForScenario() const noexcept { return drawnFaderRange; }
    // The help the last frame drew over the strip, and where; null when none.
    const char* shownHelpForScenario() const noexcept { return hoveredHelp; }
    Rect shownHelpBoxForScenario() const noexcept { return hoveredHelp != nullptr ? shownHelpBox : Rect {}; }
    // Opens the name for typing, as a double-click on it does.
    void startRename();
    // The strip is going while the name or the readout is open for typing: what was
    // typed is kept, as a field that loses the keyboard keeps it.
    void commitEdits();

private:
    ImVec2 at (int x, int y) const noexcept;
    ImVec2 topLeft (const Rect& r) const noexcept { return at (r.x, r.y); }
    ImVec2 bottomRight (const Rect& r) const noexcept { return at (r.right(), r.bottom()); }
    void drawName (DuskWidgets::Context& ctx);
    void drawSwitches (DuskWidgets::Context& ctx);
    void drawFader (DuskWidgets::Context& ctx);
    void drawMeter (DuskWidgets::Context& ctx);
    void drawHelp (DuskWidgets::Context& ctx);
    // A Tab stop over a control: true when Return or Space pressed it.
    bool stop (Control control, const Rect& r);
    void ring (Control control, const Rect& r);
    void reportFocus();
    // The ring is on a control that Return or Space presses.
    bool pressesOnKey() const noexcept;
    void hover (const char* help, const Rect& r);
    // Drops the control's list, or closes it where the press is on the control whose
    // list is open, or whose list that press has just closed.
    void pressList (Control control);
    void showMenuAtPointer (dusk::MenuModel menu);

    std::shared_ptr<auxlane::ReturnController> controller;
    AuxReturnViewHost host;
    auxlane::ReturnLayout laid;
    ImVec2 drawnOrigin { 0.0f, 0.0f };
    float drawnScale = 0.0f;

    bool renaming = false, renameFocus = false;
    std::array<char, 64> nameBuffer {};
    DuskWidgets::EntryState entry;
    bool typing = false;
    bool faderHeld = false;
    float valueTextDb = 1.0e9f;
    std::string valueText;
    std::array<float, 2> drawnMeter {};
    std::optional<std::array<float, 2>> drawnFaderRange;

    std::optional<Control> reportedFocus;
    struct Lists
    {
        std::optional<Control> open, dismissed;
        std::chrono::steady_clock::time_point dismissedAt;
    };
    std::shared_ptr<Lists> lists = std::make_shared<Lists>();
    std::optional<std::chrono::steady_clock::time_point> pressedAt;
    const char* hoveredHelp = nullptr;
    Rect hoveredRect, shownHelpBox;
    // The pointer rests on a control whose help has not shown yet.
    bool awaitingHelp = false;
};

std::string auxReturnNodeId (int lane, AuxReturnView::Control control);
// The strip for assistive technology: the name, which spoken text renames, M, the
// automation mode and output routing with their menus, the fader as a slider whose
// value set from outside is one gesture, and the meter.
std::vector<a11y::Node> auxReturnNodes (const auxlane::ReturnController& controller);
// A request from assistive technology, as the bridge hands it over: a value set from
// outside is one fader gesture, and READ refuses the fader and M.
a11y::ActionResult performAuxReturnAction (auxlane::ReturnController& controller, const AuxReturnViewHost& host,
                                           const std::string& id, a11y::Action action, double value,
                                           const std::string& text);
// Publishes the strip through the child's bridge. Its menus drop from their control
// through `host`.
void attachAuxReturnAccessibility (a11y::AccessibilityBridge& bridge,
                                   std::shared_ptr<auxlane::ReturnController> controller,
                                   AuxReturnViewHost host);
} // namespace duskstudio::console
