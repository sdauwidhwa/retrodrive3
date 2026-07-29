#include "engine/world/world_chunk_mesh.hpp"
#include "engine/world/world_chunk.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/geometric.hpp>

namespace {

// Equal to the *tiling* resolution now that storage carries a 1-sample halo beyond it
// (k_world_chunk_sample_resolution = k_world_chunk_grid_resolution + 1) — a cell is defined by 8
// samples at (x,y,z)..(x+1,y+1,z+1), and with the halo sample present, the fencepost math works
// out to exactly k_world_chunk_grid_resolution cells (was resolution-1 before the halo existed,
// when the last cell-width strip at every chunk boundary had no far corner to mesh with at all).
constexpr std::uint32_t k_cells_per_axis{k_world_chunk_grid_resolution};

auto is_solid(float density) noexcept -> bool {
    return density >= k_world_chunk_isosurface_threshold;
}

auto material_color(terrain_material material) noexcept -> glm::vec4 {
    switch (material) {
    case terrain_material::dirt:
        return {0.42f, 0.30f, 0.18f, 1.0f};
    case terrain_material::stone:
        return {0.50f, 0.50f, 0.52f, 1.0f};
    case terrain_material::ice:
        return {0.75f, 0.88f, 0.95f, 1.0f};
    case terrain_material::none:
        break;
    }
    return {1.0f, 1.0f, 1.0f, 1.0f};
}

// Debug visualization only (extract_surface_nets_mesh's color_by_lod) — clearly distinct, not
// meant to look like real terrain: lod0 (finest) green, lod1 yellow, lod2 (coarsest) red.
auto lod_debug_color(world_chunk_lod lod) noexcept -> glm::vec4 {
    switch (lod) {
    case world_chunk_lod::lod0:
        return {0.2f, 0.9f, 0.2f, 1.0f};
    case world_chunk_lod::lod1:
        return {0.9f, 0.9f, 0.2f, 1.0f};
    case world_chunk_lod::lod2:
        return {0.9f, 0.2f, 0.2f, 1.0f};
    }
    return {1.0f, 1.0f, 1.0f, 1.0f};
}

// Majority vote among a cell's *solid* corners only — material is categorical, unlike density, so
// it's never interpolated. Ties favor the lower enum value (deterministic, not meaningful beyond
// that); `none` never wins since a solid corner is never assigned it (world_chunk::generate).
auto majority_material(const std::array<terrain_material, 8>& corner_material, const std::array<bool, 8>& corner_solid) noexcept
    -> terrain_material {
    std::array<int, 4> counts{}; // indexed by terrain_material's underlying value
    for (std::size_t i = 0; i < 8; ++i) {
        if (corner_solid[i])
            ++counts[static_cast<std::size_t>(corner_material[i])];
    }
    std::size_t best = 1; // skip `none` (index 0) — never a legitimate winner
    for (std::size_t i = 2; i < counts.size(); ++i) {
        if (counts[i] > counts[best])
            best = i;
    }
    return static_cast<terrain_material>(best);
}

auto cell_index(std::uint32_t cx, std::uint32_t cy, std::uint32_t cz) noexcept -> std::size_t {
    return (static_cast<std::size_t>(cz) * k_cells_per_axis + cy) * k_cells_per_axis + cx;
}

// Central-difference gradient at a grid sample, one-sided at chunk boundaries. Density increases
// toward the interior (world_gen.hpp's convention: positive contribution = more solid), so the
// outward surface normal is -normalize(gradient), computed by the caller.
auto density_gradient(const world_chunk& chunk, std::uint32_t x, std::uint32_t y, std::uint32_t z) noexcept -> glm::vec3 {
    const auto sample = [&chunk](std::uint32_t sx, std::uint32_t sy, std::uint32_t sz) { return chunk.at(sx, sy, sz); };

    const float dx = (x == 0)                               ? sample(x + 1, y, z) - sample(x, y, z)
                    : (x == k_world_chunk_sample_resolution - 1) ? sample(x, y, z) - sample(x - 1, y, z)
                                                              : 0.5f * (sample(x + 1, y, z) - sample(x - 1, y, z));
    const float dy = (y == 0)                               ? sample(x, y + 1, z) - sample(x, y, z)
                    : (y == k_world_chunk_sample_resolution - 1) ? sample(x, y, z) - sample(x, y - 1, z)
                                                              : 0.5f * (sample(x, y + 1, z) - sample(x, y - 1, z));
    const float dz = (z == 0)                               ? sample(x, y, z + 1) - sample(x, y, z)
                    : (z == k_world_chunk_sample_resolution - 1) ? sample(x, y, z) - sample(x, y, z - 1)
                                                              : 0.5f * (sample(x, y, z + 1) - sample(x, y, z - 1));
    return {dx, dy, dz};
}

auto arbitrary_tangent(const glm::vec3& normal) noexcept -> glm::vec4 {
    glm::vec3 reference{0.0f, 1.0f, 0.0f};
    if (std::abs(glm::dot(normal, reference)) > 0.99f)
        reference = glm::vec3{1.0f, 0.0f, 0.0f};
    return glm::vec4{glm::normalize(glm::cross(reference, normal)), 1.0f};
}

struct surface_nets_builder {
    const world_chunk&         chunk;
    bool                        color_by_lod;
    std::vector<glm::vec3>     positions;
    std::vector<glm::vec3>     normals;
    std::vector<glm::vec4>     colors;
    std::vector<std::uint32_t> indices;
    // Per-cell vertex index, or -1 where the cell has no surface crossing — sized once, filled by
    // build_vertices(), read by build_faces().
    std::vector<std::int64_t> cell_vertex;

