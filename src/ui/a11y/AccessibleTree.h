#pragma once

#include <cstdint>
#include <optional>
#include <string>

// What a native window offers assistive technology, in the terms of
// console::ConsoleSemantics (roles, the action mask and its results), so a
// producer of SemanticNodes copies them across field by field.
namespace duskstudio::a11y
{
enum class Role
{
    group,
    slider,
    button,
    toggle,
    radio,
    text,
    meter
};

enum class Action : unsigned
{
    press = 1u << 0,
    toggle = 1u << 1,
    setValue = 1u << 2,
    setValueText = 1u << 3,
    increment = 1u << 4,
    decrement = 1u << 5,
    showMenu = 1u << 6,
    focus = 1u << 7
};

constexpr unsigned operator| (Action a, Action b) noexcept { return (unsigned) a | (unsigned) b; }
constexpr unsigned operator| (unsigned a, Action b) noexcept { return a | (unsigned) b; }
constexpr bool offers (unsigned actions, Action a) noexcept { return (actions & (unsigned) a) != 0; }

enum class ActionResult
{
    done,
    unknownNode,
    staleGeneration,
    disabled,
    blocked,
    unsupported,
    badValue
};

// In the producer's coordinates, which the bridge's scale factor turns into
// the window's pixels.
struct Bounds
{
    double x = 0.0, y = 0.0, width = 0.0, height = 0.0;

    bool isEmpty() const noexcept { return width <= 0.0 || height <= 0.0; }
};

struct Node
{
    std::string id;     // stable for the life of the window: "track.3.fader"
    std::string parent; // empty for a child of the window
    Role role = Role::group;
    // Text reads its valueText, or its label when that is empty.
    std::string label, help, valueText;
    // A numeric value is offered when maximum > minimum.
    double value = 0.0, minimum = 0.0, maximum = 0.0, step = 0.0;
    bool enabled = true;
    std::optional<bool> checked;
    bool focused = false;
    Bounds bounds;      // empty while it is not showing
    // A scrolled list: a child outside the node's bounds is not showing.
    bool clipsChildren = false;
    unsigned actions = 0;
};

// The native child a bridge publishes for, as DGL's Window names it: an X11
// Window, a wl_surface, an HWND or an NSView.
struct NativeWindow
{
    enum class System
    {
        x11,
        wayland,
        win32,
        cocoa
    };

    std::uintptr_t handle = 0;
    System system = System::x11;
};
} // namespace duskstudio::a11y
