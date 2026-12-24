#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../foundation/MenuModel.h"
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace duskstudio
{
// The app's context menus, drawn by the native menu view over an in-window modal
// rather than as an OS popup. Callers build a JUCE PopupMenu (items, separators,
// section headers, ticks, colours, submenus, per-item actions) and call
// showContextMenu in place of PopupMenu::showMenuAsync; the menu is read into a
// dusk::MenuModel when it opens, so the caller's menu may go out of scope at once.
//
// Behaviour:
//   - Anchored under `target` if it fits; flipped above if it would clip the
//     window's bottom edge, and pulled in from its right edge. `screenPos` (if not
//     {-1,-1}) overrides the anchor - used by right-clicks where the cursor's screen
//     position is the natural anchor.
//   - A pick runs the item's action, then `onResult` with the item's id, as
//     PopupMenu::showMenuAsync would. A submenu row opens its submenu beside it.
//   - Up and Down move through the rows; Return picks; Right opens a submenu and
//     Left closes it again. Escape closes a submenu, or the menu. The keys every
//     modal lets through (transport, Undo, Save...) still reach the window.
//   - A click outside closes the top level; closing the menu itself reports
//     `onResult (0)`.
void showContextMenu (const juce::PopupMenu& menu,
                       juce::Component& target,
                       std::function<void (int)> onResult = {},
                       juce::Point<int> screenPos = { -1, -1 });

enum class MenuOrigin { context, menuBar };

// Convenience overload - anchors at the screen position only, no
// target component. Used by call sites that already capture the cursor
// position (e.g. right-clicks routed through MouseEvent::getScreenPosition).
void showContextMenu (const juce::PopupMenu& menu,
                       juce::Component& hostParent,
                       juce::Point<int> screenPos,
                       std::function<void (int)> onResult,
                       MenuOrigin origin = MenuOrigin::context);

class NativeChildHost;

// A menu built as data, for a native child the window hosts (the console): opened at
// a point in `owner`'s own coordinates. The child stays up behind the menu.
// If the menu does not fit below the point, it opens above it. When given,
// `bottomAbove` keeps the list clear of the box it dropped from.
void showContextMenu (dusk::MenuModel menu, NativeChildHost& owner, int x, int y,
                      std::function<void (int)> onResult = {}, std::optional<int> bottomAbove = std::nullopt);

bool contextMenuOpen();

// Closes the open menu, as a click outside it does. False when none is open.
bool dismissContextMenu();

// Closes the menu `owner` opened with the native child host's showContextMenu, wherever
// it sits among the open modals, as a click outside it does, without handing the
// keyboard back: the owner calls it as it goes, or as the session under it is replaced.
// False when none of its menus is open.
bool dismissContextMenuFrom (const NativeChildHost& owner);

// The open menu's rows in order, the submenu's while one is open: separators as
// "-", headers by their text.
std::vector<std::string> contextMenuItemsForScenario();
// Whether the open menu has a row reading `text` that can be picked.
bool contextMenuItemEnabledForScenario (const std::string& text);
// The middle of that row, in the open menu's body.
bool contextMenuItemPointForScenario (const std::string& text, int& x, int& y);
// A click on that row, through the native view where it draws the menu.
bool clickContextMenuItemForScenario (const std::string& text);
// A click at fractions of the open menu's width and height, through the native view.
// False when no native view draws the top modal.
bool clickContextMenuAtForScenario (float xFraction, float yFraction);
// A key at the open menu's native view, as parseKeyDescription reads it. False when
// no native view draws the menu.
bool contextMenuKeyForScenario (const std::string& description);
bool contextMenuNativeForScenario();
// How many menus have opened since the start, submenus not counted.
int contextMenusOpenedForScenario();
} // namespace duskstudio
