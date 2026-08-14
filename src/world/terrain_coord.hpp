#pragma once

#include "utils/integer_arithmetic.hpp"

#include <cmath>
#include <cstdint>

#include <glm/ext/vector_double3.hpp>
#include <glm/ext/vector_int3.hpp>
#include <glm/ext/vector_int3_sized.hpp>

// The one float-to-int boundary in the terrain system: converts a world position into an integer
// cell-grid index at the given cell size (floor per axis, exact for any cell_size — every LOD
// level uses this same function, just with a bigger cell_size the coarser the level). Every other
// coordinate below (chunk coord at any level, in-chunk local index, parent-cell/parent-chunk coord)
// is derived from that one integer triple via integer_arithmetic::floor_divide/floor_modulo, never
// by re-deriving from a float position — correct for negative coordinates, unlike raw C++ integer
// division/truncation.
namespace terrain_coord {

inline auto world_to_cell_index(glm::dvec3 world_position, double cell_size) noexcept -> glm::i64vec3 {
    return {
        static_cast<std::int64_t>(std::floor(world_position.x / cell_size)),
        static_cast<std::int64_t>(std::floor(world_position.y / cell_size)),
        static_cast<std::int64_t>(std::floor(world_position.z / cell_size)),
    };
}

inline auto chunk_coord_of_cell_index(glm::i64vec3 cell_index, std::int32_t cells_per_chunk_axis) noexcept -> glm::i64vec3 {
    const std::int64_t n = cells_per_chunk_axis;
    return {
        integer_arithmetic::floor_divide(cell_index.x, n),
        integer_arithmetic::floor_divide(cell_index.y, n),
        integer_arithmetic::floor_divide(cell_index.z, n),
    };
}

// Result components are always in [0, cells_per_chunk_axis) — safe to narrow to a small signed
// type for indexing.
inline auto local_cell_of_cell_index(glm::i64vec3 cell_index, std::int32_t cells_per_chunk_axis) noexcept -> glm::ivec3 {
    const std::int64_t n = cells_per_chunk_axis;
    return {
        static_cast<std::int32_t>(integer_arithmetic::floor_modulo(cell_index.x, n)),
        static_cast<std::int32_t>(integer_arithmetic::floor_modulo(cell_index.y, n)),
        static_cast<std::int32_t>(integer_arithmetic::floor_modulo(cell_index.z, n)),
    };
}

// A level-(L+1) cell covers level_ratio level-L cells per axis — level-agnostic since every
// adjacent level pair shares the same uniform ratio (see terrain_layout_params).
inline auto parent_cell_index_from_child_cell_index(glm::i64vec3 child_cell_index, std::int32_t level_ratio) noexcept
    -> glm::i64vec3 {
    const std::int64_t r = level_ratio;
    return {
        integer_arithmetic::floor_divide(child_cell_index.x, r),
        integer_arithmetic::floor_divide(child_cell_index.y, r),
        integer_arithmetic::floor_divide(child_cell_index.z, r),
    };
}

// Every level shares the same cells-per-chunk-axis, so a parent chunk's world footprint spans
// exactly level_ratio child chunks per axis; floor_divide(child_chunk_coord, level_ratio) lands on
// the covering parent chunk (floor_divide's associativity: floor_divide(floor_divide(x,
// cells_per_chunk_axis), R) == floor_divide(x, cells_per_chunk_axis * R), which is exactly what
// deriving a parent chunk coord straight from a child cell index gives). Composable: applying this
// `k` times reaches an ancestor `k` levels up.
inline auto parent_chunk_coord(glm::i64vec3 child_chunk_coord, std::int32_t level_ratio) noexcept -> glm::i64vec3 {
    const std::int64_t r = level_ratio;
    return {
        integer_arithmetic::floor_divide(child_chunk_coord.x, r),
        integer_arithmetic::floor_divide(child_chunk_coord.y, r),
        integer_arithmetic::floor_divide(child_chunk_coord.z, r),
    };
}

// World-space min corner of the chunk at chunk_coord (in whichever grid cell_size/
// cells_per_chunk_axis describe).
inline auto chunk_world_origin(glm::i64vec3 chunk_coord, double cell_size, std::int32_t cells_per_chunk_axis) noexcept
    -> glm::dvec3 {
    const double n = static_cast<double>(cells_per_chunk_axis);
    return {
        static_cast<double>(chunk_coord.x) * n * cell_size,
        static_cast<double>(chunk_coord.y) * n * cell_size,
        static_cast<double>(chunk_coord.z) * n * cell_size,
    };
}

} // namespace terrain_coord
