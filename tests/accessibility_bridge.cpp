#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#if defined(_WIN32)
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
#endif

#include "../src/ui/a11y/AccessibilityBridge.h"
#include "../src/ui/a11y/AccessibilityRegistry.h"

#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using duskstudio::a11y::AccessibilityRegistry;
using duskstudio::a11y::PendingAction;
using Catch::Matchers::WithinAbs;

TEST_CASE ("Accessibility registry tokens only grow, and a retired one is dead", "[a11y]")
{
    auto registry = std::make_unique<AccessibilityRegistry>();
    const auto first = registry->enroll();
    const auto second = registry->enroll();
    REQUIRE (first != 0);
    REQUIRE (second > first);

    registry->retire (first);
    REQUIRE_FALSE (registry->isLive (first));
    REQUIRE (registry->isLive (second));

    const auto third = registry->enroll();
    REQUIRE (third > second);

    PendingAction action;
    REQUIRE_FALSE (registry->post (first, action));
    REQUIRE_FALSE (registry->requestActivation (first));
    REQUIRE_FALSE (registry->requestDeactivation (first));
    REQUIRE_FALSE (registry->post (0, action));
    REQUIRE (registry->post (third, action));
}

TEST_CASE ("Accessibility registry refuses a window past its slots and reuses a freed slot under a new token", "[a11y]")
{
    auto registry = std::make_unique<AccessibilityRegistry>();
    std::vector<std::uint64_t> tokens;
    for (std::size_t i = 0; i < AccessibilityRegistry::kSlots; ++i)
    {
        tokens.push_back (registry->enroll());
        REQUIRE (tokens.back() != 0);
    }
    REQUIRE (registry->enroll() == 0);

    registry->retire (tokens[3]);
    const auto again = registry->enroll();
    REQUIRE (again > tokens.back());
    REQUIRE_FALSE (registry->isLive (tokens[3]));
}

TEST_CASE ("Accessibility registry queues requests in order, stamps the generation and counts what it drops", "[a11y]")
{
    auto registry = std::make_unique<AccessibilityRegistry>();
    const auto token = registry->enroll();
    registry->publishGeneration (token, 7);

    static constexpr std::size_t kOver = 3;
    for (std::size_t i = 0; i < AccessibilityRegistry::kQueue + kOver; ++i)
    {
        PendingAction action;
        action.node = 100 + i;
        action.generation = 99; // overwritten by the registry
        registry->post (token, action);
    }
    REQUIRE (registry->droppedActions (token) == kOver);

    std::vector<PendingAction> drained (AccessibilityRegistry::kQueue + kOver);
    const auto count = registry->drain (token, drained.data(), drained.size());
    REQUIRE (count == AccessibilityRegistry::kQueue);
    for (std::size_t i = 0; i < count; ++i)
    {
        REQUIRE (drained[i].node == 100 + i);
        REQUIRE (drained[i].generation == 7);
    }
    REQUIRE (registry->drain (token, drained.data(), drained.size()) == 0);
}

TEST_CASE ("Accessibility registry hands an activation or a deactivation over once", "[a11y]")
{
    auto registry = std::make_unique<AccessibilityRegistry>();
    const auto token = registry->enroll();
    REQUIRE_FALSE (registry->takeActivationRequest (token));
    REQUIRE (registry->requestActivation (token));
    REQUIRE (registry->requestActivation (token));
    REQUIRE (registry->takeActivationRequest (token));
    REQUIRE_FALSE (registry->takeActivationRequest (token));

    REQUIRE (registry->requestDeactivation (token));
    REQUIRE (registry->takeDeactivation (token));
    REQUIRE_FALSE (registry->takeDeactivation (token));
}

#if DUSKSTUDIO_HAS_ACCESSKIT
#include "../src/ui/a11y/AccessKitAdapter.h"
#include "../src/ui/a11y/AccessKitTree.h"

using namespace duskstudio::a11y;

