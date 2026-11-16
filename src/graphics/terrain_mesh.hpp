#pragma once

#include "gameplay/terrain.hpp"

class cpu_mesh;

namespace terrain_render {

enum class terrain_mesh_algorithm : uint8_t {
    // Blocky/voxel mesher: one axis-aligned quad per exposed cell face, built entirely from the
    // chunk's own data. No neighbor is ever consulted, so a boundary can never crack or gap --
    // adjacent chunks of differing LOD show a step, never a hole.
    cubic,
    // Smooth marching-tetrahedra mesher: interpolates the signed-distance field into a continuous
    // surface. At a mixed-LOD boundary the fine mesh must sample the coarsest touching neighbor's
    // field so both sides agree on the zero crossing -- see smooth_boundary_neighbor below.
    smooth,
};

// A coarser chunk touching self_id's boundary, supplied so the smooth mesher can shape its own
// edge to match. Direction is measured from self_id toward this neighbor: zero axes span the
// contact (a face), one zero axis is an edge, none is a corner. This chunk never reads any other
// chunk's data on its own -- every neighbor it needs is handed to it explicitly here, so the mesh
// this produces is a pure function of its inputs and safe to build on a worker thread.
struct smooth_boundary_neighbor {
    terrain_system::chunk_id id;
    terrain_system::chunk    snapshot;
    std::array<int8_t, 3>    contact_direction{};
};

// A chunk owns all (N+1)^3 signed lattice samples needed for its N^3 cells. boundary_neighbors is
// only meaningful for terrain_mesh_algorithm::smooth (the cubic mesher ignores it); it must list
// the exact coarser neighbors this chunk's owner intends to be visible when this mesh commits --
// see terrain_render_manager's revision/dependency commit design for why that matters.
struct terrain_mesh_input {
    terrain_system::chunk_id              self_id{};
    terrain_system::chunk                 self;
    std::vector<smooth_boundary_neighbor> boundary_neighbors;
};

[[nodiscard]] auto build_terrain_mesh(const terrain_mesh_input& input, int lod, terrain_mesh_algorithm algorithm)
    -> cpu_mesh;
auto run_debug_self_check(uint64_t seed) -> void;
// Repeats CPU meshing of fixed procedural snapshots; generation and Vulkan are excluded from timing.
auto run_mesh_benchmark(uint64_t seed) -> void;

} // namespace terrain_render
