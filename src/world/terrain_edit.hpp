#pragma once

#include "world/terrain_types.hpp"

#include <cstdint>
#include <span>
#include <utility>

#include <glm/ext/vector_double3.hpp>

// single_cell and box are both an axis-aligned containment test against half_extent; single_cell
// exists only so a caller (terrain_world::set_cell) doesn't have to invent a shape name for "one
// cell's worth of box". sphere reuses half_extent as a uniform {radius,radius,radius} so
// edit_record_world_bounds works identically for every shape.
enum class terrain_edit_shape : std::uint8_t { single_cell,
                                               sphere,
                                               box };

struct terrain_edit_record {
    std::uint64_t      sequence{0}; // stamped by terrain_world::record_edit; replay order, not wall-clock time
    terrain_edit_shape shape{terrain_edit_shape::sphere};
    glm::dvec3         world_center{0.0};
    glm::dvec3         half_extent{0.0};
    terrain_material   material{terrain_material::air};
};

auto wz_edit_record_contains(const terrain_edit_record& record, glm::dvec3 point) noexcept -> bool;
auto edit_record_world_bounds(const terrain_edit_record& record) noexcept -> std::pair<glm::dvec3, glm::dvec3>;

// Replays every record in log onto grid, cell-center containment per record — the determinism
// core: same log replayed onto a freshly generated grid always produces the same result, which is
// what lets a chunk's detail be evicted and regenerated without ever drifting from what a live
// object rested against.
auto apply_edit_log(std::span<const terrain_edit_record> log,
                    terrain_chunk_grid&                  grid,
                    const terrain_layout_params&         layout,
                    terrain_chunk_coord                  grid_chunk_coord) -> void;