namespace
{
struct AkFree
{
    void operator() (char* s) const { accesskit_string_free (s); }
};
using AkString = std::unique_ptr<char, AkFree>;

std::string text (char* raw)
{
    const AkString owned (raw);
    return owned != nullptr ? std::string (owned.get()) : std::string();
}

struct OwnedTree
{
    BuiltTree tree;
    ~OwnedTree()
    {
        for (auto& node : tree.nodes)
            accesskit_node_free (node.node);
    }
    const accesskit_node* find (accesskit_node_id id) const
    {
        for (const auto& node : tree.nodes)
            if (node.id == id)
                return node.node;
        return nullptr;
    }
};

std::vector<accesskit_node_id> childrenOf (const accesskit_node* node)
{
    const auto ids = accesskit_node_children (node);
    return { ids.values, ids.values + ids.length };
}

Node slider()
{
    Node node;
    node.id = "track.1.fader";
    node.role = Role::slider;
    node.label = "Track 1 fader";
    node.help = "Level";
    node.valueText = "-6.0 dB";
    node.value = -6.0;
    node.minimum = -60.0;
    node.maximum = 12.0;
    node.step = 0.5;
    node.bounds = { 10.0, 20.0, 30.0, 200.0 };
    node.actions = Action::setValue | Action::setValueText | Action::increment | Action::decrement;
    return node;
}

Node toggle (const std::string& id, bool on)
{
    Node node;
    node.id = id;
    node.role = Role::toggle;
    node.label = id;
    node.checked = on;
    node.bounds = { 0.0, 0.0, 20.0, 20.0 };
    node.actions = Action::toggle | Action::showMenu;
    return node;
}

Node button (const std::string& id)
{
    Node node;
    node.id = id;
    node.role = Role::button;
    node.label = id;
    node.bounds = { 0.0, 0.0, 20.0, 20.0 };
    node.actions = static_cast<unsigned> (Action::press);
    return node;
}

accesskit_action_request request (accesskit_node_id target, accesskit_action action)
{
    accesskit_action_request made {};
    made.action = action;
    made.target_node = target;
    return made;
}

struct Call
{
    std::string id;
    std::uint64_t generation = 0;
    Action action = Action::press;
    double value = 0.0;
    std::string text;
};
} // namespace

