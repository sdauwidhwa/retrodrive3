#include "world/terrain_mesher.hpp"
#include "world/terrain_coord.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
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
    face_basis{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 0},  {1, 0, 0} }, // +X
    face_basis{{0, 0, 0}, {0, 0, 1}, {0, 1, 0}, {-1, 0, 0}, {-1, 0, 0}}, // -X
    face_basis{{0, 1, 0}, {0, 0, 1}, {1, 0, 0}, {0, 1, 0},  {0, 1, 0} }, // +Y
    face_basis{{0, 0, 0}, {1, 0, 0}, {0, 0, 1}, {0, -1, 0}, {0, -1, 0}}, // -Y
    face_basis{{0, 0, 1}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1},  {0, 0, 1} }, // +Z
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

// The 12 cube edges, grouped by which axis-pair they combine (XY, XZ, YZ — matching the 3 groups
// of 4 below) and hence which single axis (2, 1, 0 respectively) varies along that edge; see
// terrain_edge_neighbor_offset/terrain_edge_varying_axis.
constexpr std::array<glm::ivec3, 12> k_edge_offsets{
    glm::ivec3{1,  1,  0 },
    glm::ivec3{1,  -1, 0 },
    glm::ivec3{-1, 1,  0 },
    glm::ivec3{-1, -1, 0 }, // XY pairs, Z varies
    glm::ivec3{1,  0,  1 },
    glm::ivec3{1,  0,  -1},
    glm::ivec3{-1, 0,  1 },
    glm::ivec3{-1, 0,  -1}, // XZ pairs, Y varies
    glm::ivec3{0,  1,  1 },
    glm::ivec3{0,  1,  -1},
    glm::ivec3{0,  -1, 1 },
    glm::ivec3{0,  -1, -1}, // YZ pairs, X varies
};
constexpr std::array<int, 12> k_edge_varying_axis{2, 2, 2, 2, 1, 1, 1, 1, 0, 0, 0, 0};

// The 8 cube corners — see terrain_corner_neighbor_offset.
constexpr std::array<glm::ivec3, 8> k_corner_offsets{
    glm::ivec3{1,  1,  1 },
    glm::ivec3{1,  1,  -1},
    glm::ivec3{1,  -1, 1 },
    glm::ivec3{1,  -1, -1},
    glm::ivec3{-1, 1,  1 },
    glm::ivec3{-1, 1,  -1},
    glm::ivec3{-1, -1, 1 },
    glm::ivec3{-1, -1, -1},
};

// Local to mask_parent_grid_for_resident_children: lets it check membership in
// resident_child_chunk_coords in O(1) rather than a linear scan per candidate, since a parent cell
// can in principle overlap many child chunks (see that function's own comment).
struct i64vec3_hash {
    auto operator()(const glm::i64vec3& v) const noexcept -> std::size_t {
        std::size_t seed    = std::hash<std::int64_t>{}(v.x);
        const auto  combine = [&seed](std::int64_t value) noexcept {
            seed ^= std::hash<std::int64_t>{}(value) + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
        };
        combine(v.y);
        combine(v.z);
        return seed;
    }
};

// Boundary rule: same-level resident neighbor -> its real boundary cell. Production terrain_world
// waits for all six real halo snapshots before submitting a mesh, so missing data is not a normal,
// scheduling-dependent rendering mode. Treat a missing halo as air only as a fail-closed contract
// for direct callers: it emits the chunk boundary face, making an isolated generated mesh closed
// instead of silently suppressing a face and exposing a hole.
auto neighbor_material(const terrain_chunk_grid&    grid,
                       const terrain_layout_params& layout,
                       terrain_lod                  lod,
                       const terrain_chunk_halo&    halo,
                       glm::ivec3                   local,
                       int                          face_index) noexcept -> terrain_material {
    const std::int32_t n        = layout.cells_per_chunk_axis;
    const glm::ivec3   neighbor = local + k_unit_faces[static_cast<std::size_t>(face_index)].neighbor_offset;

    if (neighbor.x >= 0 && neighbor.x < n && neighbor.y >= 0 && neighbor.y < n && neighbor.z >= 0 && neighbor.z < n)
        return grid.at(neighbor.x, neighbor.y, neighbor.z, n);

    const auto& halo_face = halo.faces[static_cast<std::size_t>(face_index)];
    if (halo_face) {
        const auto         axes = k_halo_axes[static_cast<std::size_t>(face_index)];
        const std::int32_t a    = axis_component(local, axes[0]);
        const std::int32_t b    = axis_component(local, axes[1]);
        return (*halo_face)[static_cast<std::size_t>(a) + static_cast<std::size_t>(n) * static_cast<std::size_t>(b)];
    }

    (void)lod; // kept for signature symmetry with the collision-geometry builder
    return terrain_material::air;
}

