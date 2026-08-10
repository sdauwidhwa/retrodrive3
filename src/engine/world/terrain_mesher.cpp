#include "engine/world/terrain_mesher.hpp"
#include "engine/world/terrain_coord.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <unordered_set>

#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/ext/vector_int3.hpp>
#include <glm/geometric.hpp>

namespace {

// How many real-world meters one full texture tile represents, independent of which LOD/cell_size
// generated the face — see mesh_terrain_chunk's texcoord_of for why this must not be cell_size
// itself. A single uniform constant is a first-pass content choice (every terrain material tiles
// at the same physical scale); per-material tuning is a natural, easy follow-on once real texture
// content wants it, not an architecture change.
constexpr double k_texture_tile_meters{2.0};

// Cell-local unit-cube face basis (scaled by cell_size at use). Matches cpu_mesh::make_cube's
// convention: cross(u_axis, v_axis) = +normal, which is what makes the shared triangulation below
// come out CCW-from-outside for every face under this engine's VK_FRONT_FACE_COUNTER_CLOCKWISE +
// back-face-cull rasterization state — verified by hand against that table.
struct face_basis {
    glm::vec3  origin;
    glm::vec3  u_axis;
    glm::vec3  v_axis;
    glm::vec3  normal;
    glm::ivec3 neighbor_offset;
};

constexpr std::array<face_basis, 6> k_unit_faces{
    face_basis{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0},  {1, 0, 0} },  // +X
    face_basis{{0, 0, 0}, {0, 0, 1}, {0, 1, 0}, {-1, 0, 0}, {-1, 0, 0}}, // -X
    face_basis{{0, 1, 0}, {0, 0, 1}, {1, 0, 0}, {0, 1, 0},  {0, 1, 0} },  // +Y
    face_basis{{0, 0, 0}, {1, 0, 0}, {0, 0, 1}, {0, -1, 0}, {0, -1, 0}}, // -Y
    face_basis{{0, 0, 1}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1},  {0, 0, 1} },  // +Z
    face_basis{{0, 0, 0}, {0, 1, 0}, {1, 0, 0}, {0, 0, -1}, {0, 0, -1}}, // -Z
};

// Which two grid axes (0=x,1=y,2=z) vary across a face's n*n halo boundary layer, in ascending
// axis order — the convention terrain_world's neighbor-snapshot code must also follow when it
// builds a terrain_chunk_halo, since this is the only place that convention is defined.
constexpr std::array<std::array<int, 2>, 6> k_halo_axes{
    std::array{1, 2}, // +X face varies (y, z)
    std::array{1, 2}, // -X
    std::array{0, 2}, // +Y face varies (x, z)
    std::array{0, 2}, // -Y
    std::array{0, 1}, // +Z face varies (x, y)
    std::array{0, 1}, // -Z
};

auto axis_component(glm::ivec3 v, int axis) noexcept -> std::int32_t {
    return axis == 0 ? v.x : (axis == 1 ? v.y : v.z);
}

// Local to mask_parent_grid_for_resident_children: lets it check membership in
// resident_child_chunk_coords in O(1) rather than a linear scan per candidate, since a parent cell
// can in principle overlap many child chunks (see that function's own comment).
struct i64vec3_hash {
    auto operator()(const glm::i64vec3& v) const noexcept -> std::size_t {
        std::size_t seed = std::hash<std::int64_t>{}(v.x);
        const auto  combine = [&seed](std::int64_t value) noexcept {
            seed ^= std::hash<std::int64_t>{}(value) + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
        };
        combine(v.y);
        combine(v.z);
        return seed;
    }
};

