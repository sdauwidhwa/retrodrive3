#pragma once

#include "gameplay/game_state.hpp"

class cpu_mesh;

namespace terrain_render {

struct terrain_transition_source {
    terrain_system::chunk_id id;
    terrain_system::chunk    snapshot;
    // Direction from the owning chunk to this touching neighbor. Zero axes span the contact;
    // non-zero axes identify whether it is a face, edge, or corner constraint.
    std::array<int8_t, 3>    contact_direction{};
};

// A chunk owns all 33^3 signed lattice samples needed for its 32^3 cells. At a fine/coarse LOD
// boundary, the fine mesh borrows the canonical coarsest touching field. Face constraints close
// the surface, while edge/corner constraints make every incident chunk choose the same scalar at
// junctions where several LODs meet. No geometry crosses the owning chunk boundary.
struct terrain_mesh_input {
    terrain_system::chunk_id               self_id{};
    terrain_system::chunk                  self;
    std::vector<terrain_transition_source> coarse_boundary_sources;
};

[[nodiscard]] auto build_terrain_mesh(const terrain_mesh_input& input, int lod) -> cpu_mesh;
auto               run_debug_self_check(uint64_t seed) -> void;

} // namespace terrain_render