TEST_CASE ("AccessKit node carries the role, the text, the range and the state", "[a11y]")
{
    auto* built = buildNode (slider());
    REQUIRE (accesskit_node_role (built) == ACCESSKIT_ROLE_SLIDER);
    REQUIRE (text (accesskit_node_label (built)) == "Track 1 fader");
    REQUIRE (text (accesskit_node_description (built)) == "Level");
    REQUIRE (text (accesskit_node_value (built)) == "-6.0 dB");
    REQUIRE_THAT (accesskit_node_numeric_value (built).value, WithinAbs (-6.0, 1e-12));
    REQUIRE_THAT (accesskit_node_min_numeric_value (built).value, WithinAbs (-60.0, 1e-12));
    REQUIRE_THAT (accesskit_node_max_numeric_value (built).value, WithinAbs (12.0, 1e-12));
    REQUIRE_THAT (accesskit_node_numeric_value_step (built).value, WithinAbs (0.5, 1e-12));
    REQUIRE_FALSE (accesskit_node_is_disabled (built));
    REQUIRE_FALSE (accesskit_node_toggled (built).has_value);
    const auto bounds = accesskit_node_bounds (built);
    REQUIRE (bounds.has_value);
    REQUIRE_THAT (bounds.value.x0, WithinAbs (10.0, 1e-12));
    REQUIRE_THAT (bounds.value.y1, WithinAbs (220.0, 1e-12));
    REQUIRE (accesskit_node_supports_action (built, ACCESSKIT_ACTION_SET_VALUE));
    REQUIRE (accesskit_node_supports_action (built, ACCESSKIT_ACTION_INCREMENT));
    REQUIRE (accesskit_node_supports_action (built, ACCESSKIT_ACTION_DECREMENT));
    REQUIRE_FALSE (accesskit_node_supports_action (built, ACCESSKIT_ACTION_CLICK));
    accesskit_node_free (built);

    SECTION ("a toggle is a button that is pressed or not, and clicks")
    {
        auto* on = buildNode (toggle ("mute", true));
        REQUIRE (accesskit_node_role (on) == ACCESSKIT_ROLE_BUTTON);
        REQUIRE (accesskit_node_toggled (on).has_value);
        REQUIRE (accesskit_node_toggled (on).value == ACCESSKIT_TOGGLED_TRUE);
        REQUIRE (accesskit_node_supports_action (on, ACCESSKIT_ACTION_CLICK));
        REQUIRE (accesskit_node_supports_action (on, ACCESSKIT_ACTION_SHOW_CONTEXT_MENU));
        accesskit_node_free (on);
    }

    SECTION ("text, without a range, offers no number")
    {
        Node label;
        label.id = "name";
        label.role = Role::text;
        label.label = "Kick";
        label.enabled = false;
        auto* built2 = buildNode (label);
        REQUIRE (accesskit_node_role (built2) == ACCESSKIT_ROLE_LABEL);
        REQUIRE (text (accesskit_node_value (built2)) == "Kick");
        REQUIRE (text (accesskit_node_label (built2)).empty());
        REQUIRE_FALSE (accesskit_node_numeric_value (built2).has_value);
        REQUIRE (accesskit_node_is_disabled (built2));
        accesskit_node_free (built2);
    }

    SECTION ("text that has a value reads the value, not its label")
    {
        Node status;
        status.id = "status";
        status.role = Role::text;
        status.label = "Status";
        status.valueText = "Pressed 1 time";
        auto* built2 = buildNode (status);
        REQUIRE (text (accesskit_node_value (built2)) == "Pressed 1 time");
        REQUIRE (text (accesskit_node_label (built2)).empty());
        accesskit_node_free (built2);
    }

    SECTION ("a scrolled list clips its children")
    {
        Node list;
        list.id = "takes";
        list.clipsChildren = true;
        auto* built2 = buildNode (list);
        REQUIRE (accesskit_node_clips_children (built2));
        accesskit_node_free (built2);
    }

    SECTION ("a node that is not showing keeps empty bounds rather than none")
    {
        auto hiddenSlider = slider();
        hiddenSlider.bounds = {};
        for (const auto& [node, showing] : { std::pair { hiddenSlider, true }, std::pair { slider(), false } })
        {
            auto* built2 = buildNode (node, showing);
            const auto empty = accesskit_node_bounds (built2);
            REQUIRE (empty.has_value);
            REQUIRE_THAT (empty.value.x1 - empty.value.x0, WithinAbs (0.0, 1e-12));
            REQUIRE_THAT (empty.value.y1 - empty.value.y0, WithinAbs (0.0, 1e-12));
            accesskit_node_free (built2);
        }
    }
}

TEST_CASE ("AccessKit tree hangs each node from its parent and a stray from the window", "[a11y]")
{
    TreeState state;
    state.title = "Mixer";
    Node strip;
    strip.id = "track.1";
    strip.label = "Track 1";
    auto fader = slider();
    fader.parent = "track.1";
    fader.focused = true;
    auto stray = button ("stray");
    stray.parent = "no.such.parent";
    auto duplicate = button ("track.1");
    state.nodes = { strip, fader, stray, duplicate };

    NodeIds ids;
    OwnedTree owned { buildNodes (state, ids) };
    const auto& tree = owned.tree;
    REQUIRE (tree.nodes.size() == 4);
    REQUIRE (tree.nodes.front().id == NodeIds::kWindow);
    REQUIRE (accesskit_node_role (tree.nodes.front().node) == ACCESSKIT_ROLE_WINDOW);
    REQUIRE (text (accesskit_node_label (tree.nodes.front().node)) == "Mixer");

    const auto stripId = ids.idFor ("track.1");
    const auto faderId = ids.idFor ("track.1.fader");
    const auto strayId = ids.idFor ("stray");
    REQUIRE (childrenOf (owned.find (NodeIds::kWindow)) == std::vector<accesskit_node_id> { stripId, strayId });
    REQUIRE (childrenOf (owned.find (stripId)) == std::vector<accesskit_node_id> { faderId });
    REQUIRE (accesskit_node_role (owned.find (stripId)) == ACCESSKIT_ROLE_GROUP);
    REQUIRE (tree.focus == faderId);

    SECTION ("the window carries the scale and a whole tree is never null")
    {
        state.scale = 2.0;
        OwnedTree scaled { buildNodes (state, ids) };
        const auto* transform = accesskit_node_transform (scaled.find (NodeIds::kWindow));
        REQUIRE (transform != nullptr);
        REQUIRE_THAT (transform->_0[0], WithinAbs (2.0, 1e-12));
        REQUIRE_THAT (transform->_0[3], WithinAbs (2.0, 1e-12));

        auto* update = buildTreeUpdate (state, ids);
        REQUIRE (update != nullptr);
        accesskit_tree_update_free (update);
    }
}

