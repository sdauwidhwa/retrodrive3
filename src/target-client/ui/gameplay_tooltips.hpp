#pragma once

#include "ui/dom_tooltip_host.hpp"
#include "ui/inspector_content.hpp"

// The square standing for an item of the category, in lists of items.
auto category_color(item_category category) -> glm::vec4;

// Hover tooltips are the light inspector: the object's title and the rows pinned for its kind in the
// inspector window. A stack's tooltip holds a shared pointer to whatever holds the stack.
auto item_stack_tooltip(std::shared_ptr<const item_stack> p_stack, inspector_shared_state& shared) -> dom_tooltip_build;
auto world_object_tooltip(const client_state& client, uint64_t terrain_seed, const hovered_world_object& object, inspector_shared_state& shared) -> dom_tooltip_source;
// The node shows the stack's tooltip, and the inspect action on it opens the inspector.
auto show_item_stack(dom_tree& tree, handle_dom_node node, std::shared_ptr<const item_stack> p_stack, inspector_shared_state& shared) -> void;
