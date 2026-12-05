#pragma once

#include "AccessibleTree.h"

#include <accesskit.h>

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// Turns a window's Nodes into AccessKit nodes and tree updates. Message thread.
namespace duskstudio::a11y
{
struct TreeState
{
    std::string title;
    std::vector<Node> nodes;
    double scale = 1.0;  // design pixels to the window's pixels
    bool hidden = false; // the native child is hidden: every node stays, none shows
};

// AccessKit's numeric ids for a window's string ids, assigned once and never
// reused while the window lives, so a request made against an older tree
// cannot land on a different node that took its number.
class NodeIds
{
public:
    static constexpr accesskit_node_id kWindow = 1;

    accesskit_node_id idFor (const std::string& name);
    std::optional<std::string> nameFor (accesskit_node_id id) const;

private:
    std::unordered_map<std::string, accesskit_node_id> byName;
    std::unordered_map<accesskit_node_id, std::string> byId;
    accesskit_node_id next = kWindow + 1;
};

// One node without its children. The caller owns it. A node that is not
// showing keeps its place in the tree with empty bounds.
accesskit_node* buildNode (const Node& node, bool showing = true);

struct BuiltNode
{
    accesskit_node_id id = 0;
    accesskit_node* node = nullptr;
};

struct BuiltTree
{
    std::vector<BuiltNode> nodes; // the window first; each owned by the caller
    accesskit_node_id focus = NodeIds::kWindow;
};

// Every node with its children, in the order the producer listed them; a node
// whose parent is not in the tree hangs from the window.
BuiltTree buildNodes (const TreeState& state, NodeIds& ids);

// A whole tree. Never null.
accesskit_tree_update* buildTreeUpdate (const TreeState& state, NodeIds& ids);
} // namespace duskstudio::a11y
