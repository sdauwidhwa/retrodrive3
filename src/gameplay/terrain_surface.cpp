#include "gameplay/terrain_surface.hpp"
#include "perf/zone_marker.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace terrain_system {
namespace {

[[nodiscard]] constexpr auto corner_offset(int corner) noexcept -> std::array<int, 3> {
    return {corner & 1, (corner >> 1) & 1, (corner >> 2) & 1};
}

// Every cube in the lattice is split into 6 tetrahedra fanned around the same main diagonal
// (corner 0 -> corner 7, i.e. this cell's own min corner to its own max corner). Because that
// choice is made the same way -- relative to each cell's own local min/max corners -- for every
// cell in the grid, the diagonal a shared cube face gets split along is identical whichever of
// its two cells computes it, so two same-LOD neighbors always agree on a shared face's
// triangulation with no extra bookkeeping.
constexpr std::array<std::array<int, 4>, 6> k_cube_tetrahedra{
    {
     {0, 7, 1, 3},
     {0, 7, 3, 2},
     {0, 7, 2, 6},
     {0, 7, 6, 4},
     {0, 7, 4, 5},
     {0, 7, 5, 1},
     }
};

struct tet_vertex {
    glm::vec3 position;
    float     signed_distance;
    uint32_t  sample{};
};

[[nodiscard]] auto interpolate_edge(const tet_vertex& a, const tet_vertex& b) noexcept -> glm::vec3 {
    const float denominator = b.signed_distance - a.signed_distance;
    const float t           = std::clamp(denominator != 0.0f ? -a.signed_distance / denominator : 0.5f,
                                         0.0f,
                                         1.0f);
    return a.position + (b.position - a.position) * t;
}

// A tetrahedral lattice has seven positively directed edge types. Two rolling vertex planes
// retain every edge shared with the next Z slice, using O(side^2) scratch rather than a hash
// lookup and triangle soup.
struct indexed_surface {
    static constexpr size_t   side  = k_chunk_size_in_cells + 1;
    static constexpr size_t   plane = side * side;
    static constexpr uint32_t empty = std::numeric_limits<uint32_t>::max();
    lattice_surface           mesh;
    std::vector<uint32_t>     edges = std::vector<uint32_t>(2 * plane * 7, empty);

    auto begin_slice(int z) -> void {
        if (z == 0)
            return;
        const size_t first = static_cast<size_t>((z + 1) % 2) * plane;
        std::fill_n(edges.begin() + first * 7, plane * 7, empty);
    }
    auto edge(const tet_vertex& first, const tet_vertex& second) -> uint32_t {
        const auto&  a         = first.sample < second.sample ? first : second;
        const auto&  b         = first.sample < second.sample ? second : first;
        const size_t delta     = b.sample - a.sample;
        const size_t direction = delta % side + 2 * ((delta / side) % side) + 4 * (delta / plane);
        auto&        cached    = edges[(a.sample % (2 * plane)) * 7 + direction - 1];
        if (cached != empty)
            return cached;
        cached = static_cast<uint32_t>(mesh.positions.size());
        mesh.positions.push_back(interpolate_edge(a, b));
        mesh.normals.push_back({0, 0, 0});
        return cached;
    }
    // normal is the cutting tetrahedron's field gradient, exact for every triangle cut from it, so
    // slivers and degenerate triangles still shade correctly. Degenerate triangles are kept:
    // dropping them would open the surface.
    auto triangle(uint32_t a, uint32_t b, uint32_t c, glm::vec3 normal) -> void {
        if (glm::dot(glm::cross(mesh.positions[b] - mesh.positions[a], mesh.positions[c] - mesh.positions[a]), normal) < 0)
            std::swap(b, c);
        for (const auto index : {a, b, c}) {
            mesh.normals[index] += normal;
            mesh.indices.push_back(index);
        }
    }
    auto finish() -> void {
        for (auto& normal : mesh.normals) {
            const float length = glm::length(normal);
            normal             = length > 1e-8f ? normal / length : glm::vec3{0, 0, 1};
        }
    }
};

auto polygonize_indexed_tetrahedron(const std::array<tet_vertex, 4>& vertices, indexed_surface& surface) -> void {
    std::array<int, 4> inside{}, outside{};
    int                solid_count = 0, open_count = 0;
    for (int i = 0; i < 4; ++i) {
        if (vertices[i].signed_distance <= 0)
            inside[solid_count++] = i;
        else
            outside[open_count++] = i;
    }
    if (!solid_count || !open_count)
        return;
    const glm::mat3 edges{vertices[1].position - vertices[0].position, vertices[2].position - vertices[0].position, vertices[3].position - vertices[0].position};
    const glm::vec3 rise{vertices[1].signed_distance - vertices[0].signed_distance, vertices[2].signed_distance - vertices[0].signed_distance, vertices[3].signed_distance - vertices[0].signed_distance};
    const auto      outward = glm::normalize(glm::inverse(glm::transpose(edges)) * rise);
    if (solid_count == 1 || solid_count == 3) {
        const int               lone = solid_count == 1 ? inside[0] : outside[0];
        std::array<uint32_t, 3> cut{};
        size_t                  next = 0;
        for (int i = 0; i < 4; ++i)
            if (i != lone)
                cut[next++] = surface.edge(vertices[lone], vertices[i]);
        surface.triangle(cut[0], cut[1], cut[2], outward);
    } else {
        const auto ac = surface.edge(vertices[inside[0]], vertices[outside[0]]);
        const auto bc = surface.edge(vertices[inside[1]], vertices[outside[0]]);
        const auto bd = surface.edge(vertices[inside[1]], vertices[outside[1]]);
        const auto ad = surface.edge(vertices[inside[0]], vertices[outside[1]]);
        surface.triangle(ac, bc, bd, outward);
        surface.triangle(ac, bd, ad, outward);
    }
}

// A sample of exactly zero would put several cut vertices on one lattice point. Moving it just
// outside keeps every cut vertex on its own edge. The offset is in metres, the same at every LOD, so
// a fine face sampled from a coarse neighbor crosses where the coarse face does.
[[nodiscard]] auto open_at_zero(float signed_distance) noexcept -> float {
    return signed_distance == 0.0f ? 1e-6f : signed_distance;
}

} // namespace