// Surface Nets' corner-sample grid needs solid/air occupancy at grid points -1..n inclusive along
// each axis (one more on *both* sides of cells_per_chunk_axis) — index n or -1 along a *single*
// axis reads that face's halo boundary layer (same data neighbor_material above already uses,
// just addressed by point instead of by cell-plus-face-offset); out of range on two or three axes
// at once would need a diagonal (edge/corner) neighbor chunk terrain_chunk_halo does not carry, so
// that case is treated as air — see mesh_terrain_chunk_marching_cubes's own comment for why this
// is an accepted, bounded limitation rather than a hole in the underlying data. Reaching one cell
// past *both* the max boundary (already true before) and now the min boundary too is what lets
// two neighboring chunks' independently-computed boundary vertices land on the exact same
// world-space position (see that function's own comment on why that closes the seam instead of
// just moving it) — a chunk's own max-boundary cells never needed this, only the min ones did.
auto wz_solid_point(const terrain_chunk_grid& grid, const terrain_layout_params& layout, const terrain_chunk_halo& halo, std::int32_t x, std::int32_t y, std::int32_t z) noexcept -> bool {
    const std::int32_t n         = layout.cells_per_chunk_axis;
    const bool         wz_out_x  = x < 0 || x >= n;
    const bool         wz_out_y  = y < 0 || y >= n;
    const bool         wz_out_z  = z < 0 || z >= n;
    const int          out_count = (wz_out_x ? 1 : 0) + (wz_out_y ? 1 : 0) + (wz_out_z ? 1 : 0);

    if (out_count == 0)
        return grid.at(x, y, z, n) != terrain_material::air;

    // Signed per-axis direction (-1, 0, +1) of how far out of range this point is — 0 for an
    // axis already inside [0, n), matching k_edge_offsets/k_corner_offsets's own convention.
    const auto       sign_of = [n](std::int32_t v) noexcept -> std::int32_t { return v < 0 ? -1 : (v >= n ? 1 : 0); };
    const glm::ivec3 sign_offset{sign_of(x), sign_of(y), sign_of(z)};

    if (out_count == 2) {
        for (std::size_t edge_index = 0; edge_index < k_edge_offsets.size(); ++edge_index) {
            if (k_edge_offsets[edge_index] != sign_offset)
                continue;
            const auto& halo_edge = halo.edges[edge_index];
            if (!halo_edge)
                return false; // no same-level diagonal neighbor snapshot — fail-closed to air
            const int          varying_axis = k_edge_varying_axis[edge_index];
            const std::int32_t index        = axis_component(glm::ivec3{x, y, z}, varying_axis);
            return (*halo_edge)[static_cast<std::size_t>(index)] != terrain_material::air;
        }
        return false; // unreachable: every out_count==2 sign combination has a matching edge entry
    }
    if (out_count == 3) {
        for (std::size_t corner_index = 0; corner_index < k_corner_offsets.size(); ++corner_index) {
            if (k_corner_offsets[corner_index] != sign_offset)
                continue;
            const std::optional<terrain_material>& halo_corner = halo.corners[corner_index];
            return halo_corner.has_value() && *halo_corner != terrain_material::air;
        }
        return false; // unreachable: every out_count==3 sign combination has a matching corner entry
    }

    // Face index/halo-axis pair per terrain_mesher.hpp's {+X,-X,+Y,-Y,+Z,-Z} convention — the
    // out-of-range axis picks which pair of faces is relevant, and its sign (< 0 vs >= n) picks
    // which of that pair. The two in-range axes carry straight through as the halo's own (a, b)
    // regardless of which face it is, since terrain_face_varying_axes is the same for a +/- pair.
    int          face_index{};
    std::int32_t a{};
    std::int32_t b{};
    if (wz_out_x) {
        face_index = x < 0 ? 1 : 0; // -X or +X, halo axes (y, z)
        a          = y;
        b          = z;
    } else if (wz_out_y) {
        face_index = y < 0 ? 3 : 2; // -Y or +Y, halo axes (x, z)
        a          = x;
        b          = z;
    } else {
        face_index = z < 0 ? 5 : 4; // -Z or +Z, halo axes (x, y)
        a          = x;
        b          = y;
    }

    const auto& halo_face = halo.faces[static_cast<std::size_t>(face_index)];
    if (!halo_face)
        return false; // no same-level neighbor snapshot — fail-closed to air, matching neighbor_material's own contract
    return (*halo_face)[terrain_halo_local_index(a, b, n)] != terrain_material::air;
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

auto terrain_edge_neighbor_offset(int edge_index) noexcept -> glm::i64vec3 {
    const glm::ivec3 offset = k_edge_offsets[static_cast<std::size_t>(edge_index)];
    return {offset.x, offset.y, offset.z};
}

auto terrain_edge_varying_axis(int edge_index) noexcept -> int {
    return k_edge_varying_axis[static_cast<std::size_t>(edge_index)];
}

auto terrain_corner_neighbor_offset(int corner_index) noexcept -> glm::i64vec3 {
    const glm::ivec3 offset = k_corner_offsets[static_cast<std::size_t>(corner_index)];
    return {offset.x, offset.y, offset.z};
}

auto terrain_lod_debug_color(terrain_lod lod) noexcept -> std::array<std::uint8_t, 4> {
    constexpr float k_golden_angle_degrees{137.50776f};
    constexpr float k_saturation{0.85f};
    constexpr float k_value{1.0f};

    const float hue     = std::fmod(static_cast<float>(lod) * k_golden_angle_degrees, 360.0f);
    const float chroma  = k_value * k_saturation;
    const float h_prime = hue / 60.0f;
    const float x       = chroma * (1.0f - std::abs(std::fmod(h_prime, 2.0f) - 1.0f));
    const float m       = k_value - chroma;

    float r{0.0f}, g{0.0f}, b{0.0f};
    if (h_prime < 1.0f) {
        r = chroma;
        g = x;
    } else if (h_prime < 2.0f) {
        r = x;
        g = chroma;
    } else if (h_prime < 3.0f) {
        g = chroma;
        b = x;
    } else if (h_prime < 4.0f) {
        g = x;
        b = chroma;
    } else if (h_prime < 5.0f) {
        r = x;
        b = chroma;
    } else {
        r = chroma;
        b = x;
    }

    const auto to_u8 = [&](float channel) noexcept -> std::uint8_t {
        return static_cast<std::uint8_t>(std::clamp((channel + m) * 255.0f, 0.0f, 255.0f));
    };
    return {to_u8(r), to_u8(g), to_u8(b), 255};
}

auto mesh_terrain_chunk(const terrain_chunk_grid&        grid,
                        const terrain_layout_params&     layout,
                        terrain_lod                      lod,
                        glm::dvec3                       chunk_world_origin,
                        const terrain_chunk_halo&        halo,
                        const terrain_material_bindings& bindings,
                        terrain_albedo_debug_mode        albedo_debug_mode) -> terrain_mesh_build_result {
    terrain_mesh_build_result         result;
    const std::array<std::uint8_t, 4> tint =
        albedo_debug_mode == terrain_albedo_debug_mode::lod_level ? terrain_lod_debug_color(lod) : std::array<std::uint8_t, 4>{255, 255, 255, 255};
    const std::int32_t n         = layout.cells_per_chunk_axis;
    const float        cell_size = static_cast<float>(layout.cell_size(lod));

    std::array<bool, k_terrain_material_count> used_material{};

    for (std::int32_t z = 0; z < n; ++z) {
        for (std::int32_t y = 0; y < n; ++y) {
            for (std::int32_t x = 0; x < n; ++x) {
                const terrain_material material = grid.at(x, y, z, n);
                if (material == terrain_material::air)
                    continue;

                const glm::vec3     cell_min{static_cast<float>(x) * cell_size, static_cast<float>(y) * cell_size, static_cast<float>(z) * cell_size};
                const std::uint16_t material_slot = bindings.by_material[static_cast<std::size_t>(material)].index;

                for (int face_index = 0; face_index < 6; ++face_index) {
                    if (neighbor_material(grid, layout, lod, halo, {x, y, z}, face_index) != terrain_material::air)
                        continue;

                    const face_basis& face    = k_unit_faces[static_cast<std::size_t>(face_index)];
                    const glm::vec3   origin  = cell_min + face.origin * cell_size;
                    const glm::vec3   u_axis  = face.u_axis * cell_size;
                    const glm::vec3   v_axis  = face.v_axis * cell_size;
                    const glm::vec3   tangent = glm::normalize(u_axis);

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
                    const double tile       = k_texture_tile_meters;
                    const auto   tile_phase = [&](glm::vec3 axis) noexcept -> float {
                        const double world_tiles = axis_select(axis, chunk_world_origin) / tile;
                        double       phase       = std::fmod(world_tiles, 1.0);
                        if (phase < 0.0)
                            phase += 1.0;
                        return static_cast<float>(phase);
                    };
                    const float u_phase     = tile_phase(face.u_axis);
                    const float v_phase     = tile_phase(face.v_axis);
                    const auto  texcoord_of = [&](const glm::vec3& local_position) noexcept -> glm::vec2 {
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
                            .tint_rgba8    = tint,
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

auto mesh_terrain_chunk_marching_cubes(const terrain_chunk_grid&        grid,
                                       const terrain_layout_params&     layout,
                                       terrain_lod                      lod,
                                       glm::dvec3                       chunk_world_origin,
                                       const terrain_chunk_halo&        halo,
                                       const terrain_material_bindings& bindings,
                                       terrain_albedo_debug_mode        albedo_debug_mode) -> terrain_mesh_build_result {
    (void)chunk_world_origin; // no cross-chunk texture-phase continuity for this mesher — see this function's own header comment
    terrain_mesh_build_result         result;
    const std::int32_t                n         = layout.cells_per_chunk_axis;
    const float                       cell_size = static_cast<float>(layout.cell_size(lod));
    const std::array<std::uint8_t, 4> tint =
        albedo_debug_mode == terrain_albedo_debug_mode::lod_level ? terrain_lod_debug_color(lod) : std::array<std::uint8_t, 4>{255, 255, 255, 255};

    // The one material every vertex of this chunk's smooth mesh gets — see this function's own
    // header comment for why a single dominant material (not per-cell) is this mesher's deliberate
    // trade-off. Index 0 (air) is never counted since a solid cell's material is never air.
    std::array<std::int64_t, k_terrain_material_count> material_counts{};
    for (std::int32_t z = 0; z < n; ++z) {
        for (std::int32_t y = 0; y < n; ++y) {
            for (std::int32_t x = 0; x < n; ++x) {
                const terrain_material material = grid.at(x, y, z, n);
                if (material != terrain_material::air)
                    ++material_counts[static_cast<std::size_t>(material)];
            }
        }
    }
    std::size_t dominant_material_index = 1;
    for (std::size_t material_index = 2; material_index < k_terrain_material_count; ++material_index) {
        if (material_counts[material_index] > material_counts[dominant_material_index])
            dominant_material_index = material_index;
    }
    if (material_counts[dominant_material_index] == 0)
        return result; // entirely air — nothing to mesh, matching mesh_terrain_chunk's own natural no-op on an all-air grid
    const std::uint16_t material_slot = bindings.by_material[dominant_material_index].index;

    const auto solid_at = [&](std::int32_t x, std::int32_t y, std::int32_t z) noexcept -> bool {
        return wz_solid_point(grid, layout, halo, x, y, z);
    };

    // Cube-local corner offsets (dx,dy,dz) and the 12 edges connecting them, purely for averaging
    // edge-crossing points into one vertex per active cell — no triangle/case table needed (see
    // this function's own header comment on why Surface Nets avoids that entirely).
    constexpr std::array<glm::ivec3, 8> k_corner_offset{
        glm::ivec3{0, 0, 0},
        glm::ivec3{1, 0, 0},
        glm::ivec3{1, 1, 0},
        glm::ivec3{0, 1, 0},
        glm::ivec3{0, 0, 1},
        glm::ivec3{1, 0, 1},
        glm::ivec3{1, 1, 1},
        glm::ivec3{0, 1, 1},
    };
    constexpr std::array<std::pair<int, int>, 12> k_cube_edges{
        std::pair{0, 1},
        std::pair{1, 2},
        std::pair{2, 3},
        std::pair{3, 0},
        std::pair{4, 5},
        std::pair{5, 6},
        std::pair{6, 7},
        std::pair{7, 4},
        std::pair{0, 4},
        std::pair{1, 5},
        std::pair{2, 6},
        std::pair{3, 7},
    };

    // Covers cell indices [-1, n-1] per axis (n+1 values, not n) — see wz_solid_point's own
    // comment for why a chunk now meshes one cell past *both* its max boundary (already true
    // before) and its min boundary, not just the max.
    const std::int32_t m          = n + 1;
    const auto         cell_index = [m](std::int32_t x, std::int32_t y, std::int32_t z) noexcept -> std::size_t {
        return static_cast<std::size_t>(x + 1) +
               static_cast<std::size_t>(m) * (static_cast<std::size_t>(y + 1) + static_cast<std::size_t>(m) * static_cast<std::size_t>(z + 1));
    };
    std::vector<std::int32_t> cell_vertex_index(static_cast<std::size_t>(m) * static_cast<std::size_t>(m) * static_cast<std::size_t>(m), -1);

    for (std::int32_t z = -1; z < n; ++z) {
        for (std::int32_t y = -1; y < n; ++y) {
            for (std::int32_t x = -1; x < n; ++x) {
                std::array<bool, 8> corner_solid{};
                bool                wz_any_solid{false};
                bool                wz_any_air{false};
                for (int corner = 0; corner < 8; ++corner) {
                    const glm::ivec3 p                             = glm::ivec3{x, y, z} + k_corner_offset[static_cast<std::size_t>(corner)];
                    const bool       wz_solid                      = solid_at(p.x, p.y, p.z);
                    corner_solid[static_cast<std::size_t>(corner)] = wz_solid;
                    if (wz_solid)
                        wz_any_solid = true;
                    else
                        wz_any_air = true;
                }
                if (!wz_any_solid || !wz_any_air)
                    continue; // uniform cell — not on the surface, nothing to emit

                glm::vec3    position_sum{0.0f};
                std::int32_t crossing_count{0};
                for (const auto& [corner_a, corner_b] : k_cube_edges) {
                    if (corner_solid[static_cast<std::size_t>(corner_a)] == corner_solid[static_cast<std::size_t>(corner_b)])
                        continue;
                    // Binary occupancy field: the crossing is always exactly the edge midpoint —
                    // there is no continuous gradient between the two corners to interpolate along.
                    position_sum += 0.5f * (glm::vec3{k_corner_offset[static_cast<std::size_t>(corner_a)]} +
                                            glm::vec3{k_corner_offset[static_cast<std::size_t>(corner_b)]});
                    ++crossing_count;
                }
                const glm::vec3 local_position = position_sum / static_cast<float>(crossing_count);
                const glm::vec3 position =
                    (glm::vec3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)} + local_position) * cell_size;

                // Gradient of "solid-ness" over the 8 corners, central-difference style — points
                // into the solid, so the outward surface normal is its negation.
                const auto solid_f = [&](int dx, int dy, int dz) noexcept -> float {
                    for (int corner = 0; corner < 8; ++corner) {
                        if (k_corner_offset[static_cast<std::size_t>(corner)] == glm::ivec3{dx, dy, dz})
                            return corner_solid[static_cast<std::size_t>(corner)] ? 1.0f : 0.0f;
                    }
                    return 0.0f;
                };
                glm::vec3 gradient{
                    (solid_f(1, 0, 0) + solid_f(1, 1, 0) + solid_f(1, 0, 1) + solid_f(1, 1, 1)) -
                        (solid_f(0, 0, 0) + solid_f(0, 1, 0) + solid_f(0, 0, 1) + solid_f(0, 1, 1)),
                    (solid_f(0, 1, 0) + solid_f(1, 1, 0) + solid_f(0, 1, 1) + solid_f(1, 1, 1)) -
                        (solid_f(0, 0, 0) + solid_f(1, 0, 0) + solid_f(0, 0, 1) + solid_f(1, 0, 1)),
                    (solid_f(0, 0, 1) + solid_f(1, 0, 1) + solid_f(0, 1, 1) + solid_f(1, 1, 1)) -
                        (solid_f(0, 0, 0) + solid_f(1, 0, 0) + solid_f(0, 1, 0) + solid_f(1, 1, 0)),
                };
                const float     gradient_length = glm::length(gradient);
                const glm::vec3 normal          = gradient_length > 1e-6f ? -gradient / gradient_length : glm::vec3{0.0f, 1.0f, 0.0f};

                // Dominant-axis ("triplanar-lite") projection: no single flat UV works for an
                // arbitrarily-oriented smooth surface, so pick whichever world axis this vertex's
                // normal points most along and project the other two — a standard, cheap
                // approximation that avoids gross stretching for most orientations. Chunk-local
                // (not world) position, unlike mesh_terrain_chunk's phase-matched tiling — see this
                // function's own header comment on the resulting per-chunk texture-phase seam.
                const glm::vec3 abs_normal = glm::abs(normal);
                glm::vec2       texcoord;
                if (abs_normal.x >= abs_normal.y && abs_normal.x >= abs_normal.z)
                    texcoord = glm::vec2{position.y, position.z};
                else if (abs_normal.y >= abs_normal.x && abs_normal.y >= abs_normal.z)
                    texcoord = glm::vec2{position.x, position.z};
                else
                    texcoord = glm::vec2{position.x, position.y};
                texcoord /= static_cast<float>(k_texture_tile_meters);

                // Any vector not parallel to normal works as a tangent basis seed; world-up fails
                // only when normal itself is nearly vertical, so fall back to world-X there.
                const glm::vec3 up_seed = std::abs(normal.y) < 0.99f ? glm::vec3{0.0f, 1.0f, 0.0f} : glm::vec3{1.0f, 0.0f, 0.0f};
                const glm::vec3 tangent = glm::normalize(glm::cross(up_seed, normal));

                cell_vertex_index[cell_index(x, y, z)] = static_cast<std::int32_t>(result.vertices.size());
                result.vertices.push_back(primary_meshing_simple_vertex{
                    .position      = position,
                    .normal        = normal,
                    .tangent       = glm::vec4{tangent, 1.0f},
                    .texcoord      = texcoord,
                    .tint_rgba8    = tint,
                    .material_slot = material_slot,
                });
            }
        }
    }

    // Connects the per-cell vertices computed above into quads wherever a shared grid edge crosses
    // the solid/air boundary — see this function's own header comment for the winding-order
    // derivation (matched by hand against mesh_terrain_chunk's own validated k_unit_faces table,
    // not invented fresh). Each of the 3 loops below now reaches one cell past this chunk's own
    // min boundary (index -1, valid in cell_vertex_index — see its own comment) as well as its max
    // boundary (index n-1, already valid before), which is what makes a chunk's own boundary
    // quads exactly duplicate — not just approximate — the ones its neighbor independently emits
    // for the same physical cells, closing the seam a strictly-interior-only [0, n-1] range left
    // at every chunk boundary.
    const auto emit_quad = [&](std::array<glm::ivec3, 4> cells, bool wz_reverse) noexcept {
        std::array<std::int32_t, 4> indices{};
        for (int i = 0; i < 4; ++i)
            indices[static_cast<std::size_t>(i)] =
                cell_vertex_index[cell_index(cells[static_cast<std::size_t>(i)].x, cells[static_cast<std::size_t>(i)].y, cells[static_cast<std::size_t>(i)].z)];
        for (std::int32_t index : indices) {
            if (index < 0)
                return; // shouldn't happen — every cell sharing an edge with a sign change is active by construction
        }
        if (wz_reverse) {
            std::swap(indices[0], indices[3]);
            std::swap(indices[1], indices[2]);
        }

        result.indices.push_back(static_cast<std::uint32_t>(indices[0]));
        result.indices.push_back(static_cast<std::uint32_t>(indices[1]));
        result.indices.push_back(static_cast<std::uint32_t>(indices[2]));
        result.indices.push_back(static_cast<std::uint32_t>(indices[0]));
        result.indices.push_back(static_cast<std::uint32_t>(indices[2]));
        result.indices.push_back(static_cast<std::uint32_t>(indices[3]));
    };

    for (std::int32_t z = 0; z < n; ++z) {
        for (std::int32_t y = 0; y < n; ++y) {
            for (std::int32_t x = 0; x < n; ++x) {
                if (solid_at(x, y, z) == solid_at(x + 1, y, z))
                    continue;
                emit_quad({
                              glm::ivec3{x, y - 1, z - 1},
                              glm::ivec3{x, y,     z - 1},
                              glm::ivec3{x, y,     z    },
                              glm::ivec3{x, y - 1, z    }
                },
                          !solid_at(x, y, z));
            }
        }
    }
    for (std::int32_t z = 0; z < n; ++z) {
        for (std::int32_t y = 0; y < n; ++y) {
            for (std::int32_t x = 0; x < n; ++x) {
                if (solid_at(x, y, z) == solid_at(x, y + 1, z))
                    continue;
                emit_quad({
                              glm::ivec3{x - 1, y, z - 1},
                              glm::ivec3{x - 1, y, z    },
                              glm::ivec3{x,     y, z    },
                              glm::ivec3{x,     y, z - 1}
                },
                          !solid_at(x, y, z));
            }
        }
    }
    for (std::int32_t z = 0; z < n; ++z) {
        for (std::int32_t y = 0; y < n; ++y) {
            for (std::int32_t x = 0; x < n; ++x) {
                if (solid_at(x, y, z) == solid_at(x, y, z + 1))
                    continue;
                emit_quad({
                              glm::ivec3{x - 1, y - 1, z},
                              glm::ivec3{x,     y - 1, z},
                              glm::ivec3{x,     y,     z},
                              glm::ivec3{x - 1, y,     z}
                },
                          !solid_at(x, y, z));
            }
        }
    }

    // Some active cells right at the chunk's own min-boundary (x=0, y=0, or z=0) can end up with
    // every one of their sign-changing edges falling on the "no cross-chunk stitching" side the
    // quad loops above exclude (see this function's own header comment), leaving that cell's
    // vertex referenced by zero triangles. validate_primary_mesh_cpu treats an empty indices span
    // as "vertices are an implicit non-indexed triangle list", so an orphaned vertex (or any count
    // not itself a multiple of 3) would fail validation outright instead of just being a harmless
    // stray point — compact unreferenced vertices away rather than special-casing every boundary
    // configuration that can produce one.
    if (!result.indices.empty() || !result.vertices.empty()) {
        std::vector<std::int32_t> remap(result.vertices.size(), -1);
        for (std::uint32_t index : result.indices)
            remap[index] = 0;
        std::vector<primary_meshing_simple_vertex> compacted_vertices;
        compacted_vertices.reserve(result.vertices.size());
        for (std::size_t i = 0; i < result.vertices.size(); ++i) {
            if (remap[i] == 0) {
                remap[i] = static_cast<std::int32_t>(compacted_vertices.size());
                compacted_vertices.push_back(result.vertices[i]);
            }
        }
        for (std::uint32_t& index : result.indices)
            index = static_cast<std::uint32_t>(remap[index]);
        result.vertices = std::move(compacted_vertices);
    }

    if (!result.vertices.empty())
        result.material_dependencies.push_back(bindings.by_material[dominant_material_index]);
    return result;
}

auto build_terrain_collision_geometry(const terrain_chunk_grid&    grid,
                                      const terrain_layout_params& layout,
                                      terrain_lod                  lod,
                                      const terrain_chunk_halo&    halo) -> terrain_collision_geometry {
    terrain_collision_geometry result;
    const std::int32_t         n         = layout.cells_per_chunk_axis;
    const float                cell_size = static_cast<float>(layout.cell_size(lod));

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
                    const glm::vec3   origin = cell_min + face.origin * cell_size;
                    const glm::vec3   u_axis = face.u_axis * cell_size;
                    const glm::vec3   v_axis = face.v_axis * cell_size;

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

auto mask_parent_grid_for_resident_children(terrain_chunk_grid&           parent_grid,
                                            const terrain_layout_params&  layout,
                                            glm::i64vec3                  parent_chunk_coord,
                                            std::span<const glm::i64vec3> resident_child_chunk_coords) -> void {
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
                                masked                     = true;
                            }
                        }
                    }
                }
            }
        }
    }
}
