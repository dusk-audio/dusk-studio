#pragma once

#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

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
    meter,
    horizontalScrollBar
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

// Bit for bit, so a value that did not move is never sent again.
template <typename Number>
inline bool bitsDiffer (Number a, Number b) noexcept
{
    return std::memcmp (&a, &b, sizeof (Number)) != 0;
}

// Whether a rebuilt tree says nothing new. Meters move with the audio; their
// readings go out with the next change of anything else and never make a change
// of their own.
inline bool sameTree (const std::vector<Node>& a, const std::vector<Node>& b)
{
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        const auto& x = a[i];
        const auto& y = b[i];
        const bool meter = x.role == Role::meter;
        if (x.id != y.id || x.parent != y.parent || x.role != y.role || x.label != y.label || x.help != y.help
            || x.enabled != y.enabled || x.checked != y.checked || x.focused != y.focused || x.actions != y.actions
            || x.clipsChildren != y.clipsChildren || bitsDiffer (x.minimum, y.minimum)
            || bitsDiffer (x.maximum, y.maximum) || bitsDiffer (x.step, y.step)
            || bitsDiffer (x.bounds.x, y.bounds.x) || bitsDiffer (x.bounds.y, y.bounds.y)
            || bitsDiffer (x.bounds.width, y.bounds.width) || bitsDiffer (x.bounds.height, y.bounds.height))
            return false;
        if (! meter && (bitsDiffer (x.value, y.value) || x.valueText != y.valueText))
            return false;
    }
    return true;
}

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