    // Pass 1: one vertex per cell whose 8 corners aren't all the same sign, placed at the average
    // of its surface-crossing edge intersections (naive Surface Nets — no QEF minimization).
    auto build_vertices() -> void {
        cell_vertex.assign(static_cast<std::size_t>(k_cells_per_axis) * k_cells_per_axis * k_cells_per_axis, -1);

        for (std::uint32_t cz = 0; cz < k_cells_per_axis; ++cz) {
            for (std::uint32_t cy = 0; cy < k_cells_per_axis; ++cy) {
                for (std::uint32_t cx = 0; cx < k_cells_per_axis; ++cx) {
                    std::array<float, 8>           corner_density{};
                    std::array<terrain_material, 8> corner_material{};
                    std::array<bool, 8>              corner_solid{};
                    for (std::uint32_t bit = 0; bit < 8; ++bit) {
                        const std::uint32_t dx = bit & 1u;
                        const std::uint32_t dy = (bit >> 1u) & 1u;
                        const std::uint32_t dz = (bit >> 2u) & 1u;
                        corner_density[bit]     = chunk.at(cx + dx, cy + dy, cz + dz);
                        corner_material[bit]    = chunk.material_at(cx + dx, cy + dy, cz + dz);
                        corner_solid[bit]       = is_solid(corner_density[bit]);
                    }

                    bool wz_any_solid = false;
                    bool wz_any_air   = false;
                    for (const bool solid : corner_solid) {
                        if (solid)
                            wz_any_solid = true;
                        else
                            wz_any_air = true;
                    }
                    if (!wz_any_solid || !wz_any_air)
                        continue; // uniform sign — no surface in this cell

                    static constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 12> k_edges{
                        {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}}
                    };

                    glm::vec3     crossing_sum{0.0f};
                    std::uint32_t crossing_count = 0;
                    for (const auto& [a, b] : k_edges) {
                        const float da = corner_density[a];
                        const float db = corner_density[b];
                        if (is_solid(da) == is_solid(db))
                            continue;

                        const glm::vec3 offset_a{static_cast<float>(a & 1u), static_cast<float>((a >> 1u) & 1u), static_cast<float>((a >> 2u) & 1u)};
                        const glm::vec3 offset_b{static_cast<float>(b & 1u), static_cast<float>((b >> 1u) & 1u), static_cast<float>((b >> 2u) & 1u)};
                        const float     t = (da - k_world_chunk_isosurface_threshold) / (da - db);
                        crossing_sum += offset_a + t * (offset_b - offset_a);
                        ++crossing_count;
                    }

                    const glm::vec3 local_position = crossing_sum / static_cast<float>(crossing_count);
                    const glm::vec3 cell_origin{static_cast<float>(cx), static_cast<float>(cy), static_cast<float>(cz)};
                    // chunk.world_origin here is what actually spreads tiled chunks apart in the
                    // render — without it every chunk's mesh comes out in chunk-local (0..extent)
                    // coordinates regardless of which world region it was generated for, so all of
                    // them render stacked on top of each other at the same spot instead of tiled.
                    const glm::vec3 world_position = chunk.world_origin + (cell_origin + local_position) * chunk.voxel_size();

                    // Gradient sampled at the nearest grid corner to the computed vertex, not a
                    // full trilinear resample — cheap and adequate so far; the one spot to revisit
                    // if faceting becomes visible on sharper terrain later.
                    const std::uint32_t gx = cx + (local_position.x >= 0.5f ? 1u : 0u);
                    const std::uint32_t gy = cy + (local_position.y >= 0.5f ? 1u : 0u);
                    const std::uint32_t gz = cz + (local_position.z >= 0.5f ? 1u : 0u);
                    const glm::vec3     gradient = density_gradient(chunk, gx, gy, gz);
                    const glm::vec3     normal   = glm::length(gradient) > 0.0f ? -glm::normalize(gradient) : glm::vec3{0.0f, 1.0f, 0.0f};

                    cell_vertex[cell_index(cx, cy, cz)] = static_cast<std::int64_t>(positions.size());
                    positions.push_back(world_position);
                    normals.push_back(normal);
                    colors.push_back(
                        color_by_lod ? lod_debug_color(chunk.lod) : material_color(majority_material(corner_material, corner_solid)));
                }
            }
        }
    }

