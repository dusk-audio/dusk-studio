#include "AccessKitTree.h"

#include <cmath>

namespace duskstudio::a11y
{
accesskit_node_id NodeIds::idFor (const std::string& name)
{
    const auto found = byName.find (name);
    if (found != byName.end())
        return found->second;
    const auto id = next++;
    byName.emplace (name, id);
    byId.emplace (id, name);
    return id;
}

std::optional<std::string> NodeIds::nameFor (accesskit_node_id id) const
{
    const auto found = byId.find (id);
    if (found == byId.end())
        return std::nullopt;
    return found->second;
}

namespace
{
accesskit_role roleFor (Role role)
{
    switch (role)
    {
        case Role::group:  return ACCESSKIT_ROLE_GROUP;
        case Role::slider: return ACCESSKIT_ROLE_SLIDER;
        case Role::button: return ACCESSKIT_ROLE_BUTTON;
        case Role::toggle: return ACCESSKIT_ROLE_BUTTON;
        case Role::radio:  return ACCESSKIT_ROLE_RADIO_BUTTON;
        case Role::text:   return ACCESSKIT_ROLE_LABEL;
        case Role::meter:  return ACCESSKIT_ROLE_METER;
        case Role::horizontalScrollBar: return ACCESSKIT_ROLE_SCROLL_BAR;
    }
    return ACCESSKIT_ROLE_GROUP;
}
} // namespace

accesskit_node* buildNode (const Node& node, bool showing)
{
    auto* built = accesskit_node_new (roleFor (node.role));
    if (node.role == Role::horizontalScrollBar)
        accesskit_node_set_orientation (built, ACCESSKIT_ORIENTATION_HORIZONTAL);
    // Static text carries what it reads as its value, which every platform
    // adapter takes as the text's name; a label beside it would win on macOS.
    const auto& value = node.role == Role::text && node.valueText.empty() ? node.label : node.valueText;
    if (! node.label.empty() && node.role != Role::text)
        accesskit_node_set_label_with_length (built, node.label.data(), node.label.size());
    if (! node.help.empty())
        accesskit_node_set_description_with_length (built, node.help.data(), node.help.size());
    if (! value.empty())
        accesskit_node_set_value_with_length (built, value.data(), value.size());
    if (node.maximum > node.minimum)
    {
        accesskit_node_set_numeric_value (built, node.value);
        accesskit_node_set_min_numeric_value (built, node.minimum);
        accesskit_node_set_max_numeric_value (built, node.maximum);
        if (node.step > 0.0)
            accesskit_node_set_numeric_value_step (built, node.step);
    }
    if (! node.enabled)
        accesskit_node_set_disabled (built);
    if (node.clipsChildren)
        accesskit_node_set_clips_children (built);
    if (node.checked.has_value())
        accesskit_node_set_toggled (built, *node.checked ? ACCESSKIT_TOGGLED_TRUE : ACCESSKIT_TOGGLED_FALSE);

    // An empty rectangle rather than none: the Linux adapter reads a node with
    // no bounds as showing.
    const auto& b = node.bounds;
    accesskit_node_set_bounds (built, b.isEmpty() || ! showing ? accesskit_rect { 0.0, 0.0, 0.0, 0.0 }
                                                  : accesskit_rect { b.x, b.y, b.x + b.width, b.y + b.height });

    if (offers (node.actions, Action::press) || offers (node.actions, Action::toggle))
        accesskit_node_add_action (built, ACCESSKIT_ACTION_CLICK);
    if (offers (node.actions, Action::setValue) || offers (node.actions, Action::setValueText))
        accesskit_node_add_action (built, ACCESSKIT_ACTION_SET_VALUE);
    if (offers (node.actions, Action::increment))
        accesskit_node_add_action (built, ACCESSKIT_ACTION_INCREMENT);
    if (offers (node.actions, Action::decrement))
        accesskit_node_add_action (built, ACCESSKIT_ACTION_DECREMENT);
    if (offers (node.actions, Action::showMenu))
        accesskit_node_add_action (built, ACCESSKIT_ACTION_SHOW_CONTEXT_MENU);
    if (offers (node.actions, Action::focus))
        accesskit_node_add_action (built, ACCESSKIT_ACTION_FOCUS);
    return built;
}

BuiltTree buildNodes (const TreeState& state, NodeIds& ids)
{
    BuiltTree tree;
    auto* window = accesskit_node_new (ACCESSKIT_ROLE_WINDOW);
    if (! state.title.empty())
        accesskit_node_set_label_with_length (window, state.title.data(), state.title.size());
    if (std::abs (state.scale - 1.0) > 1.0e-9)
    {
        const accesskit_affine scale { { state.scale, 0.0, 0.0, state.scale, 0.0, 0.0 } };
        accesskit_node_set_transform (window, scale);
    }
    tree.nodes.push_back ({ NodeIds::kWindow, window });

    // A parent has to come before its children, which keeps the tree a tree
    // whatever the producer sends: AccessKit aborts the process on a cycle.
    std::unordered_map<std::string, std::size_t> placed;
    for (const auto& node : state.nodes)
    {
        if (node.id.empty() || placed.count (node.id) != 0)
            continue;
        const auto id = ids.idFor (node.id);
        std::size_t parentIndex = 0;
        if (! node.parent.empty())
            if (const auto parent = placed.find (node.parent); parent != placed.end())
                parentIndex = parent->second;
        accesskit_node_push_child (tree.nodes[parentIndex].node, id);
        placed.emplace (node.id, tree.nodes.size());
        tree.nodes.push_back ({ id, buildNode (node, ! state.hidden) });
        if (node.focused && tree.focus == NodeIds::kWindow)
            tree.focus = id;
    }
    return tree;
}

accesskit_tree_update* buildTreeUpdate (const TreeState& state, NodeIds& ids)
{
    auto built = buildNodes (state, ids);
    auto* update = accesskit_tree_update_with_capacity_and_focus (built.nodes.size(), built.focus);
    auto* info = accesskit_tree_info_new (NodeIds::kWindow);
    accesskit_tree_info_set_toolkit_name (info, "Dusk Studio");
    accesskit_tree_update_set_tree_info (update, info);
    for (const auto& node : built.nodes)
        accesskit_tree_update_push_node (update, node.id, node.node);
    return update;
}
} // namespace duskstudio::a11y
