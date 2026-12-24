#include "graphics/terrain_mesh.hpp"

#include "gameplay/biome.hpp"
#include "gameplay/terrain_surface.hpp"
#include "graphics/cpu/mesh.hpp"
#include "log/log.hpp"
#include "perf/zone_marker.hpp"

#include <bit>
#include <limits>
#include <map>

namespace graphics {

namespace terrain_render {

namespace {

using terrain_system::k_chunk_size_in_cells;


[[nodiscard]] auto terrain_colors(const terrain_mesh_input& input, int lod, std::span<const glm::vec3> positions) -> std::vector<glm::vec4> {
    perf_zone_cpu          zone("terrain:mesh_color");
    const glm::dvec3       origin = terrain_system::chunk_origin_in_meters(input.self_id);
    std::vector<glm::vec4> colors;
    colors.reserve(positions.size());
    for (const glm::vec3 position : positions)
        colors.emplace_back(terrain_color(input.seed, origin + glm::dvec3{position}, lod), 1.0f);
    return colors;
}

// --- cubic (blocky/voxel) mesher -----------------------------------------------------------

constexpr std::array<glm::ivec3, 6> k_face_normals{
    {{-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}}
};

// Each face's 4 corners, as offsets from the cell's own min corner, ordered so that
// (v1-v0) x (v2-v0) already points along the face's own outward normal above -- no runtime
// cross-product/flip correction needed.
constexpr std::array<std::array<glm::ivec3, 4>, 6> k_face_corners{
    {
     {{{0, 0, 0}, {0, 0, 1}, {0, 1, 1}, {0, 1, 0}}}, // -X
        {{{1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1}}}, // +X
        {{{0, 0, 0}, {1, 0, 0}, {1, 0, 1}, {0, 0, 1}}}, // -Y
        {{{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}}}, // +Y
        {{{0, 0, 0}, {0, 1, 0}, {1, 1, 0}, {1, 0, 0}}}, // -Z
        {{{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}}}, // +Z
    }
};

// A cubic mesher: every cell is either fully solid or fully empty, classified from the chunk's
// own gameplay density estimate, and a face is emitted between a solid cell and a non-solid one.
// A cell at the chunk's own edge treats the unknown far side as non-solid, so a chunk always
// walls off its own solid cells at its own boundary -- no neighbor chunk is ever consulted, and
// no geometry ever depends on one, so there is no shared contour to keep in sync and no way for a
// boundary to end up with a gap. Two chunks that are both solid on either side of a shared face
// each draw their own outward-facing quad there; with backface culling, only the front-facing one
// of the pair is ever visible from outside solid terrain, so this never shows up as an artifact.
[[nodiscard]] auto build_cubic_terrain_mesh(const terrain_mesh_input& input, int lod) -> cpu_mesh {
    cpu_mesh mesh;
    if (input.self.m_content != terrain_system::chunk_content::surface || !input.self.m_surface)
        return mesh;

    const float            cell_size = static_cast<float>(terrain_system::cell_size_in_meters(lod));
    constexpr int          size      = static_cast<int>(k_chunk_size_in_cells);
    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> normals;
    std::vector<uint32_t>  indices;
    positions.reserve(4096);
    normals.reserve(4096);
    indices.reserve(6144);

    const auto is_solid = [&](int z, int y, int x) noexcept -> bool {
        return input.self.density_at(z, y, x) >= 128;
    };

    for (int z = 0; z < size; ++z) {
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                if (!is_solid(z, y, x))
                    continue;
                const glm::ivec3 cell{x, y, z};
                for (int face = 0; face < 6; ++face) {
                    const glm::ivec3 normal    = k_face_normals[static_cast<size_t>(face)];
                    const glm::ivec3 neighbor  = cell + normal;
                    const bool       in_bounds = neighbor.x >= 0 && neighbor.x < size &&
                                                 neighbor.y >= 0 && neighbor.y < size &&
                                                 neighbor.z >= 0 && neighbor.z < size;
                    if (in_bounds && is_solid(neighbor.z, neighbor.y, neighbor.x))
                        continue;

                    const auto base_index = static_cast<uint32_t>(positions.size());
                    for (const glm::ivec3& corner_offset : k_face_corners[static_cast<size_t>(face)]) {
                        positions.push_back(glm::vec3(cell + corner_offset) * cell_size);
                        normals.push_back(glm::vec3(normal));
                    }
                    indices.insert(indices.end(),
                                   {base_index, base_index + 1, base_index + 2, base_index, base_index + 2, base_index + 3});
                }
            }
        }
    }

    if (positions.empty())
        return mesh;

