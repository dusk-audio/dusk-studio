#include "AccessibilityBridge.h"
#include "AccessibilityRegistry.h"

#include <utility>

#if DUSKSTUDIO_HAS_ACCESSKIT
#include "AccessKitAdapter.h"
#include "AccessKitTree.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <optional>
#include <unordered_map>

namespace duskstudio::a11y
{
bool postRequest (std::uint64_t token, const accesskit_action_request& request) noexcept
{
    PendingAction pending;
    pending.node = request.target_node;
    pending.kind = static_cast<int> (request.action);
    if (request.data.has_value)
    {
        const auto& data = request.data.value;
        if (data.tag == ACCESSKIT_ACTION_DATA_NUMERIC_VALUE)
        {
            pending.hasNumber = true;
            pending.number = data.numeric_value;
        }
        else if (data.tag == ACCESSKIT_ACTION_DATA_VALUE && data.value != nullptr)
        {
            pending.hasText = true;
            std::size_t length = 0;
            while (data.value[length] != '\0' && length < PendingAction::kMaxText)
                ++length;
            pending.textTruncated = length == PendingAction::kMaxText;
            if (pending.textTruncated)
                length = PendingAction::kMaxText - 1;
            std::memcpy (pending.text, data.value, length);
            pending.text[length] = '\0';
            pending.textLength = static_cast<std::uint32_t> (length);
        }
    }
    return AccessibilityRegistry::process().post (token, pending);
}

// Null leaves the adapter waiting; the bridge's next pump() activates it with
// the whole tree.
accesskit_tree_update* activationCallback (void* userdata) noexcept
{
    AccessibilityRegistry::process().requestActivation (tokenFromUserdata (userdata));
    return nullptr;
}

void actionCallback (accesskit_action_request* request, void* userdata) noexcept
{
    if (request == nullptr)
        return;
    postRequest (tokenFromUserdata (userdata), *request);
    accesskit_action_request_free (request);
}

void deactivationCallback (void* userdata) noexcept
{
    AccessibilityRegistry::process().requestDeactivation (tokenFromUserdata (userdata));
}

namespace
{
constexpr std::size_t kMaxOutcomes = 64;
constexpr auto kBoundsInterval = std::chrono::milliseconds (500);

std::optional<Action> actionFor (const PendingAction& request, const Node& node)
{
    switch (static_cast<accesskit_action> (request.kind))
    {
        case ACCESSKIT_ACTION_CLICK:
            return offers (node.actions, Action::toggle) ? Action::toggle : Action::press;
        case ACCESSKIT_ACTION_SET_VALUE:
            return request.hasText ? Action::setValueText : Action::setValue;
        case ACCESSKIT_ACTION_INCREMENT:
            return Action::increment;
        case ACCESSKIT_ACTION_DECREMENT:
            return Action::decrement;
        case ACCESSKIT_ACTION_SHOW_CONTEXT_MENU:
            return Action::showMenu;
        case ACCESSKIT_ACTION_FOCUS:
            return Action::focus;
        default:
            return std::nullopt;
    }
}
} // namespace

struct AccessibilityBridge::Impl
{
    static constexpr std::size_t kDrainBatch = AccessibilityRegistry::kQueue;

    TreeState state;
    std::uint64_t generation = 0;
    NodeIds ids;
    std::unordered_map<std::string, std::size_t> indexById;
    ActionHandler handler;
    std::function<void()> refresh;

    std::uint64_t token = 0;
    std::unique_ptr<PlatformAdapter> adapter;
    bool dirty = true;
    bool activated = false;
    std::chrono::steady_clock::time_point boundsAt;

    std::array<PendingAction, kDrainBatch> drained {};
    std::vector<Outcome> outcomes;

    static accesskit_tree_update* buildUpdate (void* userdata)
    {
        auto& self = *static_cast<Impl*> (userdata);
        return buildTreeUpdate (self.state, self.ids);
    }

    void retire()
    {
        if (token != 0)
            AccessibilityRegistry::process().retire (token);
        token = 0;
    }

    void record (Outcome outcome)
    {
        if (outcomes.size() == kMaxOutcomes)
            outcomes.erase (outcomes.begin());
        outcomes.push_back (std::move (outcome));
    }