TEST_CASE ("AccessKit node ids stay with their names and are never reused", "[a11y]")
{
    NodeIds ids;
    const auto a = ids.idFor ("a");
    const auto b = ids.idFor ("b");
    REQUIRE (a > NodeIds::kWindow);
    REQUIRE (b > a);
    REQUIRE (ids.idFor ("a") == a);
    REQUIRE (ids.nameFor (b) == std::optional<std::string> ("b"));
    REQUIRE_FALSE (ids.nameFor (b + 1).has_value());
    REQUIRE_FALSE (ids.nameFor (NodeIds::kWindow).has_value());

    TreeState withoutA;
    withoutA.nodes = { button ("b"), button ("c") };
    OwnedTree tree { buildNodes (withoutA, ids) };
    const auto c = ids.idFor ("c");
    REQUIRE (c > b);
    REQUIRE (ids.idFor ("a") == a);
}

TEST_CASE ("Accessibility bridge routes each request to the producer as the node offers it", "[a11y]")
{
    AccessibilityBridge bridge;
    REQUIRE (bridge.enrollWithoutAdapterForTest());
    const auto token = bridge.tokenForTest();

    auto disabled = button ("disabled");
    disabled.enabled = false;
    auto meter = Node {};
    meter.id = "meter";
    meter.role = Role::meter;
    bridge.setTree ({ slider(), toggle ("mute", false), button ("freeze"), disabled, meter }, 5);
    // In first-seen order after the window.
    static constexpr accesskit_node_id kFader = 2, kMute = 3, kFreeze = 4, kDisabled = 5, kMeter = 6;

    std::vector<Call> calls;
    bridge.setActionHandler ([&calls] (const std::string& id, std::uint64_t generation, Action action,
                                       double value, const std::string& typed)
    {
        calls.push_back ({ id, generation, action, value, typed });
        return ActionResult::done;
    });
    bridge.pump();

    auto expect = [&] (const accesskit_action_request& made, Action action, ActionResult result)
    {
        calls.clear();
        REQUIRE (postRequest (token, made));
        bridge.pump();
        const auto outcomes = bridge.takeOutcomes();
        REQUIRE (outcomes.size() == 1);
        REQUIRE (outcomes[0].action == action);
        REQUIRE (outcomes[0].result == result);
        REQUIRE (calls.size() == (result == ActionResult::done ? 1u : 0u));
        return outcomes[0];
    };

    SECTION ("a click toggles a toggle and presses a button")
    {
        REQUIRE (expect (request (kMute, ACCESSKIT_ACTION_CLICK), Action::toggle, ActionResult::done).id == "mute");
        REQUIRE (calls[0].generation == 5);
        REQUIRE (expect (request (kFreeze, ACCESSKIT_ACTION_CLICK), Action::press, ActionResult::done).id == "freeze");
    }

    SECTION ("a number sets the value and text sets the value text")
    {
        auto numeric = request (kFader, ACCESSKIT_ACTION_SET_VALUE);
        numeric.data.has_value = true;
        numeric.data.value.tag = ACCESSKIT_ACTION_DATA_NUMERIC_VALUE;
        numeric.data.value.numeric_value = -12.5;
        expect (numeric, Action::setValue, ActionResult::done);
        REQUIRE_THAT (calls[0].value, WithinAbs (-12.5, 1e-12));

        char typed[] = "-3 dB";
        auto textual = request (kFader, ACCESSKIT_ACTION_SET_VALUE);
        textual.data.has_value = true;
        textual.data.value.tag = ACCESSKIT_ACTION_DATA_VALUE;
        textual.data.value.value = typed;
        expect (textual, Action::setValueText, ActionResult::done);
        REQUIRE (calls[0].text == "-3 dB");

        expect (request (kFader, ACCESSKIT_ACTION_INCREMENT), Action::increment, ActionResult::done);
        expect (request (kFader, ACCESSKIT_ACTION_DECREMENT), Action::decrement, ActionResult::done);
    }

    SECTION ("a value that is not a number, or text cut short, is refused")
    {
        auto numeric = request (kFader, ACCESSKIT_ACTION_SET_VALUE);
        numeric.data.has_value = true;
        numeric.data.value.tag = ACCESSKIT_ACTION_DATA_NUMERIC_VALUE;
        numeric.data.value.numeric_value = std::numeric_limits<double>::quiet_NaN();
        expect (numeric, Action::setValue, ActionResult::badValue);

        expect (request (kFader, ACCESSKIT_ACTION_SET_VALUE), Action::setValue, ActionResult::badValue);

        std::string tooLong (PendingAction::kMaxText + 10, '9');
        auto textual = request (kFader, ACCESSKIT_ACTION_SET_VALUE);
        textual.data.has_value = true;
        textual.data.value.tag = ACCESSKIT_ACTION_DATA_VALUE;
        textual.data.value.value = tooLong.data();
        expect (textual, Action::setValueText, ActionResult::badValue);
    }

    SECTION ("a node that is disabled, unknown or does not offer the action is refused")
    {
        expect (request (kDisabled, ACCESSKIT_ACTION_CLICK), Action::press, ActionResult::disabled);
        REQUIRE (expect (request (999, ACCESSKIT_ACTION_CLICK), Action::press, ActionResult::unknownNode).id.empty());
        expect (request (kMeter, ACCESSKIT_ACTION_CLICK), Action::press, ActionResult::unsupported);
        expect (request (kMute, ACCESSKIT_ACTION_INCREMENT), Action::increment, ActionResult::unsupported);
        expect (request (kMute, ACCESSKIT_ACTION_SCROLL_DOWN), Action::press, ActionResult::unsupported);
    }

    SECTION ("a node that left the tree is unknown though its id is not reused")
    {
        bridge.setTree ({ slider(), toggle ("solo", false) }, 5);
        bridge.pump();
        expect (request (kMute, ACCESSKIT_ACTION_CLICK), Action::press, ActionResult::unknownNode);
        REQUIRE (expect (request (kMeter + 1, ACCESSKIT_ACTION_CLICK), Action::toggle, ActionResult::done).id == "solo");
    }

    SECTION ("hiding a panel blocks queued actions until it is shown again")
    {
        REQUIRE (postRequest (token, request (kMute, ACCESSKIT_ACTION_CLICK)));
        bridge.setHidden (true);
        bridge.pump();
        const auto outcomes = bridge.takeOutcomes();
        REQUIRE (outcomes.size() == 1);
        REQUIRE (outcomes[0].result == ActionResult::blocked);
        REQUIRE (calls.empty());

        bridge.setHidden (false);
        expect (request (kMute, ACCESSKIT_ACTION_CLICK), Action::toggle, ActionResult::done);
    }

    SECTION ("a request made against an older generation is stale")
    {
        REQUIRE (postRequest (token, request (kMute, ACCESSKIT_ACTION_CLICK)));
        bridge.setTree ({ slider(), toggle ("mute", true) }, 6);
        bridge.pump();
        const auto outcomes = bridge.takeOutcomes();
        REQUIRE (outcomes.size() == 1);
        REQUIRE (outcomes[0].result == ActionResult::staleGeneration);
        REQUIRE (calls.empty());

        expect (request (kMute, ACCESSKIT_ACTION_CLICK), Action::toggle, ActionResult::done);
        REQUIRE (calls[0].generation == 6);
    }

    SECTION ("with no producer listening every request is unsupported")
    {
        bridge.setActionHandler ({});
        expect (request (kMute, ACCESSKIT_ACTION_CLICK), Action::toggle, ActionResult::unsupported);
    }

    SECTION ("a producer that sets a new tree from its handler is safe")
    {
        bridge.setActionHandler ([&] (const std::string& id, std::uint64_t generation, Action action, double value,
                                      const std::string& typed)
        {
            bridge.setTree ({ toggle ("other", false) }, 5);
            calls.push_back ({ id, generation, action, value, typed });
            return ActionResult::done;
        });
        REQUIRE (postRequest (token, request (kMute, ACCESSKIT_ACTION_CLICK)));
        REQUIRE (postRequest (token, request (kFreeze, ACCESSKIT_ACTION_CLICK)));
        bridge.pump();
        const auto outcomes = bridge.takeOutcomes();
        REQUIRE (outcomes.size() == 2);
        REQUIRE (outcomes[0].id == "mute");
        REQUIRE (calls[0].id == "mute");
        REQUIRE (outcomes[1].result == ActionResult::unknownNode);
    }
}