    const size_t vertex_count = positions.size();
    mesh.vertices().set_colors(terrain_colors(input, lod, positions));
    mesh.vertices().set_positions(std::move(positions));
    mesh.vertices().set_normals(std::move(normals));
    mesh.vertices().set_tangents(std::vector<glm::vec4>(vertex_count, {1.0f, 0.0f, 0.0f, 1.0f}));
    mesh.vertices().set_texcoords0(std::vector<glm::vec2>(vertex_count, {0.0f, 0.0f}));
    mesh.set_index_data(std::make_shared<cpu_mesh_index>(std::move(indices)));
    return mesh;
}

// --- smooth (marching-tetrahedra) mesher ---------------------------------------------------

// Samples one lattice-aligned slice of a coarser neighbor at world_position, using the same
// low/low -> high/high diagonal split that polygonize_tetrahedron uses for every cube face (see
// k_cube_tetrahedra in gameplay/terrain_surface.cpp). Bilinear filtering would not match that triangulation exactly (it
// disagrees with it near the diagonal), which is what would leave a fine mesh's subdivided face
// slightly off its coarse parent's actual triangulated surface.
[[nodiscard]] auto sample_coarse_face_slice(const smooth_boundary_neighbor& source,
                                            glm::dvec3                      world_position,
                                            int                             fixed_axis,
                                            int                             fixed_coordinate) noexcept -> float {
    const glm::dvec3 coarse_origin = terrain_system::chunk_origin_in_meters(source.id);
    const double     coarse_cell   = terrain_system::cell_size_in_meters(source.id.lod);
    glm::dvec3       lattice       = (world_position - coarse_origin) / coarse_cell;
    lattice                        = glm::clamp(lattice,
                                                glm::dvec3{0.0},
                                                glm::dvec3{static_cast<double>(k_chunk_size_in_cells)});

    int u_axis = 1;
    int v_axis = 2;
    if (fixed_axis == 1) {
        u_axis = 0;
    } else if (fixed_axis == 2) {
        u_axis = 0;
        v_axis = 1;
    }

    const auto cell_and_fraction = [](double coordinate) {
        const int cell = std::clamp(static_cast<int>(std::floor(coordinate)),
                                    0,
                                    static_cast<int>(k_chunk_size_in_cells) - 1);
        return std::pair{cell, std::clamp(coordinate - static_cast<double>(cell), 0.0, 1.0)};
    };
    const auto [u0, fu] = cell_and_fraction(lattice[u_axis]);
    const auto [v0, fv] = cell_and_fraction(lattice[v_axis]);
    const int fixed     = std::clamp(fixed_coordinate, 0, static_cast<int>(k_chunk_size_in_cells));

    const auto at = [&](int u, int v) {
        std::array<int, 3> coordinate{};
        coordinate[static_cast<size_t>(fixed_axis)] = fixed;
        coordinate[static_cast<size_t>(u_axis)]     = u;
        coordinate[static_cast<size_t>(v_axis)]     = v;
        return source.snapshot.signed_distance_at(coordinate[2],
                                                  coordinate[1],
                                                  coordinate[0],
                                                  source.id.lod);
    };

    const float v00 = at(u0, v0);
    const float v10 = at(u0 + 1, v0);
    const float v01 = at(u0, v0 + 1);
    const float v11 = at(u0 + 1, v0 + 1);
    if (fu >= fv)
        return v00 + (v10 - v00) * static_cast<float>(fu) +
               (v11 - v10) * static_cast<float>(fv);
    return v00 + (v11 - v01) * static_cast<float>(fu) +
           (v01 - v00) * static_cast<float>(fv);
}

[[nodiscard]] auto sample_coarse_face(const smooth_boundary_neighbor& source,
                                      glm::dvec3                      world_position,
                                      int                             fixed_axis) noexcept -> float {
    const glm::dvec3 coarse_origin = terrain_system::chunk_origin_in_meters(source.id);
    const double     coarse_cell   = terrain_system::cell_size_in_meters(source.id.lod);
    const int        fixed         = std::clamp(
        static_cast<int>(std::lround((world_position[fixed_axis] - coarse_origin[fixed_axis]) / coarse_cell)),
        0,
        static_cast<int>(k_chunk_size_in_cells));
    return sample_coarse_face_slice(source, world_position, fixed_axis, fixed);
}

// Trilinear sample of a coarser neighbor's field, used only exactly on the shared lattice
// line/point of an edge or corner contact -- see sample_smooth_sdf for why that is the only place
// it is ever evaluated.
[[nodiscard]] auto sample_coarse_edge_or_corner(const smooth_boundary_neighbor& source,
                                                glm::dvec3                      world_position) noexcept -> float {
    const glm::dvec3 coarse_origin = terrain_system::chunk_origin_in_meters(source.id);
    const double     coarse_cell   = terrain_system::cell_size_in_meters(source.id.lod);
    const glm::dvec3 lattice       = glm::clamp(
        (world_position - coarse_origin) / coarse_cell,
        glm::dvec3{0.0},
        glm::dvec3{static_cast<double>(k_chunk_size_in_cells)});

    std::array<int, 3>    cell{};
    std::array<double, 3> fraction{};
    for (int axis = 0; axis < 3; ++axis) {
        cell[static_cast<size_t>(axis)] = std::clamp(
            static_cast<int>(std::floor(lattice[axis])),
            0,
            static_cast<int>(k_chunk_size_in_cells) - 1);
        fraction[static_cast<size_t>(axis)] = std::clamp(
            lattice[axis] - static_cast<double>(cell[static_cast<size_t>(axis)]),
            0.0,
            1.0);
    }

    const auto at = [&](int dx, int dy, int dz) {
        return source.snapshot.signed_distance_at(cell[2] + dz,
                                                  cell[1] + dy,
                                                  cell[0] + dx,
                                                  source.id.lod);
    };
    const float x00 = std::lerp(at(0, 0, 0), at(1, 0, 0), static_cast<float>(fraction[0]));
    const float x10 = std::lerp(at(0, 1, 0), at(1, 1, 0), static_cast<float>(fraction[0]));
    const float x01 = std::lerp(at(0, 0, 1), at(1, 0, 1), static_cast<float>(fraction[0]));
    const float x11 = std::lerp(at(0, 1, 1), at(1, 1, 1), static_cast<float>(fraction[0]));
    const float y0  = std::lerp(x00, x10, static_cast<float>(fraction[1]));
    const float y1  = std::lerp(x01, x11, static_cast<float>(fraction[1]));
    return std::lerp(y0, y1, static_cast<float>(fraction[2]));
}

// Combines self_id's own field with whichever boundary_neighbors apply at (x,y,z). On a shared face
// the coarse face field replaces the own field, so the fine triangulation refines the coarse one
// exactly. Inward, the own field is shifted by the coarse-minus-own difference at the face point
// straight out, fading over half a chunk. Same-LOD chunks beside each other read that difference
// from the lattice line they share, so they agree on their shared face; a coarse extrapolation
// would differ between two coarse chunks there and crack. An edge or corner neighbor only ever
// owns the exact shared lattice line/point. Where more than one neighbor could apply at the same
// lattice point, the coarsest one wins -- every chunk touching that point independently reaches
// the same neighbor-selection decision (it is a pure function of should_render, not of arrival
// order), so they all bake in the identical value.
[[nodiscard]] auto sample_smooth_sdf(const terrain_mesh_input& input,
                                     int                       lod,
                                     int                       z,
                                     int                       y,
                                     int                       x) noexcept -> float {
    float                    sdf = input.self.signed_distance_at(z, y, x, lod);
    const std::array<int, 3> coordinate{x, y, z};
    const glm::dvec3         self_origin = terrain_system::chunk_origin_in_meters(input.self_id);
    const double             self_cell   = terrain_system::cell_size_in_meters(lod);
    const double             self_span   = terrain_system::chunk_span_in_meters(lod);

    constexpr int transition_blend_layers = static_cast<int>(k_chunk_size_in_cells) / 2;
    int           exact_lod               = -1;
    float         exact_coarse_sum        = 0.0f;
    int           exact_coarse_count      = 0;
    int           blend_lod               = -1;
    float         weighted_coarse         = 0.0f;
    float         total_weight            = 0.0f;
    float         strongest_weight        = 0.0f;
    for (const smooth_boundary_neighbor& source : input.boundary_neighbors) {
        int contact_axes  = 0;
        int layers_inward = 0;
        int fixed_axis    = 0;
        for (int axis = 0; axis < 3; ++axis) {
            const int direction = source.contact_direction[static_cast<size_t>(axis)];
            if (direction == 0)
                continue;
            ++contact_axes;
            fixed_axis         = axis;
            const int boundary = direction < 0 ? 0 : static_cast<int>(k_chunk_size_in_cells);
            layers_inward      = std::max(
                layers_inward,
                std::abs(coordinate[static_cast<size_t>(axis)] - boundary));
        }

        const int allowed_layers = contact_axes == 1 ? transition_blend_layers : 0;
        if (contact_axes == 0 || layers_inward > allowed_layers)
            continue;

        glm::dvec3 world_position = self_origin + glm::dvec3{x * self_cell, y * self_cell, z * self_cell};
        for (int axis = 0; axis < 3; ++axis) {
            const int direction = source.contact_direction[static_cast<size_t>(axis)];
            if (direction != 0)
                world_position[axis] = self_origin[axis] + (direction < 0 ? 0.0 : self_span);
        }
        float target = contact_axes == 1 ? sample_coarse_face(source, world_position, fixed_axis) : sample_coarse_edge_or_corner(source, world_position);
        if (layers_inward > 0) {
            std::array<int, 3> face                = coordinate;
            face[static_cast<size_t>(fixed_axis)]  = source.contact_direction[static_cast<size_t>(fixed_axis)] < 0 ? 0 : static_cast<int>(k_chunk_size_in_cells);
            target                                += sdf - input.self.signed_distance_at(face[2], face[1], face[0], lod);
        }
        if (layers_inward == 0) {
            if (source.id.lod < exact_lod)
                continue;
            if (source.id.lod > exact_lod) {
                exact_lod          = source.id.lod;
                exact_coarse_sum   = 0.0f;
                exact_coarse_count = 0;
            }
            exact_coarse_sum += target;
            ++exact_coarse_count;
            continue;
        }
        if (source.id.lod < blend_lod)
            continue;
        if (source.id.lod > blend_lod) {
            blend_lod        = source.id.lod;
            weighted_coarse  = 0.0f;
            total_weight     = 0.0f;
            strongest_weight = 0.0f;
        }
        const float t       = static_cast<float>(layers_inward) / static_cast<float>(transition_blend_layers);
        const float weight  = 1.0f - t * t * (3.0f - 2.0f * t);
        weighted_coarse    += target * weight;
        total_weight       += weight;
        strongest_weight    = std::max(strongest_weight, weight);
    }
    if (exact_coarse_count > 0) {
        sdf = exact_coarse_sum / static_cast<float>(exact_coarse_count);
    } else if (total_weight > 0.0f) {
        const float coarse_sdf  = weighted_coarse / total_weight;
        sdf                    += (coarse_sdf - sdf) * strongest_weight;
    }
    return sdf;
}

[[nodiscard]] auto build_smooth_terrain_mesh(const terrain_mesh_input& input, int lod) -> cpu_mesh {
    cpu_mesh mesh;
    if (input.self.m_content != terrain_system::chunk_content::surface || !input.self.m_surface)
        return mesh;

    constexpr size_t vertex_side  = k_chunk_size_in_cells + 1;
    const auto       sample_index = [](int z, int y, int x) {
        return (static_cast<size_t>(z) * vertex_side + static_cast<size_t>(y)) * vertex_side +
               static_cast<size_t>(x);
    };
    std::vector<float> field(vertex_side * vertex_side * vertex_side);
    {
        perf_zone_cpu zone("terrain:mesh_sample_field");
        for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z)
            for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y)
                for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x)
                    field[sample_index(z, y, x)] = sample_smooth_sdf(input, lod, z, y, x);
    }
    auto welded = terrain_system::polygonize_lattice(field, static_cast<float>(terrain_system::cell_size_in_meters(lod)));
    if (welded.positions.empty())
        return mesh;
    perf_zone_cpu zone("terrain:mesh_pack");
    const size_t  vertex_count = welded.positions.size();
    mesh.vertices().set_colors(terrain_colors(input, lod, welded.positions));
    mesh.vertices().set_positions(std::move(welded.positions));
    mesh.vertices().set_normals(std::move(welded.normals));
    mesh.vertices().set_tangents(std::vector<glm::vec4>(vertex_count, {1.0f, 0.0f, 0.0f, 1.0f}));
    mesh.vertices().set_texcoords0(std::vector<glm::vec2>(vertex_count, {0.0f, 0.0f}));
    mesh.set_index_data(std::make_shared<cpu_mesh_index>(std::move(welded.indices)));
    return mesh;
}

} // namespace

auto build_terrain_mesh(const terrain_mesh_input& input, int lod, terrain_mesh_algorithm algorithm) -> cpu_mesh {
    perf_zone_cpu zone(algorithm == terrain_mesh_algorithm::cubic ? "terrain:mesh_cubic" : "terrain:mesh_smooth",
                       std::source_location::current(),
                       {.lod = lod, .chunk_x = input.self_id.x, .chunk_y = input.self_id.y, .chunk_z = input.self_id.z, .revision = input.self.m_version});
    switch (algorithm) {
    case terrain_mesh_algorithm::cubic:
        return build_cubic_terrain_mesh(input, lod);
    case terrain_mesh_algorithm::smooth:
        return build_smooth_terrain_mesh(input, lod);
    }
    return {};
}


} // namespace terrain_render
} // namespace graphics
