#pragma once
#include "gameplay/terrain.hpp"
#include <span>
#include <vector>

namespace terrain_system {

struct lattice_surface {
    std::vector<glm::vec3> positions; // Metres from the lattice's first sample.
    std::vector<glm::vec3> normals;
    std::vector<uint32_t>  indices;
};

// Marching tetrahedra over one chunk's lattice of signed distances, in z, y, x order with x
// fastest. Zero counts as open. Shared by the render mesher and terrain colliders, so both cut the
// same surface.
[[nodiscard]] auto polygonize_lattice(std::span<const float> field, float cell_size) -> lattice_surface;

} // namespace terrain_system
