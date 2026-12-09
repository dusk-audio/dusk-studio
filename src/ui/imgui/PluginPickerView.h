#pragma once

#include "DuskPanelWindow.h"
#include "../PluginPickerModel.h"
#include "../a11y/AccessibleTree.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace duskstudio::a11y { class AccessibilityBridge; }

namespace duskstudio::imgui
{
struct PluginPickerViewHost
{
    // A row picked, by its index in the model's rows, or an action's button pressed.
    // Called from inside the panel's frame, so whatever closes the panel waits for the
    // frame to end.
    std::function<void (std::size_t)> picked;
    std::function<void (pluginpicker::Action)> pressed;
};

// The picker's view: the title, the filter, the grouping button, the list of headings
// and rows, and the actions along the bottom. A row is picked when the button comes up
// on the row it went down on. Escape closes the panel, unless the filter is being typed
// in, when it only leaves the filter.
std::unique_ptr<DuskPanelView> makePluginPickerView (std::shared_ptr<pluginpicker::Model> model,
                                                    PluginPickerViewHost host);

// The panel for assistive technology: the filter as editable text, the grouping and
// action buttons, and the list with a button per row it shows.
std::vector<a11y::Node> pluginPickerNodes (const pluginpicker::Model& model);
void attachPluginPickerAccessibility (a11y::AccessibilityBridge& bridge,
                                      std::shared_ptr<pluginpicker::Model> model, PluginPickerViewHost host);
} // namespace duskstudio::imgui
