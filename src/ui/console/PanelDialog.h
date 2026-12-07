#pragma once

#include "EditorShell.h"

#include <array>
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
