#pragma once

#include "DuskPanelWindow.h"
#include "../HardwareInsertModel.h"
#include "../a11y/AccessibleTree.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio::a11y { class AccessibilityBridge; }

namespace duskstudio::imgui
{
struct HardwareInsertViewHost
{
    // A press on a channel box, or one elsewhere in the panel (no control): a click when
    // the button comes up on the box it went down on, with when it went down; Return or
    // Space on a box with no time. Called from inside the panel's frame, so whatever it
    // opens or closes a window for waits for the frame to end.
    std::function<void (std::optional<hwinsert::Control>,
                        std::optional<std::chrono::steady_clock::time_point>)> pressed;
    // The box whose list is open, which draws open.
    std::function<std::optional<hwinsert::Control>()> listOpen;
    // The control the keyboard focus ring is drawn on, when it moves; none while the
    // ring is hidden.
    std::function<void (std::optional<hwinsert::Control>)> focusMoved;
};

// The panel's view: the levels, the send and return boxes, Ping and the line it
// answers on, the latency, the dry/wet and the format, and in a modal Cancel, which
// puts back what the panel changed, and Done. Escape in a modal is Cancel. A box's list
// is the host's to drop.
std::unique_ptr<DuskPanelView> makeHardwareInsertView (std::shared_ptr<hwinsert::Controller> controller,
                                                      bool modal, HardwareInsertViewHost host);

// A hardware insert's panel, wherever it is hosted: as a strip's dialog, or inline in an
// aux lane's slot. It owns the controller the view draws and the state of the channel
// list a box drops; the host supplies the list itself and the panel's native child.
class HardwareInsertPanel final : public std::enable_shared_from_this<HardwareInsertPanel>
{
public:
    struct Host
    {
        // Drops `menu` from a box in the panel, given in design pixels from the panel's
        // top-left, and reports the id picked, or 0 when it closed with nothing picked.
        std::function<void (dusk::MenuModel menu, int x, int boxTop, int boxBottom,
                            std::function<void (int)> picked)> dropList;
        // Closes a list dropList left open.
        std::function<void()> closeList;
        // Cancel or Done in a modal panel; the settings are already where the button left them.
        std::function<void()> finished;
    };

    static std::shared_ptr<HardwareInsertPanel> create (std::shared_ptr<hwinsert::Controller> controller,
                                                        bool modal, Host host);
    // Stops the controller following the devices. The view keeps the controller, and the
    // window that holds the view is deleted on a later turn of the message loop, which
    // at quit comes after the device manager has gone.
    ~HardwareInsertPanel();

    // The view the native child draws. It keeps the controller alive, and reaches the
    // panel only while the panel lives.
    std::unique_ptr<DuskPanelView> makeView();

    // Publishes the panel to assistive technology through the child's bridge.
    void attachAccessibility (a11y::AccessibilityBridge& bridge);

    hwinsert::Controller& controller() noexcept { return *shown; }
    hwinsert::Layout layout() const;
    std::optional<hwinsert::Control> listOpen() const noexcept { return open; }
    // The control the keyboard focus ring is on, if it shows.
    std::optional<hwinsert::Control> focused() const noexcept { return focus; }

    // A press the view reports: on a channel box, or elsewhere in the panel (none).
    // A box's list opens, or closes when it is the one open.
    void press (std::optional<hwinsert::Control> control,
                std::optional<std::chrono::steady_clock::time_point> downAt = std::nullopt);
    // The list closed without the panel asking: the user turned elsewhere.
    void listClosed();

private:
    HardwareInsertPanel (std::shared_ptr<hwinsert::Controller> controller, bool modal, Host host);
    void openList (hwinsert::Control control);

    std::shared_ptr<hwinsert::Controller> shown;
    bool modal = true;
    Host host;
    std::optional<hwinsert::Control> open;
    std::optional<hwinsert::Control> dismissed;
    std::optional<hwinsert::Control> focus;
    std::chrono::steady_clock::time_point dismissedAt;
};

// The panel for assistive technology: a slider per level, a button per channel box,
// radio buttons for the format, and the ping line.
std::vector<a11y::Node> hardwareInsertNodes (const hwinsert::Controller& controller, bool modal);
std::string hardwareInsertNodeId (hwinsert::Control control);
} // namespace duskstudio::imgui
