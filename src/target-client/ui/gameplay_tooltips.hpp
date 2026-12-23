#pragma once

#include "gameplay/client_state.hpp"
#include "ui/dom_tooltip_host.hpp"

// The stack's record, mass, volume and modules, and what its inventories hold, each held stack
// with a tooltip of its own. The pointer shares ownership of whatever holds the stack.
auto item_stack_tooltip(std::shared_ptr<const item_stack> p_stack) -> dom_tooltip_build;
auto world_object_tooltip(const client_state& client, const hovered_world_object& object) -> dom_tooltip_source;
