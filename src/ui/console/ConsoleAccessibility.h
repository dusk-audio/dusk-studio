#pragma once

#include "ConsoleSemantics.h"
#include "ShellServices.h"
#include "StripLayout.h"
#include "StripServices.h"
#include "../a11y/AccessibilityBridge.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

// The console's ConsoleSemantics as assistive technology reads it, through the
// accessibility bridge of the console's native window: every strip from the
// session and the model, bounds where the last frame drew a control, and every
// request run through the semantics, so it takes the path a pointer's does.
// The tree is built only while assistive technology listens. Message thread only.
namespace duskstudio::console
{
class ConsoleAccessibility final
{
public:
    ConsoleAccessibility (Session& session, const ConsoleModel& model, ConsoleController& controller,
                          const StripServices& strips, const ShellServices& shell);

    // A new native window: requests read from an earlier one are refused.
    // `requestFrame` asks the window to draw, so the bounds follow an activation.
    void attach (a11y::AccessibilityBridge& bridge, std::function<void()> requestFrame,
                 std::function<bool()> windowShown);
    // Forgets the window, before it is destroyed; inactive until the next attach.
    void detach() noexcept;
    bool isActive() const noexcept { return bridge != nullptr && bridge->isActive(); }

    // Opens a track's or a bus's name for typing, as a double-click does.
    void setRename (std::function<void (Strip strip, int index)> rename) { renameStrip = std::move (rename); }
    // Shows or hides the master's tape controls, as the TAPE header's "+" does.
    void setExpandTape (std::function<void()> expand) { expandTape = std::move (expand); }
    void setChannelEqActions (std::function<bool (int)> graph, std::function<dusk::MenuModel (int)> menu)
    {
        toggleEqGraph = std::move (graph);
        channelEqMenu = std::move (menu);
    }
    void setScrollHandler (std::function<bool (float)> move) { scrollTo = std::move (move); }
    bool hasScrollHandler() const noexcept { return static_cast<bool> (scrollTo); }

    // What a frame drew: each control's rectangle by its ConsoleSemantics id, and
    // the frames of the strips, buses and master, in console design pixels; then
    // where design pixel (0, 0) sits in the window and the window pixels per
    // design pixel.
    void frameDrawn (const std::unordered_map<std::string, Rect>& drawn, const ConsoleFrames& frames,
                     float originX, float originY, float scale);
    void scrollBarDrawn (a11y::Bounds windowBounds, double value, double maximum, double step);
    void hideScrollBar();

    // Builds the tree and hands it to the bridge when it differs from the last.
    void refresh (bool force);

    // The tree as the bridge gets it.
    std::vector<a11y::Node> accessibleNodes();

    a11y::ActionResult perform (const std::string& id, std::uint64_t generation, a11y::Action action,
                                double value, const std::string& text);

    ConsoleSemantics& semantics() noexcept { return producer; }

private:
    bool press (const std::string& id);
    bool showMenu (const std::string& id);
    dusk::MenuModel trackMenu (int track, const std::string& name, float x, float y);
    dusk::MenuModel busMenu (int bus, const std::string& name);
    dusk::MenuModel masterMenu (const std::string& name);
    std::string focusedNode() const;
    bool block();

    Session& session;
    const ConsoleModel& model;
    ConsoleController& controller;
    const StripServices& strips;
    const ShellServices& shell;
    ConsoleSemantics producer;
    a11y::AccessibilityBridge* bridge = nullptr;
    std::function<void()> frameRequest;
    std::function<bool()> windowShown;
    std::function<void (Strip strip, int index)> renameStrip;
    std::function<void()> expandTape;
    std::function<bool (int)> toggleEqGraph;
    std::function<dusk::MenuModel (int)> channelEqMenu;
    std::function<bool (float)> scrollTo;
    a11y::Node scrollBar;

    std::unordered_map<std::string, Rect> bounds;
    float originX = 0.0f, originY = 0.0f, scale = 1.0f;
    bool boundsChanged = true;
    bool wasActive = false;
    bool pending = true;
    std::string focusedControl;
    int stripAtFocusRequest = -1;
    std::vector<a11y::Node> published;
    std::chrono::steady_clock::time_point builtAt {};
};
} // namespace duskstudio::console
