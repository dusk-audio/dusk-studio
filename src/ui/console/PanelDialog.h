#pragma once

#include "EditorShell.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace duskstudio
{
namespace a11y { class AccessibilityBridge; }
namespace imgui { class DuskPanelView; class DuskPanelWindow; }

namespace console
{
// The list a dialog's box last dropped, and the race X11 runs around it: the window's
// watch for presses outside a menu closes the list before the press on its box reaches
// the dialog, which must not open it again. A press that went down this soon after the
// list closed with nothing picked counts as one made while it was open.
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
            closeList();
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

// Where a point given in design pixels from a plate's top-left lands in an area of the
// shell window, in the shell's own coordinates from the area's top-left. Both are placed
// in the window's physical pixels: the plate's at its scale, the area's at the shell's.
inline std::array<int, 2> plateToArea (const ChildGeometry& plate, const ChildGeometry& area, int x, int y)
{
    const auto at = [&plate, &area] (int placed, int origin, int design)
    {
        return static_cast<int> (std::lround ((placed + design * plate.scaleFactor - origin) / area.scaleFactor));
    };
    return { at (plate.x, area.x, x), at (plate.y, area.y, y) };
}

// A box in a dialog that a list drops from, in design pixels from the plate's top-left.
struct DropBox
{
    int x = 0;
    int top = 0;
    int bottom = 0;
};

// One dialog over the console in a native child of its own, under the shell's dim: the
// input settings, the hardware insert panel or the freeze panel. Its keys are a
// dialog's, so the shell's own shortcuts stop but for the transport and session keys.
// Message thread only.
class PanelDialog
{
public:
    struct Spec
    {
        EditorRef editor;
        std::string className, logTag, title;
        // Escape in the child, or the child closing by itself, after the frame it came in.
        std::function<void()> dismissed;
    };

    explicit PanelDialog (EditorShell shell);
    // The open window goes with it.
    ~PanelDialog();

    PanelDialog (const PanelDialog&) = delete;
    PanelDialog& operator= (const PanelDialog&) = delete;

    // A new window for the view, not yet open; one still up goes first. Its bridge to
    // assistive technology takes the dialog's handlers before open().
    void build (Spec spec, std::unique_ptr<imgui::DuskPanelView> view);
    // Null before build().
    a11y::AccessibilityBridge* accessibility();
    // Opens the built window under the shell's dim, as a modal opens: the shell's modal
    // hook runs first. False, with failure() saying why, when no child can open.
    bool open (float dimAlpha);
    std::string failure() const;
    // Takes the window down at once, and the shell's dim with it.
    void close();

    bool isOpen() const noexcept;
    // The dialog built last, open or not.
    std::optional<EditorRef> editor() const noexcept;
    // Null while not open.
    imgui::DuskPanelWindow* window() const noexcept;

    // Steps the open window aside while a modal covers the window, and back.
    void setShown (bool shown);

    // A list from a box of the open dialog, through the shell's menus. With no dialog
    // open it reports the list closed with nothing picked.
    void dropList (dusk::MenuModel menu, DropBox where, std::function<void (int)> picked);
    void closeList();

    // A key the shell received while the child did not hold the keyboard. True when it
    // is the dialog's: a field types, or the view keeps the key.
    bool offerKey (const std::string& description, std::uint32_t character);

    // A point given in design pixels from the plate's top-left, in the shell window's
    // own coordinates, x then y; empty while not open.
    std::vector<int> windowPointForScenario (int x, int y) const;

private:
    ChildGeometry placed() const;
    void uncover();
    // Runs after the current frame, unless this dialog has gone or been replaced by then.
    void later (std::function<void()> work);

    EditorShell shell;
    Spec spec;
    std::unique_ptr<imgui::DuskPanelWindow> panel;
    std::string openFailure;
    bool covered = false;
    unsigned generation = 0;
    std::shared_ptr<char> alive = std::make_shared<char>();
};
} // namespace console
} // namespace duskstudio
