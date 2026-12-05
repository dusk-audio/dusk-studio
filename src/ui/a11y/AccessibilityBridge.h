#pragma once

#include "AccessibleTree.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Publishes one native window's Nodes to the platform's assistive technology
// through AccessKit (AT-SPI on Linux, UI Automation on Windows, NSAccessibility
// on macOS) and hands the requests it receives back to the producer. Message
// thread only. Without AccessKit in the build every call does nothing.
//
// The owner attaches it once the native child exists, pumps it from the
// child's idle callback, invalidates it before a close that may be deferred,
// and detaches it before the child is destroyed.
namespace duskstudio::a11y
{
class AccessibilityBridge final
{
public:
    // What a request asks of the producer, already checked against the tree it
    // was made on: `value` for setValue, `text` for setValueText.
    using ActionHandler = std::function<ActionResult (const std::string& id, std::uint64_t generation,
                                                      Action action, double value, const std::string& text)>;

    struct Outcome
    {
        std::string id; // empty when the request named no node of the tree
        Action action = Action::press;
        ActionResult result = ActionResult::unsupported;
    };

    AccessibilityBridge();
    ~AccessibilityBridge();

    AccessibilityBridge (const AccessibilityBridge&) = delete;
    AccessibilityBridge& operator= (const AccessibilityBridge&) = delete;

    void setTitle (std::string title);
    // The window's pixels per design pixel.
    void setScaleFactor (double scale);
    // The whole tree. `generation` changes when the producer's window is built
    // again; a request made against another generation is refused.
    void setTree (std::vector<Node> nodes, std::uint64_t generation);
    void setActionHandler (ActionHandler handler);
    // Called at the top of every pump() while assistive technology is listening,
    // the one that serves its activation included, so a producer that builds its
    // tree from a model sends it only when someone reads it.
    void setRefresh (std::function<void()> refresh);

    // False when the platform or the build has no adapter for the window.
    bool attach (const NativeWindow& window);
    // No request reaches the producer after this, though the adapter stays up
    // until detach().
    void invalidate();
    // Frees the adapter. Before the native child is destroyed.
    void detach();
    bool isAttached() const noexcept;
    // Assistive technology activated the adapter and has not let it go.
    bool isActive() const noexcept;

    void setWindowFocused (bool focused);
    // A hidden native child shows nothing, though its tree stays.
    void setHidden (bool hidden);

    // Sends a changed tree, serves an activation and routes the requests that
    // arrived since the last call.
    void pump();

    // What pump() did with each request since the last call.
    std::vector<Outcome> takeOutcomes();
    std::uint64_t droppedRequests() const noexcept;

    // For tests: take a registry token as attach() does, with no adapter, so
    // requests posted under tokenForTest() reach pump().
    bool enrollWithoutAdapterForTest();
    std::uint64_t tokenForTest() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace duskstudio::a11y