// Boundary rule: same-level resident neighbor -> its real boundary cell; no halo data at all ->
// solid (never a hole). terrain_world meshes a chunk as soon as its own cells are ready rather than
// waiting on every same-level neighbor (see terrain_world::build_halo's own comment), so this
// "solid" default is a real, regularly-exercised behavior in production, not just test-only dead-
// code protection — a chunk with a not-yet-resident neighbor caps that face shut instead of leaving
// it open, and terrain_world::bump_same_level_neighbor_generation triggers a remesh to replace the
// cap with real data once that neighbor actually arrives. Solid was chosen over open specifically
// because a wrongly-closed face is a self-correcting, easy-to-miss extra wall, while a wrongly-open
// one is a hole into the void.
auto neighbor_material(const terrain_chunk_grid&      grid,
                       const terrain_layout_params&    layout,
                       terrain_lod                     lod,
                       const terrain_chunk_halo&        halo,
                       glm::ivec3                       local,
                       int                               face_index) noexcept -> terrain_material {
    const std::int32_t n        = layout.cells_per_chunk_axis;
    const glm::ivec3    neighbor = local + k_unit_faces[static_cast<std::size_t>(face_index)].neighbor_offset;

    if (neighbor.x >= 0 && neighbor.x < n && neighbor.y >= 0 && neighbor.y < n && neighbor.z >= 0 && neighbor.z < n)
        return grid.at(neighbor.x, neighbor.y, neighbor.z, n);

    const auto& halo_face = halo.faces[static_cast<std::size_t>(face_index)];
    if (halo_face) {
        const auto        axes = k_halo_axes[static_cast<std::size_t>(face_index)];
        const std::int32_t a    = axis_component(local, axes[0]);
        const std::int32_t b    = axis_component(local, axes[1]);
        return (*halo_face)[static_cast<std::size_t>(a) + static_cast<std::size_t>(n) * static_cast<std::size_t>(b)];
    }

    (void)lod; // unused now that there's no per-level fallback branch; kept for signature symmetry with the collision-geometry builder
    return terrain_material::stone;
}

} // namespace

auto terrain_face_neighbor_offset(int face_index) noexcept -> glm::i64vec3 {
    const glm::ivec3 offset = k_unit_faces[static_cast<std::size_t>(face_index)].neighbor_offset;
    return {offset.x, offset.y, offset.z};
}

auto terrain_face_varying_axes(int face_index) noexcept -> std::array<int, 2> {
    return k_halo_axes[static_cast<std::size_t>(face_index)];
}

auto terrain_halo_local_index(std::int32_t a, std::int32_t b, std::int32_t n) noexcept -> std::size_t {
    return static_cast<std::size_t>(a) + static_cast<std::size_t>(n) * static_cast<std::size_t>(b);
}