    // Pass 2: for the 3 axes, every grid edge with a sign change stitches the (up to) 4
    // neighboring cells sharing it into a quad. Winding is resolved geometrically (compare the
    // quad's own normal, from vertex gradients, against its own Newell-method face normal — see
    // emit_quad) rather than hand-derived per axis, so a reasoning slip in the derivation can't
    // silently produce inside-out geometry.
    auto build_faces() -> void {
        const auto emit_quad = [this](std::int64_t i0, std::int64_t i1, std::int64_t i2, std::int64_t i3) {
            if (i0 < 0 || i1 < 0 || i2 < 0 || i3 < 0)
                return; // one of the 4 neighbor cells is outside the chunk — leave a boundary gap

            const auto p0 = static_cast<std::size_t>(i0);
            const auto p1 = static_cast<std::size_t>(i1);
            const auto p2 = static_cast<std::size_t>(i2);
            const auto p3 = static_cast<std::size_t>(i3);

            // Orient against the 4 vertices' own (density-gradient-derived) normals, not a coarse
            // per-axis ±unit-vector guess: near a grid-aligned axis the surface can graze close to
            // tangent to that axis, where an axis-based reference gives a near-zero, noise-
            // dominated dot product — the likely cause of the sporadic, inside-out (and therefore
            // back-face-culled) quads that showed up as small holes scattered across a sphere.
            // Newell's method (summing cross products around the loop, not one triangle's cross
            // product) also gives a stable normal estimate even when the quad itself is somewhat
            // non-planar, which every Surface Nets quad is to some degree.
            const glm::vec3 reference_normal = normals[p0] + normals[p1] + normals[p2] + normals[p3];
            const glm::vec3 face_normal =
                glm::cross(positions[p0], positions[p1]) + glm::cross(positions[p1], positions[p2]) +
                glm::cross(positions[p2], positions[p3]) + glm::cross(positions[p3], positions[p0]);
            const bool wz_flip = glm::dot(face_normal, reference_normal) < 0.0f;

            if (wz_flip) {
                indices.insert(indices.end(), {static_cast<std::uint32_t>(p0), static_cast<std::uint32_t>(p3), static_cast<std::uint32_t>(p2)});
                indices.insert(indices.end(), {static_cast<std::uint32_t>(p0), static_cast<std::uint32_t>(p2), static_cast<std::uint32_t>(p1)});
            } else {
                indices.insert(indices.end(), {static_cast<std::uint32_t>(p0), static_cast<std::uint32_t>(p1), static_cast<std::uint32_t>(p2)});
                indices.insert(indices.end(), {static_cast<std::uint32_t>(p0), static_cast<std::uint32_t>(p2), static_cast<std::uint32_t>(p3)});
            }
        };

        const auto cell_vertex_at = [this](std::int64_t cx, std::int64_t cy, std::int64_t cz) -> std::int64_t {
            if (cx < 0 || cy < 0 || cz < 0 || cx >= k_cells_per_axis || cy >= k_cells_per_axis || cz >= k_cells_per_axis)
                return -1;
            return cell_vertex[cell_index(static_cast<std::uint32_t>(cx), static_cast<std::uint32_t>(cy), static_cast<std::uint32_t>(cz))];
        };

        // Sample resolution, not tiling — this includes the halo row/column/layer, which is what
        // lets the very last edge (k_world_chunk_grid_resolution-1 to k_world_chunk_grid_
        // resolution) actually get processed instead of silently skipped.
        for (std::uint32_t z = 0; z < k_world_chunk_sample_resolution; ++z) {
            for (std::uint32_t y = 0; y < k_world_chunk_sample_resolution; ++y) {
                for (std::uint32_t x = 0; x < k_world_chunk_sample_resolution; ++x) {
                    const std::int64_t sx = static_cast<std::int64_t>(x);
                    const std::int64_t sy = static_cast<std::int64_t>(y);
                    const std::int64_t sz = static_cast<std::int64_t>(z);

                    // X-axis edge (x,y,z)-(x+1,y,z): shared by the 4 cells around it in (y,z).
                    if (x + 1 < k_world_chunk_sample_resolution && is_solid(chunk.at(x, y, z)) != is_solid(chunk.at(x + 1, y, z))) {
                        emit_quad(
                            cell_vertex_at(sx, sy - 1, sz - 1),
                            cell_vertex_at(sx, sy, sz - 1),
                            cell_vertex_at(sx, sy, sz),
                            cell_vertex_at(sx, sy - 1, sz));
                    }
                    // Y-axis edge (x,y,z)-(x,y+1,z): shared by the 4 cells around it in (x,z).
                    if (y + 1 < k_world_chunk_sample_resolution && is_solid(chunk.at(x, y, z)) != is_solid(chunk.at(x, y + 1, z))) {
                        emit_quad(
                            cell_vertex_at(sx - 1, sy, sz - 1),
                            cell_vertex_at(sx, sy, sz - 1),
                            cell_vertex_at(sx, sy, sz),
                            cell_vertex_at(sx - 1, sy, sz));
                    }
                    // Z-axis edge (x,y,z)-(x,y,z+1): shared by the 4 cells around it in (x,y).
                    if (z + 1 < k_world_chunk_sample_resolution && is_solid(chunk.at(x, y, z)) != is_solid(chunk.at(x, y, z + 1))) {
                        emit_quad(
                            cell_vertex_at(sx - 1, sy - 1, sz),
                            cell_vertex_at(sx, sy - 1, sz),
                            cell_vertex_at(sx, sy, sz),
                            cell_vertex_at(sx - 1, sy, sz));
                    }
                }
            }
        }
    }
};

} // namespace

auto extract_surface_nets_mesh(const world_chunk& chunk, bool color_by_lod) -> cpu_mesh {
    surface_nets_builder builder{.chunk = chunk, .color_by_lod = color_by_lod};
    builder.build_vertices();
    builder.build_faces();

    cpu_mesh mesh;
    if (builder.positions.empty())
        return mesh;

    mesh.vertices().resize(builder.positions.size());
    const auto out_positions = mesh.vertices().enable_positions();
    const auto out_normals   = mesh.vertices().enable_normals();
    const auto out_tangents  = mesh.vertices().enable_tangents();
    const auto out_texcoords = mesh.vertices().enable_texcoords0();
    const auto out_colors    = mesh.vertices().enable_colors();
    for (std::size_t i = 0; i < builder.positions.size(); ++i) {
        out_positions[i] = builder.positions[i];
        out_normals[i]   = builder.normals[i];
        out_tangents[i]  = arbitrary_tangent(builder.normals[i]);
        out_texcoords[i] = glm::vec2{0.0f, 0.0f};
        out_colors[i]    = builder.colors[i];
    }

    mesh.indices() = cpu_mesh_index(std::move(builder.indices));
    return mesh;
}
