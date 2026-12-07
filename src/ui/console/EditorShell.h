#pragma once

#include "ConsoleEditors.h"
#include "ShellServices.h"
#include "../imgui/ShellShortcut.h"
#include "../../foundation/MenuModel.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace duskstudio
{
namespace imgui { class DuskPanelView; }

namespace console
{
// What the module editors and the dialogs over the console need from the shell window
// around them.
struct EditorShell
{
    // The native window an editor embeds in; zero while the shell has none.
    std::function<std::uintptr_t()> nativeParent;
    // Runs before an editor opens over the window, as before a modal.
    std::function<void()> beforeModal;
    // Dims the window around the editor about to open; a press on the dim closes it.
    // Taking the dim away is for the editor it was put up for only: one editor's close
    // can still be finishing after the next one opened.
    std::function<void (EditorRef editor, float alpha)> cover;
    std::function<void (EditorRef editor)> uncover;
    // Where an editor of this design size sits: centred, and scaled down rather than
    // cropped when the window cannot hold it. The dim leaves that area to the editor.
    std::function<ChildGeometry (int designWidth, int designHeight)> place;
    // Where a panel with a plate of this size sits: centred at the shell's scale.
    std::function<ChildGeometry (int plateWidth, int plateHeight)> placePanel;
    // Where the console itself sits, in the same units.
    std::function<ChildGeometry()> consoleGeometry;
    // Drops a list from a box, given in design pixels from the console's top-left:
    // below the box, or above it where it does not fit. `picked` hears the id picked,
    // or 0 when the list closed with nothing picked. The dialog stays up and undimmed
    // behind it.
    std::function<void (dusk::MenuModel menu, int x, int boxTop, int boxBottom,
                        std::function<void (int)> picked)> dropList;
    // As dropList, from an editor that is not a dialog, which stays up under the list.
    std::function<void (EditorRef editor, dusk::MenuModel menu, int x, int boxTop, int boxBottom,
                        std::function<void (int)> picked)> dropListOver;
    // Closes the list dropList left open.
    std::function<void()> closeList;
    // A shell shortcut a panel's view did not claim.
    std::function<void (imgui::ShellShortcut shortcut)> shortcut;
    // The SFZ Manager's contents for a track; null when the build has no multisample support.
    std::function<std::unique_ptr<imgui::DuskPanelView> (int track)> sfzLibraryView;
    // Hands the keyboard back to the shell after a gesture in an editor.
    std::function<void()> returnFocus;
    std::function<void (const std::string& title, const std::string& message)> alert;
};
} // namespace console
} // namespace duskstudio
