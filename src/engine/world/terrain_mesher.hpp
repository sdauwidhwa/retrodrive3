#pragma once

#include "engine/graphics/pipeline_primary/mesh_simple.hpp"
#include "engine/physics/physics_world.hpp"
#include "engine/world/terrain_types.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <glm/ext/vector_double3.hpp>
#include <glm/ext/vector_int3_sized.hpp>

// One boundary layer (n*n materials) per one of the 6 faces of a chunk, order {+x,-x,+y,-y,+z,-z}.
// nullopt for a face means no same-level neighbor snapshot was available for it yet — a chunk
// meshes as soon as its own cells are ready rather than waiting on every neighbor (see
// terrain_world::build_halo), so this is a real, regularly-hit case: the mesher treats a missing
// face as solid (caps it shut) rather than leaving a hole, and terrain_world triggers a remesh to
// replace the cap with real data once that neighbor actually arrives.
struct terrain_chunk_halo {
    std::array<std::optional<std::vector<terrain_material>>, 6> faces;
};

// The face-order/axis convention terrain_chunk_halo::faces uses, exposed so terrain_world can build
// a halo from resident same-level neighbor chunks without duplicating this table.
auto terrain_face_neighbor_offset(int face_index) noexcept -> glm::i64vec3;
auto terrain_face_varying_axes(int face_index) noexcept -> std::array<int, 2>;
auto terrain_halo_local_index(std::int32_t a, std::int32_t b, std::int32_t n) noexcept -> std::size_t;

struct terrain_mesh_build_result {
    std::vector<primary_meshing_simple_vertex> vertices;
    std::vector<std::uint32_t>                 indices;
    std::vector<handle_primary_pbr_material>   material_dependencies; // deduplicated, only materials actually used
};

// Naive per-face culling: one duplicated quad per exposed solid/air boundary, no vertex welding —
// every face's 4 vertices are unique to it, which trivially satisfies validate_primary_mesh_cpu's
// per-triangle material-agreement rule (a face never shares a vertex with a differently-materialed
// neighbor). Greedy meshing is a valid later optimization on top of this same face list, not
// required for v1.
auto mesh_terrain_chunk(const terrain_chunk_grid&        grid,
                        const terrain_layout_params&      layout,
                        terrain_lod                       lod,
                        glm::dvec3                        chunk_world_origin,
                        const terrain_chunk_halo&          halo,
                        const terrain_material_bindings&   bindings) -> terrain_mesh_build_result;

// Chunk-local vertices, matching static_triangle_mesh_collision_desc's own contract ("chunk-local
// float vertices but an absolute double-precision placement" — see physics_world.hpp). Returned by
// value rather than as a desc directly, since a desc only holds non-owning spans: the caller builds
// this, then constructs a static_triangle_mesh_collision_desc pointing at its vectors and passes it
// to physics_world::prepare_static_triangle_mesh_collision in the same scope (which copies
// synchronously), never letting the desc's spans outlive this owning struct.
struct terrain_collision_geometry {
    std::vector<glm::vec3>     vertices;
    std::vector<std::uint32_t> indices;
};

// Shares the same face-walk/halo-fallback logic as mesh_terrain_chunk (positions/indices only, no
// material/tangent/texcoord) — terrain never runs two independent meshers.
auto build_terrain_collision_geometry(const terrain_chunk_grid&   grid,
                                      const terrain_layout_params& layout,
                                      terrain_lod                  lod,
                                      const terrain_chunk_halo&    halo) -> terrain_collision_geometry;

// A resident, generated child-level chunk covers the same physical space as some block of parent
// cells within the covering parent chunk (level_ratio <= cells_per_chunk_axis means this is always
// exactly one child chunk per parent cell — see terrain_layout_params's own comment — but the check
// still walks every parent cell independently rather than assuming a single fixed child, so it
// stays correct even if that relationship is ever retuned the other way). Meshing those same
// parent cells too would double-cover the same physical space — this masks (sets to air, in a
// caller-owned copy of the parent grid, never the resident original) every parent cell any of
// resident_child_chunk_coords covers, so a parent-level mesh never overlaps a child-level mesh
// occupying the same volume. A caller with no nearby resident child chunks can pass an empty span;
// this is then a no-op scan, not a behavior change, so it is always safe to call unconditionally.
auto mask_parent_grid_for_resident_children(terrain_chunk_grid&              parent_grid,
                                            const terrain_layout_params&      layout,
                                            glm::i64vec3                      parent_chunk_coord,
                                            std::span<const glm::i64vec3>     resident_child_chunk_coords) -> void;
