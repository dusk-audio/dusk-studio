#pragma once

#include "DuskPanelWindow.h"
#include "../FreezeModel.h"
#include "../a11y/AccessibleTree.h"

#include <functional>
#include <memory>
#include <vector>

namespace duskstudio::a11y { class AccessibilityBridge; }

namespace duskstudio::imgui
{
// A track freeze's progress panel: the title, the status line, the bar, and one button
// that reads Cancel while the render runs and Close once it has stopped. Tab puts the
// keyboard on the button, and Return, keypad Enter or Space presses it there; Escape
// presses it from anywhere in the panel. `pressed` hears every press, from inside the
// panel's frame; the host asks the controller whether the panel closes. The view draws
// nothing once the controller has gone.
std::unique_ptr<DuskPanelView> makeFreezeView (std::weak_ptr<const freeze::Controller> controller,
                                               std::function<void()> pressed);

// Publishes the panel to assistive technology through the child's bridge; a press on
// the button goes to `pressed`.
void attachFreezeAccessibility (a11y::AccessibilityBridge& bridge, std::weak_ptr<const freeze::Controller> controller,
                                std::function<void()> pressed);

// The title and status as text, the bar as a meter, and the button.
std::vector<a11y::Node> freezeNodes (const freeze::Controller& controller);
} // namespace duskstudio::imgui