    Outcome route (const PendingAction& request)
    {
        Outcome outcome;
        const auto name = ids.nameFor (request.node);
        const auto found = name.has_value() ? indexById.find (*name) : indexById.end();
        if (found == indexById.end())
        {
            outcome.result = ActionResult::unknownNode;
            return outcome;
        }
        const auto& node = state.nodes[found->second];
        outcome.id = node.id;
        const auto action = actionFor (request, node);
        if (! action.has_value())
            return outcome;
        outcome.action = *action;

        if (request.generation != generation)
            outcome.result = ActionResult::staleGeneration;
        else if (state.hidden)
            outcome.result = ActionResult::blocked;
        else if (! node.enabled)
            outcome.result = ActionResult::disabled;
        else if (! offers (node.actions, *action) || ! handler)
            outcome.result = ActionResult::unsupported;
        else if (*action == Action::setValue && ! (request.hasNumber && std::isfinite (request.number)))
            outcome.result = ActionResult::badValue;
        else if (*action == Action::setValueText && request.textTruncated)
            outcome.result = ActionResult::badValue;
        else
            // The outcome's own copy of the id: a handler may set a new tree.
            outcome.result = handler (outcome.id, request.generation, *action, request.number,
                                      std::string (request.text, request.textLength));
        return outcome;
    }
};

AccessibilityBridge::AccessibilityBridge() : impl (std::make_unique<Impl>()) {}

AccessibilityBridge::~AccessibilityBridge()
{
    detach();
}

void AccessibilityBridge::setTitle (std::string title)
{
    if (title == impl->state.title)
        return;
    impl->state.title = std::move (title);
    impl->dirty = true;
}

void AccessibilityBridge::setScaleFactor (double scale)
{
    if (! (scale > 0.0) || std::abs (scale - impl->state.scale) < 1.0e-9)
        return;
    impl->state.scale = scale;
    impl->dirty = true;
}

void AccessibilityBridge::setTree (std::vector<Node> nodes, std::uint64_t generation)
{
    impl->state.nodes = std::move (nodes);
    impl->generation = generation;
    impl->indexById.clear();
    for (std::size_t i = 0; i < impl->state.nodes.size(); ++i)
    {
        impl->indexById.emplace (impl->state.nodes[i].id, i);
        impl->ids.idFor (impl->state.nodes[i].id);
    }
    impl->dirty = true;
}

void AccessibilityBridge::setActionHandler (ActionHandler handler)
{
    impl->handler = std::move (handler);
}

void AccessibilityBridge::setRefresh (std::function<void()> refresh)
{
    impl->refresh = std::move (refresh);
}

bool AccessibilityBridge::attach (const NativeWindow& window)
{
    detach();
    impl->token = AccessibilityRegistry::process().enroll();
    if (impl->token == 0)
        return false;
    impl->adapter = makePlatformAdapter (window, impl->token);
    if (impl->adapter == nullptr)
    {
        impl->retire();
        return false;
    }
    impl->dirty = true;
    return true;
}

void AccessibilityBridge::invalidate()
{
    impl->retire();
}

void AccessibilityBridge::detach()
{
    impl->retire();
    impl->adapter.reset();
    impl->activated = false;
}

bool AccessibilityBridge::isAttached() const noexcept
{
    return impl->adapter != nullptr;
}

bool AccessibilityBridge::isActive() const noexcept
{
    return impl->activated && impl->token != 0;
}

void AccessibilityBridge::setWindowFocused (bool focused)
{
    if (impl->adapter != nullptr && impl->token != 0)
        impl->adapter->setFocused (focused);
}

void AccessibilityBridge::setHidden (bool hidden)
{
    if (hidden == impl->state.hidden)
        return;
    impl->state.hidden = hidden;
    impl->dirty = true;
}

void AccessibilityBridge::pump()
{
    auto& registry = AccessibilityRegistry::process();
    const auto token = impl->token;
    if (token == 0)
        return;

    if (registry.takeDeactivation (token))
        impl->activated = false;
    const auto now = std::chrono::steady_clock::now();
    if (registry.takeActivationRequest (token))
    {
        impl->activated = true;
        impl->dirty = true;
        if (impl->adapter != nullptr)
            impl->adapter->refreshScreenBounds();
        impl->boundsAt = now;
    }
    else if (impl->activated && impl->adapter != nullptr && now - impl->boundsAt >= kBoundsInterval)
    {
        impl->adapter->refreshScreenBounds();
        impl->boundsAt = now;
    }

    if (impl->activated && impl->refresh)
    {
        impl->refresh();
        if (impl->token != token)
            return;
    }

    if (impl->dirty)
    {
        if (impl->adapter != nullptr)
            impl->adapter->update (&Impl::buildUpdate, impl.get());
        registry.publishGeneration (token, impl->generation);
        impl->dirty = false;
    }

    for (;;)
    {
        const auto count = registry.drain (token, impl->drained.data(), impl->drained.size());
        for (std::size_t i = 0; i < count; ++i)
            impl->record (impl->route (impl->drained[i]));
        if (count < impl->drained.size() || impl->token != token)
            break;
    }
}

std::vector<AccessibilityBridge::Outcome> AccessibilityBridge::takeOutcomes()
{
    return std::exchange (impl->outcomes, {});
}

std::uint64_t AccessibilityBridge::droppedRequests() const noexcept
{
    return AccessibilityRegistry::process().droppedActions (impl->token);
}

bool AccessibilityBridge::enrollWithoutAdapterForTest()
{
    detach();
    impl->token = AccessibilityRegistry::process().enroll();
    impl->dirty = true;
    return impl->token != 0;
}

std::uint64_t AccessibilityBridge::tokenForTest() const noexcept
{
    return impl->token;
}
} // namespace duskstudio::a11y

#else

namespace duskstudio::a11y
{
struct AccessibilityBridge::Impl
{
};

AccessibilityBridge::AccessibilityBridge() : impl (std::make_unique<Impl>()) {}
AccessibilityBridge::~AccessibilityBridge() = default;
void AccessibilityBridge::setTitle (std::string) {}
void AccessibilityBridge::setScaleFactor (double) {}
void AccessibilityBridge::setTree (std::vector<Node>, std::uint64_t) {}
void AccessibilityBridge::setActionHandler (ActionHandler) {}
void AccessibilityBridge::setRefresh (std::function<void()>) {}
bool AccessibilityBridge::attach (const NativeWindow&) { return false; }
void AccessibilityBridge::invalidate() {}
void AccessibilityBridge::detach() {}
bool AccessibilityBridge::isAttached() const noexcept { return false; }
bool AccessibilityBridge::isActive() const noexcept { return false; }
void AccessibilityBridge::setWindowFocused (bool) {}
void AccessibilityBridge::setHidden (bool) {}
void AccessibilityBridge::pump() {}
std::vector<AccessibilityBridge::Outcome> AccessibilityBridge::takeOutcomes() { return {}; }
std::uint64_t AccessibilityBridge::droppedRequests() const noexcept { return 0; }
bool AccessibilityBridge::enrollWithoutAdapterForTest() { return false; }
std::uint64_t AccessibilityBridge::tokenForTest() const noexcept { return 0; }
} // namespace duskstudio::a11y

#endif
