#pragma once

#include "gameplay/game_state.hpp"

#include <functional>
#include <span>

namespace terrain_system {

// Adds id and every ancestor through LOD15. If multiple descendants reach the same ancestor, its
// distance is the minimum of theirs so scheduling continues to favor the nearest branch.
auto merge_ancestor_path(chunk_distance_map& cover, chunk_id id, double distance) -> void;

[[nodiscard]] auto make_ancestor_closure(const chunk_distance_map& cover) -> chunk_distance_map;
[[nodiscard]] auto make_ancestor_set(const chunk_distance_map& cover) -> chunk_id_set;
[[nodiscard]] auto contains_ancestor(const chunk_distance_map& cover, chunk_id id) -> bool;

// Chooses a gap-free ready cover. Descendants replace a parent only when every requested child
// subtree can cover it; otherwise the tentative descendants are rolled back and the ready parent
// remains. The vector-backed recursion makes rollback a resize instead of rescanning an
// unordered_map for overlapping descendants.
[[nodiscard]] auto select_ready_cover(std::span<const chunk_id>            roots,
                                      const chunk_distance_map&            desired,
                                      const chunk_distance_map&            requested,
                                      const std::function<bool(chunk_id)>& is_ready)
    -> chunk_distance_map;

} // namespace terrain_system