auto mesh_terrain_chunk(const terrain_chunk_grid&        grid,
                        const terrain_layout_params&      layout,
                        terrain_lod                       lod,
                        glm::dvec3                        chunk_world_origin,
                        const terrain_chunk_halo&          halo,
                        const terrain_material_bindings&   bindings) -> terrain_mesh_build_result {
    terrain_mesh_build_result result;
    const std::int32_t         n         = layout.cells_per_chunk_axis;
    const float                cell_size = static_cast<float>(layout.cell_size(lod));

    std::array<bool, k_terrain_material_count> used_material{};

    for (std::int32_t z = 0; z < n; ++z) {
        for (std::int32_t y = 0; y < n; ++y) {
            for (std::int32_t x = 0; x < n; ++x) {
                const terrain_material material = grid.at(x, y, z, n);
                if (material == terrain_material::air)
                    continue;

                const glm::vec3 cell_min{static_cast<float>(x) * cell_size, static_cast<float>(y) * cell_size, static_cast<float>(z) * cell_size};
                const std::uint16_t material_slot = bindings.by_material[static_cast<std::size_t>(material)].index;

                for (int face_index = 0; face_index < 6; ++face_index) {
                    if (neighbor_material(grid, layout, lod, halo, {x, y, z}, face_index) != terrain_material::air)
                        continue;

                    const face_basis& face   = k_unit_faces[static_cast<std::size_t>(face_index)];
                    const glm::vec3    origin = cell_min + face.origin * cell_size;
                    const glm::vec3    u_axis = face.u_axis * cell_size;
                    const glm::vec3    v_axis = face.v_axis * cell_size;
                    const glm::vec3    tangent = glm::normalize(u_axis);

                    const glm::vec3 v00 = origin;
                    const glm::vec3 v10 = origin + u_axis;
                    const glm::vec3 v11 = origin + u_axis + v_axis;
                    const glm::vec3 v01 = origin + v_axis;

                    // Chunk-local plane coordinates plus the world anchor's modulo-one tile phase
                    // keep texturing seamless across chunk boundaries without ever converting a
                    // huge absolute-world UV to float. Divided by a fixed real-world tile size
                    // (k_texture_tile_meters),
                    // not by cell_size: a cube face's physical size varies by LOD (a macro cell is
                    // 128x a detail cell), and the texture's own apparent "grain" should not — a
                    // photo meant to represent ~k_texture_tile_meters of real material should look
                    // that size on any face, large or small, tiling more times across a bigger face
                    // rather than being one giant stretched copy. This does mean a real (bounded)
                    // repeat count on large macro faces again — that's exactly what the mip chain +
                    // anisotropic filtering in gpu_texture.hpp exist to sample correctly, unlike the
                    // half-float G-buffer texcoord precision bug that used to make any nontrivial
                    // repeat count alias (see render_view_gpu.hpp's gbuffer_texcoord format note).
                    //
                    // texcoord.x/y are derived by projecting world position onto this face's own
                    // u_axis/v_axis (each exactly one signed unit axis) rather than a hand-picked
                    // world-axis pair: u_axis/v_axis is also what `tangent` below is derived from,
                    // and for half of the 6 faces (any face whose u_axis isn't world X or, for the
                    // ±X faces, world Y) a hand-picked pair silently disagreed with u_axis's actual
                    // direction — texcoord still formed a valid, fully-varying unit square in
                    // isolation, but the tangent fed to the shader's TBN basis no longer matched
                    // which world direction texcoord.x actually increased along. That mismatch was
                    // invisible for as long as every material used a flat (0,0,1) placeholder normal
                    // (tangent-space perturbation zero, so TBN orientation is moot) — it only became
                    // visible, as directionally-streaked lighting, once real generated normal maps
                    // (see generate_normal_map_from_albedo) gave the shader something non-flat to
                    // misapply. Projecting onto u_axis/v_axis directly makes the two structurally
                    // impossible to disagree, for every face, by construction.
                    const auto axis_select = [](glm::vec3 axis, glm::dvec3 world) noexcept -> double {
                        return axis.x != 0.0f ? world.x : (axis.y != 0.0f ? world.y : world.z);
                    };
                    const double tile = k_texture_tile_meters;
                    const auto tile_phase = [&](glm::vec3 axis) noexcept -> float {
                        const double world_tiles = axis_select(axis, chunk_world_origin) / tile;
                        double       phase       = std::fmod(world_tiles, 1.0);
                        if (phase < 0.0)
                            phase += 1.0;
                        return static_cast<float>(phase);
                    };
                    const float u_phase = tile_phase(face.u_axis);
                    const float v_phase = tile_phase(face.v_axis);
                    const auto texcoord_of = [&](const glm::vec3& local_position) noexcept -> glm::vec2 {
                        return {
                            static_cast<float>(axis_select(face.u_axis, glm::dvec3{local_position}) / tile) + u_phase,
                            static_cast<float>(axis_select(face.v_axis, glm::dvec3{local_position}) / tile) + v_phase,
                        };
                    };

                    const std::uint32_t base_index = static_cast<std::uint32_t>(result.vertices.size());
                    for (const glm::vec3& corner : {v00, v10, v11, v01}) {
                        result.vertices.push_back(primary_meshing_simple_vertex{
                            .position      = corner,
                            .normal        = face.normal,
                            .tangent       = glm::vec4{tangent, 1.0f},
                            .texcoord      = texcoord_of(corner),
                            .material_slot = material_slot,
                        });
                    }
                    result.indices.push_back(base_index + 0);
                    result.indices.push_back(base_index + 1);
                    result.indices.push_back(base_index + 2);
                    result.indices.push_back(base_index + 0);
                    result.indices.push_back(base_index + 2);
                    result.indices.push_back(base_index + 3);

                    used_material[static_cast<std::size_t>(material)] = true;
                }
            }
        }
    }

    for (std::size_t material_index = 1; material_index < k_terrain_material_count; ++material_index) {
        if (used_material[material_index])
            result.material_dependencies.push_back(bindings.by_material[material_index]);
    }
    return result;
}

