#pragma once

#include "core/handle_pool.hpp"
#include "graphics/render_common.hpp"
#include "physics/physics_world.hpp"
#include "world/terrain_edit.hpp"
#include "world/terrain_topology.hpp"
#include "world/terrain_types.hpp"

#include <cstdint>
#include <unordered_map>
#include <vector>

// cells_pending: no grid data yet, no generation job in flight (may still hold a durable edit_log
// if this chunk is a macro chunk that only exists to record edits ahead of its own generation).
// cells_generating: a Stage-A generation job has been submitted, not yet drained. cells_ready:
// grid populated (procedural + edit_log replayed), no mesh job in flight. mesh_generating: a
// Stage-B mesh-build job has been submitted, not yet drained. mesh_ready: the live
// render_object/collider reflect mesh_generation == cell_generation.
enum class terrain_chunk_stage : std::uint8_t { cells_pending,
                                                cells_generating,
                                                cells_ready,
                                                mesh_generating,
                                                mesh_ready };

// Populated for every level except the leaf (level 0) — exactly the inputs refine_topology_depth
// needs to add one more cascade step without re-deriving a coarser noise term. Same N^3
// layout/indexing as terrain_chunk_grid (see terrain_chunk_grid::flat_index); left empty at the
// leaf, which has no finer children to serve. See topology_depth_field_entry's own comment for why
// this is a compact float entry, not the full double-precision topology_depth.
struct terrain_depth_field {
    std::vector<terrain_topology::topology_depth_field_entry> cells;
};

struct terrain_chunk {
    terrain_chunk_coord coord;
    terrain_chunk_stage stage{terrain_chunk_stage::cells_pending};
    terrain_chunk_grid  grid;
    terrain_depth_field depth_field;
    std::uint64_t       cell_generation{0}; // bumped on regeneration, a direct edit patch, or a
                                            // macro chunk's detail-coverage mask changing
    std::uint64_t       mesh_generation{0}; // which cell_generation the live mesh/collider reflect

    // update_streaming() (headless-safe, no renderer/render_scene access) can only decide whether a
    // chunk should keep existing; actual GPU-side teardown for a no-longer-desired chunk happens in
    // pump_ready_chunks/pump_ready_colliders, which do have that access. The coarsest level is
    // never evicted regardless of this flag. Scoped to the *padded* (radius+1) generation set — see
    // wz_render_desired below for the stricter, unpadded set that actually gates meshing.
    bool wz_desired{true};

    // The unpadded (true) per-level render radius — a chunk can sit inside the padded generation
    // radius (wz_desired) purely to give its inward same-level neighbor real data to mesh against,
    // without itself ever being meshed. Checked uniformly across every level, including the
    // coarsest — see terrain_world::pump_ready_chunks's mesh-submission eligibility.
    bool wz_render_desired{true};

    // True once this render-desired chunk has committed a current mesh result and therefore owns
    // its LOD footprint. This is deliberately independent of render_object: an empty mesh is a
    // valid near-LOD answer (air), and a chunk whose own geometry is fully masked by finer
    // descendants must continue suppressing coarser ancestors. Padding-only chunks never commit
    // coverage because they are never meshed.
    bool wz_coverage_committed{false};

    handle_rendered_object_primary        render_object;
    async_upload_ticket                   mesh_upload_ticket;
    handle_static_triangle_mesh_collision collider; // leaf-level only

    // The coarsest level's chunks only — the one durable record. Every other level leaves both
    // empty; their edits are owned by the covering coarsest-level chunk (see
    // terrain_world::record_edit) and reapplied by replaying that chunk's log whenever any level's
    // chunk regenerates.
    std::vector<terrain_edit_record>                   edit_log;
    std::unordered_map<std::int64_t, terrain_material> durable_override; // local flat coarsest-level-cell index -> material
};
