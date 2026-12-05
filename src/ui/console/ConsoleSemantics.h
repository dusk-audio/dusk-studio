#pragma once

#include "ConsoleController.h"
#include "ConsoleModel.h"
#include "ConsoleParameters.h"
#include "Rect.h"
#include "ValueText.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// What the console offers assistive technology and scenarios: every control of
// every strip, built from the session and the model rather than from what is
// drawn, so a strip on another page is there too and reads as not showing.
// Every action runs through the console controller, as pointer input does.
// Message thread only.
namespace duskstudio::console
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
    staleGeneration, // the node was read from a window that has since been rebuilt
    disabled,
    blocked,         // a modal covers the console
    unsupported,
    badValue
};

struct SemanticNode
{
    std::string id;      // stable: "track.3.fader" is the fourth track's fader on any page
    std::string parent;  // empty for a strip
    Role role = Role::group;
    std::string title, help, valueText;
    double value = 0.0, minimum = 0.0, maximum = 0.0, step = 0.0;
    bool enabled = true;
    std::optional<bool> checked;
    Rect bounds;         // where the last frame drew it; empty while it is not showing
    unsigned actions = 0;
};

// What only the view can do: a press that opens a panel, an editor or a
// confirmation (record arm, freeze, the insert slot, I/O, renaming), and the
// right-click menus. Each returns false when it did nothing.
struct SemanticsHooks
{
    std::function<bool (const std::string& id)> press;
    std::function<bool (const std::string& id)> showMenu;
    valuetext::CompText compText;
};

class ConsoleSemantics
{
public:
    ConsoleSemantics (const Session& session, const ConsoleModel& model, ConsoleController& controller);

    void setHooks (SemanticsHooks newHooks) { hooks = std::move (newHooks); }

    // The window was built again; nodes read from the old one no longer act.
    void newWindow() noexcept { ++windowGeneration; }
    std::uint64_t generation() const noexcept { return windowGeneration; }

    // Each frame's drawn rectangles, by node id.
    void setFrameBounds (std::unordered_map<std::string, Rect> bounds) { frameBounds = std::move (bounds); }

    // While a modal covers the console, nothing under it acts.
    void setBlocked (bool isBlocked) noexcept { blocked = isBlocked; }

    std::vector<SemanticNode> nodes() const;
    std::optional<SemanticNode> find (const std::string& id) const;
    std::optional<SemanticNode> findByTitle (const std::string& title) const;

    ActionResult perform (const std::string& id, std::uint64_t generation, Action action,
                          double value = 0.0, const std::string& text = {});

    struct Binding;
    struct Entry;

private:
    std::vector<Entry> build() const;
    ActionResult write (const Entry& entry, double value);

    const Session& session;
    const ConsoleModel& model;
    ConsoleController& controller;
    SemanticsHooks hooks;
    std::uint64_t windowGeneration = 1;
    std::unordered_map<std::string, Rect> frameBounds;
    bool blocked = false;
};
} // namespace duskstudio::console