auto build_terrain_collision_geometry(const terrain_chunk_grid&   grid,
                                      const terrain_layout_params& layout,
                                      terrain_lod                  lod,
                                      const terrain_chunk_halo&      halo) -> terrain_collision_geometry {
    terrain_collision_geometry result;
    const std::int32_t          n         = layout.cells_per_chunk_axis;
    const float                 cell_size = static_cast<float>(layout.cell_size(lod));

    for (std::int32_t z = 0; z < n; ++z) {
        for (std::int32_t y = 0; y < n; ++y) {
            for (std::int32_t x = 0; x < n; ++x) {
                if (grid.at(x, y, z, n) == terrain_material::air)
                    continue;

                const glm::vec3 cell_min{static_cast<float>(x) * cell_size, static_cast<float>(y) * cell_size, static_cast<float>(z) * cell_size};

                for (int face_index = 0; face_index < 6; ++face_index) {
                    if (neighbor_material(grid, layout, lod, halo, {x, y, z}, face_index) != terrain_material::air)
                        continue;

                    const face_basis& face   = k_unit_faces[static_cast<std::size_t>(face_index)];
                    const glm::vec3    origin = cell_min + face.origin * cell_size;
                    const glm::vec3    u_axis = face.u_axis * cell_size;
                    const glm::vec3    v_axis = face.v_axis * cell_size;

                    const std::uint32_t base_index = static_cast<std::uint32_t>(result.vertices.size());
                    result.vertices.push_back(origin);
                    result.vertices.push_back(origin + u_axis);
                    result.vertices.push_back(origin + u_axis + v_axis);
                    result.vertices.push_back(origin + v_axis);
                    result.indices.push_back(base_index + 0);
                    result.indices.push_back(base_index + 1);
                    result.indices.push_back(base_index + 2);
                    result.indices.push_back(base_index + 0);
                    result.indices.push_back(base_index + 2);
                    result.indices.push_back(base_index + 3);
                }
            }
        }
    }
    return result;
}

auto mask_parent_grid_for_resident_children(terrain_chunk_grid&              parent_grid,
                                            const terrain_layout_params&      layout,
                                            glm::i64vec3                      parent_chunk_coord,
                                            std::span<const glm::i64vec3>     resident_child_chunk_coords) -> void {
    if (resident_child_chunk_coords.empty())
        return;

    const std::int32_t n = layout.cells_per_chunk_axis;
    const std::int64_t r = layout.level_ratio;

    // A parent cell covers exactly r child cells per axis (by definition of level_ratio), so its
    // child-cell-index range is an exact integer computation with no float/floor rounding risk at
    // cell boundaries. When r <= n and r divides n evenly (always true today — level_ratio 4
    // divides cells_per_chunk_axis 32), that range always lands inside one child chunk; this still
    // walks every child chunk the range could touch rather than assuming a single one, so it stays
    // correct if r and n are ever retuned into the r > n regime the old 2-level macro/detail system
    // used — otherwise a resident child chunk covering an edge or corner of the parent cell, but
    // not its center, would fail to mask it, leaving parent and child geometry occupying the same
    // volume.
    const std::unordered_set<glm::i64vec3, i64vec3_hash> resident_set(resident_child_chunk_coords.begin(),
                                                                       resident_child_chunk_coords.end());

    for (std::int32_t z = 0; z < n; ++z) {
        for (std::int32_t y = 0; y < n; ++y) {
            for (std::int32_t x = 0; x < n; ++x) {
                if (parent_grid.at(x, y, z, n) == terrain_material::air)
                    continue;

                const glm::i64vec3 child_cell_index_min{
                    (parent_chunk_coord.x * n + x) * r,
                    (parent_chunk_coord.y * n + y) * r,
                    (parent_chunk_coord.z * n + z) * r,
                };
                const glm::i64vec3 child_cell_index_max{
                    child_cell_index_min.x + r - 1,
                    child_cell_index_min.y + r - 1,
                    child_cell_index_min.z + r - 1,
                };
                const glm::i64vec3 child_chunk_min = terrain_coord::chunk_coord_of_cell_index(child_cell_index_min, n);
                const glm::i64vec3 child_chunk_max = terrain_coord::chunk_coord_of_cell_index(child_cell_index_max, n);

                bool masked{false};
                for (std::int64_t cz = child_chunk_min.z; !masked && cz <= child_chunk_max.z; ++cz) {
                    for (std::int64_t cy = child_chunk_min.y; !masked && cy <= child_chunk_max.y; ++cy) {
                        for (std::int64_t cx = child_chunk_min.x; !masked && cx <= child_chunk_max.x; ++cx) {
                            if (resident_set.contains(glm::i64vec3{cx, cy, cz})) {
                                parent_grid.at(x, y, z, n) = terrain_material::air;
                                masked                       = true;
                            }
                        }
                    }
                }
            }
        }
    }
}
