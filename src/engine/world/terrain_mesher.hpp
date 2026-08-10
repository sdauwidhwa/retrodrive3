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
// nullopt for a face means no same-level neighbor snapshot was supplied. terrain_world does not
// submit production meshes until all six faces are ready; direct callers get a closed boundary
// face for nullopt rather than a silently suppressed face/hole.
//
// edges/corners are the analogous diagonal-neighbor snapshots mesh_terrain_chunk_marching_cubes's
// corner-sample grid needs (see wz_solid_point's own comment): a cell right at an actual chunk
// edge or corner needs occupancy from a same-level neighbor that sits diagonally adjacent, not
// reachable via any single face. edges holds one n-length line (varying along whichever single
// axis isn't part of that edge) per one of the 12 cube edges; corners holds a single material per
// one of the 8 cube corners. Both are optional for the same reason faces is: not every caller
// needs or can supply them — mesh_terrain_chunk (the cube mesher) never reads either, since its
// own neighbor_material only ever needs a single-face lookup.
struct terrain_chunk_halo {
    std::array<std::optional<std::vector<terrain_material>>, 6>  faces;
    std::array<std::optional<std::vector<terrain_material>>, 12> edges;
    std::array<std::optional<terrain_material>, 8>                 corners;
};

// The face-order/axis convention terrain_chunk_halo::faces uses, exposed so terrain_world can build
// a halo from resident same-level neighbor chunks without duplicating this table.
auto terrain_face_neighbor_offset(int face_index) noexcept -> glm::i64vec3;
auto terrain_face_varying_axes(int face_index) noexcept -> std::array<int, 2>;
auto terrain_halo_local_index(std::int32_t a, std::int32_t b, std::int32_t n) noexcept -> std::size_t;

// Same purpose as the face-convention functions above, for terrain_chunk_halo::edges/corners.
// terrain_edge_neighbor_offset's result always has exactly one zero component (the axis
// terrain_edge_varying_axis names); terrain_corner_neighbor_offset's result never has a zero
// component.
auto terrain_edge_neighbor_offset(int edge_index) noexcept -> glm::i64vec3;
auto terrain_edge_varying_axis(int edge_index) noexcept -> int;
auto terrain_corner_neighbor_offset(int corner_index) noexcept -> glm::i64vec3;

struct terrain_mesh_build_result {
    std::vector<primary_meshing_simple_vertex> vertices;
    std::vector<std::uint32_t>                 indices;
    std::vector<handle_primary_pbr_material>   material_dependencies; // deduplicated, only materials actually used
};

// Deterministic, maximally-distinct color per LOD level for terrain_albedo_debug_mode::lod_level —
// a golden-angle hue rotation (works for any level_count without needing to know it, unlike
// dividing 360 degrees by a fixed count) at full saturation/value, so adjacent levels are always
// clearly distinguishable by eye. Shared by both meshers below.
auto terrain_lod_debug_color(terrain_lod lod) noexcept -> std::array<std::uint8_t, 4>;

// Naive per-face culling: one duplicated quad per exposed solid/air boundary, no vertex welding —
// every face's 4 vertices are unique to it, which trivially satisfies validate_primary_mesh_cpu's
// per-triangle material-agreement rule (a face never shares a vertex with a differently-materialed
// neighbor). Greedy meshing is a valid later optimization on top of this same face list, not
// required for v1. albedo_debug_mode defaults to preserving today's look exactly (real material,
// white tint) — see terrain_lod_debug_color.
auto mesh_terrain_chunk(const terrain_chunk_grid&        grid,
                        const terrain_layout_params&      layout,
                        terrain_lod                       lod,
                        glm::dvec3                        chunk_world_origin,
                        const terrain_chunk_halo&          halo,
                        const terrain_material_bindings&   bindings,
                        terrain_albedo_debug_mode          albedo_debug_mode = terrain_albedo_debug_mode::none) -> terrain_mesh_build_result;

// Smooth alternative to mesh_terrain_chunk's blocky per-cell cubes, for the same
// terrain_chunk_grid/halo inputs. Implemented as Naive Surface Nets (one averaged vertex per
// "active" — mixed solid/air — cell, connected by a quad wherever a shared grid edge crosses the
// solid/air boundary) rather than textbook Marching Cubes' ~256-case triangle table: given the
// input is a *binary* occupancy field (not a continuous SDF), Surface Nets produces the same
// smooth, rounded look from the same data with far less code and no large hand-transcribed lookup
// table to get subtly wrong in a way that would only show up as an unverified rendering artifact.
// Two known, deliberately out-of-scope limitations (both purely cosmetic, never a hole in the
// *cube* mesher's own output, and never a collision-correctness issue — collision always uses the
// cube geometry regardless of mesher_kind):
//   - No shared vertex *buffer* across chunks (each chunk uploads its own independent mesh), but
//     boundaries are still seamless: each chunk meshes one cell past both its max boundary
//     (already true regardless) and, using the halo's -X/-Y/-Z faces, its *min* boundary too —
//     see wz_solid_point's own comment. Two neighboring chunks then each independently compute an
//     exactly-matching world-space vertex for every cell straddling their shared face (same
//     underlying halo data, read from opposite sides), so the boundary is redundantly double-
//     meshed rather than left as a gap. The one residual seam this doesn't reach: cells at an
//     actual chunk *edge or corner* (two or three axes at the boundary simultaneously) still fall
//     back to treating the unreachable diagonal-neighbor corner as air (terrain_chunk_halo only
//     carries face, not edge/corner, snapshots) — a much smaller-scale, rarely-visible imperfection
//     than the full-face gap this replaced.
//   - Single dominant material for the whole chunk (the most common non-air material), not
//     per-cell: smoothly-shared vertices and per-triangle categorical materials (see
//     validate_primary_mesh_cpu) are otherwise in direct tension. Coarser LOD levels — where this
//     mesher is most likely to actually be used — already show less material detail anyway.
auto mesh_terrain_chunk_marching_cubes(const terrain_chunk_grid&      grid,
                                       const terrain_layout_params&    layout,
                                       terrain_lod                     lod,
                                       glm::dvec3                      chunk_world_origin,
                                       const terrain_chunk_halo&        halo,
                                       const terrain_material_bindings& bindings,
                                       terrain_albedo_debug_mode        albedo_debug_mode = terrain_albedo_debug_mode::none) -> terrain_mesh_build_result;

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
