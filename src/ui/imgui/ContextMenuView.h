#pragma once

#include "DuskPanelWindow.h"
#include "../../foundation/MenuModel.h"

#include <functional>
#include <memory>
#include <vector>

namespace duskstudio::imgui
{
// One level of an open context menu: the menu itself, or a submenu beside it.
//
// The view lights the row under the pointer and the one Up and Down moved to, and
// reports a row chosen by a press, by Return, or (for a submenu row) by Right. Escape,
// and Left on a submenu, ask the window to dismiss the level. It keeps those keys
// (keepsKey), so the host replays them when the shell receives them instead.
struct ContextMenuLevel
{
    std::vector<dusk::MenuItem> items;
    bool submenu = false;

    // A submenu opened from the keyboard starts with its first row lit.
    bool highlightFirst = false;
    std::shared_ptr<dusk::MenuModel::Presentation> presentation;

    // Called from inside the panel's frame, so the host defers whatever opens or
    // closes a window. The row indexes `items`.
    std::function<void (int row, bool byKeyboard)> chosen;

    // The row whose submenu the host has open beside this level, which stays lit;
    // -1 for none. Shared so the host can clear it when the submenu closes.
    std::shared_ptr<int> openSubmenuRow;

    // How far the level has scrolled, in design pixels, when it is taller than its
    // window. Shared so the host opens a submenu beside the row where it is drawn.
    std::shared_ptr<float> scrolled;
};

std::unique_ptr<DuskPanelView> makeContextMenuView (ContextMenuLevel level);

// The view's size in design pixels, measured in the face it draws its text in.
ImVec2 contextMenuSize (const std::vector<dusk::MenuItem>& items);
} // namespace duskstudio::imgui
