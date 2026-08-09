#include "engine/world/terrain_edit.hpp"
#include "engine/world/terrain_coord.hpp"

#include <cmath>

#include <glm/common.hpp>
#include <glm/geometric.hpp>

auto wz_edit_record_contains(const terrain_edit_record& record, glm::dvec3 point) noexcept -> bool {
    switch (record.shape) {
    case terrain_edit_shape::sphere:
        return glm::length(point - record.world_center) <= record.half_extent.x;
    case terrain_edit_shape::single_cell:
    case terrain_edit_shape::box:
    default: {
        const glm::dvec3 delta = glm::abs(point - record.world_center);
        return delta.x <= record.half_extent.x && delta.y <= record.half_extent.y && delta.z <= record.half_extent.z;
    }
    }
}

auto edit_record_world_bounds(const terrain_edit_record& record) noexcept -> std::pair<glm::dvec3, glm::dvec3> {
    // half_extent is a uniform radius for a sphere too (set that way at construction), so this
    // conservative box bound is correct for every shape without a switch here.
    return {record.world_center - record.half_extent, record.world_center + record.half_extent};
}

auto apply_edit_log(std::span<const terrain_edit_record> log,
                    terrain_chunk_grid&                  grid,
                    const terrain_layout_params&          layout,
                    terrain_chunk_coord                   grid_chunk_coord) -> void {
    const std::int32_t n         = layout.cells_per_chunk_axis;
    const double        cell_size = layout.cell_size(grid_chunk_coord.lod);
    const glm::dvec3     chunk_origin =
        terrain_coord::chunk_world_origin(grid_chunk_coord.coord, cell_size, n);

    // O(edits * N^3): fine at this engine's per-chunk edit-log scale (edits are geographically
    // local to one ~chunk-sized region, not a global count) — restricting each edit to its own
    // world-space AABB before scanning is a straightforward follow-on optimization if it's ever
    // needed, not required for correctness.
    for (const terrain_edit_record& record : log) {
        for (std::int32_t z = 0; z < n; ++z) {
            for (std::int32_t y = 0; y < n; ++y) {
                for (std::int32_t x = 0; x < n; ++x) {
                    const glm::dvec3 cell_center = chunk_origin + glm::dvec3{
                                                                       (static_cast<double>(x) + 0.5) * cell_size,
                                                                       (static_cast<double>(y) + 0.5) * cell_size,
                                                                       (static_cast<double>(z) + 0.5) * cell_size,
                                                                   };
                    if (wz_edit_record_contains(record, cell_center))
                        grid.at(x, y, z, n) = record.material;
                }
            }
        }
    }
}