TEST_CASE ("Accessibility bridge drops what arrives after it is invalidated", "[a11y]")
{
    AccessibilityBridge bridge;
    REQUIRE (bridge.enrollWithoutAdapterForTest());
    const auto token = bridge.tokenForTest();
    bridge.setTree ({ button ("freeze") }, 1);
    int calls = 0;
    bridge.setActionHandler ([&calls] (const std::string&, std::uint64_t, Action, double, const std::string&)
    {
        ++calls;
        return ActionResult::done;
    });
    bridge.pump();

    REQUIRE (postRequest (token, request (2, ACCESSKIT_ACTION_CLICK)));
    bridge.invalidate();
    REQUIRE_FALSE (postRequest (token, request (2, ACCESSKIT_ACTION_CLICK)));
    REQUIRE (activationCallback (tokenAsUserdata (token)) == nullptr);
    bridge.pump();
    REQUIRE (calls == 0);
    REQUIRE (bridge.takeOutcomes().empty());

    SECTION ("and a new attachment takes a token the old callbacks cannot reach")
    {
        REQUIRE (bridge.enrollWithoutAdapterForTest());
        REQUIRE (bridge.tokenForTest() > token);
        bridge.pump();
        REQUIRE_FALSE (postRequest (token, request (2, ACCESSKIT_ACTION_CLICK)));
        REQUIRE (postRequest (bridge.tokenForTest(), request (2, ACCESSKIT_ACTION_CLICK)));
        bridge.pump();
        REQUIRE (calls == 1);
    }
}

TEST_CASE ("Accessibility bridge counts the requests a full queue turns away", "[a11y]")
{
    AccessibilityBridge bridge;
    REQUIRE (bridge.enrollWithoutAdapterForTest());
    bridge.setTree ({ button ("freeze") }, 1);
    bridge.setActionHandler ([] (const std::string&, std::uint64_t, Action, double, const std::string&)
    {
        return ActionResult::done;
    });
    bridge.pump();
    for (std::size_t i = 0; i < AccessibilityRegistry::kQueue + 2; ++i)
        postRequest (bridge.tokenForTest(), request (2, ACCESSKIT_ACTION_CLICK));
    REQUIRE (bridge.droppedRequests() == 2);
    bridge.pump();
    REQUIRE (bridge.takeOutcomes().size() == AccessibilityRegistry::kQueue);
}
#endif
