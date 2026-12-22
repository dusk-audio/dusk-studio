#pragma once

#include "ConsoleEditors.h"
#include "ShellServices.h"
#include "../imgui/ShellShortcut.h"
#include "../../foundation/MenuModel.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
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
    // Closes the list dropList or dropListOver left open, under an alert raised over it too.
    std::function<void()> closeList;
    // A shell shortcut a panel's view did not claim.
    std::function<void (imgui::ShellShortcut shortcut)> shortcut;
    // The SFZ Manager's contents for a track; null when the build has no multisample support.
    std::function<std::unique_ptr<imgui::DuskPanelView> (int track)> sfzLibraryView;
    // Hands the keyboard back to the shell after a press on a panel with no use for it.
    std::function<void()> returnFocus;
    std::function<void (const std::string& title, const std::string& message)> alert;
};

// The list a dialog's box or an editor's button last dropped, and the race X11 runs
// around it: the window's watch for presses outside a menu closes the list before the
// press on its box reaches the dialog or the editor, which must not open it again. A
// press that went down this soon after the list closed with nothing picked counts as
// one made while it was open. The time is when the button went down, however long it
// was held: an editor's button reports the click on its release.
template <typename Box>
class DropListLatch
{
public:
    using Clock = std::chrono::steady_clock;
    static constexpr auto kSeenLate = std::chrono::milliseconds (250);

    std::optional<Box> open() const noexcept { return shown; }

    // A press on a box, or elsewhere in the dialog (none): a click with when its button
    // went down, a key or an assistive technology press without. Closes the open list
    // through closeList, and returns the box whose list opens now.
    template <typename CloseList>
    std::optional<Box> press (std::optional<Box> box, std::optional<Clock::time_point> downAt, CloseList&& closeList)
    {
        auto wasOpen = shown;
        if (wasOpen.has_value())
        {
            closeList();
            // A list taken down without reporting it must not leave the box closing a
            // list that is no longer there on every press.
            shown.reset();
        }
        else if (downAt.has_value() && dismissed.has_value() && dismissedAt + kSeenLate >= *downAt)
            wasOpen = dismissed;
        dismissed.reset();
        if (box.has_value() && box != wasOpen)
            return box;
        return std::nullopt;
    }

    // The box's list is up.
    void opened (Box box)
    {
        shown = box;
        dismissed.reset();
    }

    // The box's list closed, with a pick or without one.
    void closed (Box box, bool picked, Clock::time_point at = Clock::now())
    {
        if (shown == box)
            shown.reset();
        if (! picked)
        {
            dismissed = box;
            dismissedAt = at;
        }
    }

    void reset()
    {
        shown.reset();
        dismissed.reset();
    }

private:
    std::optional<Box> shown, dismissed;
    Clock::time_point dismissedAt {};
};
} // namespace console
} // namespace duskstudio