auto polygonize_lattice(std::span<const float> field, float cell_size) -> lattice_surface {
    perf_zone_cpu    zone("terrain:mesh_polygonize");
    constexpr size_t vertex_side = k_chunk_size_in_cells + 1;
    if (field.size() != vertex_side * vertex_side * vertex_side)
        throw std::invalid_argument("a lattice holds one chunk's samples");
    const auto sample_index = [](int z, int y, int x) {
        return (static_cast<size_t>(z) * vertex_side + static_cast<size_t>(y)) * vertex_side + static_cast<size_t>(x);
    };
    indexed_surface surface;
    const size_t    reserve = k_chunk_size_in_cells * k_chunk_size_in_cells * 16;
    surface.mesh.positions.reserve(reserve);
    surface.mesh.normals.reserve(reserve);
    surface.mesh.indices.reserve(reserve * 6);
    for (int z = 0; z < static_cast<int>(k_chunk_size_in_cells); ++z) {
        surface.begin_slice(z);
        for (int y = 0; y < static_cast<int>(k_chunk_size_in_cells); ++y) {
            for (int x = 0; x < static_cast<int>(k_chunk_size_in_cells); ++x) {
                std::array<float, 8> sdf{};
                uint8_t              solid_mask = 0;
                for (int corner = 0; corner < 8; ++corner) {
                    const auto offset                = corner_offset(corner);
                    sdf[static_cast<size_t>(corner)] = open_at_zero(field[sample_index(z + offset[2], y + offset[1], x + offset[0])]);
                    if (sdf[static_cast<size_t>(corner)] <= 0.0f)
                        solid_mask |= static_cast<uint8_t>(1u << corner);
                }
                if (solid_mask == 0 || solid_mask == 0xff)
                    continue;

                std::array<tet_vertex, 8> corners{};
                for (int corner = 0; corner < 8; ++corner) {
                    const auto offset                    = corner_offset(corner);
                    corners[static_cast<size_t>(corner)] = {
                        .position        = glm::vec3{static_cast<float>(x + offset[0]), static_cast<float>(y + offset[1]), static_cast<float>(z + offset[2])}
                                 * cell_size,
                        .signed_distance = sdf[static_cast<size_t>(corner)],
                        .sample          = static_cast<uint32_t>(sample_index(z + offset[2], y + offset[1], x + offset[0])),
                    };
                }
                for (const auto& tetrahedron : k_cube_tetrahedra) {
                    const std::array<tet_vertex, 4> vertices{
                        corners[static_cast<size_t>(tetrahedron[0])],
                        corners[static_cast<size_t>(tetrahedron[1])],
                        corners[static_cast<size_t>(tetrahedron[2])],
                        corners[static_cast<size_t>(tetrahedron[3])],
                    };
                    polygonize_indexed_tetrahedron(vertices, surface);
                }
            }
        }
    }
    surface.finish();
    return std::move(surface.mesh);
}

} // namespace terrain_system
