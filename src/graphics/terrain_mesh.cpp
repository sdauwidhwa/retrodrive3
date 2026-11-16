#include "graphics/terrain_mesh.hpp"

#include "graphics/cpu/mesh.hpp"
#include "log/log.hpp"
#include "perf/zone_marker.hpp"

#include <bit>
#include <limits>
#include <map>

namespace terrain_render {

namespace {

using terrain_system::k_chunk_size_in_cells;

struct manifold_stats {
    size_t triangles{};
    size_t non_manifold_edges{};
};

[[nodiscard]] auto compute_manifold_stats(const cpu_mesh& mesh) -> manifold_stats {
    const auto positions = mesh.vertices().positions();
    const auto indices   = mesh.indices().indices();
    const auto round_key = [](glm::vec3 point) {
        return std::array<int64_t, 3>{std::llround(point.x * 1000.0f),
                                      std::llround(point.y * 1000.0f),
                                      std::llround(point.z * 1000.0f)};
    };
    std::map<std::pair<std::array<int64_t, 3>, std::array<int64_t, 3>>, int> edges;
    for (size_t triangle = 0; triangle < indices.size(); triangle += 3) {
        for (int edge = 0; edge < 3; ++edge) {
            auto a = round_key(positions[indices[triangle + static_cast<size_t>(edge)]]);
            auto b = round_key(positions[indices[triangle + static_cast<size_t>((edge + 1) % 3)]]);
            if (b < a)
                std::swap(a, b);
            ++edges[{a, b}];
        }
    }
    size_t non_manifold = 0;
    for (const auto& [edge, count] : edges)
        non_manifold += count != 2 ? 1 : 0;
    return {indices.size() / 3, non_manifold};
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
    mesh.vertices().set_positions(std::move(positions));
    mesh.vertices().set_normals(std::move(normals));
    mesh.vertices().set_tangents(std::vector<glm::vec4>(vertex_count, {1.0f, 0.0f, 0.0f, 1.0f}));
    mesh.vertices().set_texcoords0(std::vector<glm::vec2>(vertex_count, {0.0f, 0.0f}));
    mesh.set_index_data(std::make_shared<cpu_mesh_index>(std::move(indices)));
    return mesh;
}

// --- smooth (marching-tetrahedra) mesher ---------------------------------------------------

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

auto emit_triangle(std::vector<glm::vec3>& positions,
                   std::vector<glm::vec3>& normals,
                   glm::vec3               p0,
                   glm::vec3               p1,
                   glm::vec3               p2,
                   glm::vec3               outward_hint) -> void {
    glm::vec3 normal = glm::cross(p1 - p0, p2 - p0);
    if (glm::dot(normal, outward_hint) < 0.0f) {
        std::swap(p1, p2);
        normal = -normal;
    }
    const float length = glm::length(normal);
    if (length <= 1e-8f)
        return;
    normal /= length;
    positions.insert(positions.end(), {p0, p1, p2});
    normals.insert(normals.end(), 3, normal);
}

auto polygonize_tetrahedron(const std::array<tet_vertex, 4>& vertices,
                            std::vector<glm::vec3>&          positions,
                            std::vector<glm::vec3>&          normals) -> void {
    std::array<bool, 4> solid{};
    glm::vec3           solid_sum{0.0f};
    glm::vec3           open_sum{0.0f};
    int                 solid_count = 0;
    for (int i = 0; i < 4; ++i) {
        solid[i]                           = vertices[i].signed_distance <= 0.0f;
        (solid[i] ? solid_sum : open_sum) += vertices[i].position;
        solid_count                       += solid[i] ? 1 : 0;
    }
    if (solid_count == 0 || solid_count == 4)
        return;

    const glm::vec3 outward = open_sum / static_cast<float>(4 - solid_count) -
                              solid_sum / static_cast<float>(solid_count);
    if (solid_count == 1 || solid_count == 3) {
        int lone = -1;
        for (int i = 0; i < 4; ++i) {
            if (solid[i] == (solid_count == 1)) {
                lone = i;
                break;
            }
        }
        std::array<glm::vec3, 3> cut{};
        int                      cut_index = 0;
        for (int i = 0; i < 4; ++i)
            if (i != lone)
                cut[static_cast<size_t>(cut_index++)] = interpolate_edge(vertices[lone], vertices[i]);
        emit_triangle(positions, normals, cut[0], cut[1], cut[2], outward);
        return;
    }

    std::array<int, 2> inside{};
    std::array<int, 2> outside{};
    int                inside_count  = 0;
    int                outside_count = 0;
    for (int i = 0; i < 4; ++i) {
        if (solid[i])
            inside[static_cast<size_t>(inside_count++)] = i;
        else
            outside[static_cast<size_t>(outside_count++)] = i;
    }

    const glm::vec3 p_ac = interpolate_edge(vertices[inside[0]], vertices[outside[0]]);
    const glm::vec3 p_bc = interpolate_edge(vertices[inside[1]], vertices[outside[0]]);
    const glm::vec3 p_bd = interpolate_edge(vertices[inside[1]], vertices[outside[1]]);
    const glm::vec3 p_ad = interpolate_edge(vertices[inside[0]], vertices[outside[1]]);
    emit_triangle(positions, normals, p_ac, p_bc, p_bd, outward);
    emit_triangle(positions, normals, p_ac, p_bd, p_ad, outward);
}

// Samples one lattice-aligned slice of a coarser neighbor at world_position, using the same
// low/low -> high/high diagonal split that polygonize_tetrahedron uses for every cube face (see
// k_cube_tetrahedra above). Bilinear filtering would not match that triangulation exactly (it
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

// The exact shared face uses the coarser chunk's piecewise-linear face field, making the fine
// triangulation an exact refinement of the coarse one. Samples inside the fine chunk need more
// than that face value, though: simply copying the face value through the transition band extrudes
// the contour perpendicular to the seam. A tilted plane becomes a shelf, and curved surfaces can
// fold into conspicuous humps or even acquire a small closed component.
//
// Continue the exact coarse tetrahedron touching the boundary across the boundary. The six-tet
// split above fans around corner 0 -> corner 7. Consequently, on any cube face both adjacent face
// triangles have the same normal derivative: from their shared projected diagonal corner to the
// opposite end of the cube diagonal. Sampling a parallel face at the same (u,v) is not equivalent
// for a non-affine cube and produces a visible derivative discontinuity even though the zero
// crossing itself remains continuous.
[[nodiscard]] auto sample_coarse_face_extension(const smooth_boundary_neighbor& source,
                                                glm::dvec3                      boundary_position,
                                                int                             fixed_axis,
                                                double                          distance_into_fine) noexcept -> float {
    const int direction = source.contact_direction[static_cast<size_t>(fixed_axis)];
    const int boundary  = direction < 0 ? static_cast<int>(k_chunk_size_in_cells) : 0;
    const int inward    = boundary + (direction < 0 ? -1 : 1);

    const float boundary_sdf = sample_coarse_face_slice(source, boundary_position, fixed_axis, boundary);
    if (distance_into_fine <= 0.0)
        return boundary_sdf;

    const glm::dvec3 coarse_origin = terrain_system::chunk_origin_in_meters(source.id);
    const double     coarse_cell   = terrain_system::cell_size_in_meters(source.id.lod);
    const glm::dvec3 lattice       = glm::clamp(
        (boundary_position - coarse_origin) / coarse_cell,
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
    const auto tangential_cell = [&](int axis) {
        return std::clamp(static_cast<int>(std::floor(lattice[axis])),
                          0,
                          static_cast<int>(k_chunk_size_in_cells) - 1);
    };
    const int u0 = tangential_cell(u_axis);
    const int v0 = tangential_cell(v_axis);

    // At the minimum face, corner 7 is the tetrahedra's inward vertex and projects to the
    // high/high face corner. At the maximum face, corner 0 is inward and projects to low/low.
    // Their value difference is the exact one-cell inward derivative of either face tetrahedron.
    std::array<int, 3> projected_coordinate{};
    projected_coordinate[static_cast<size_t>(fixed_axis)] = boundary;
    projected_coordinate[static_cast<size_t>(u_axis)]     = boundary == 0 ? u0 + 1 : u0;
    projected_coordinate[static_cast<size_t>(v_axis)]     = boundary == 0 ? v0 + 1 : v0;
    std::array<int, 3> inward_coordinate                  = projected_coordinate;
    inward_coordinate[static_cast<size_t>(fixed_axis)]    = inward;
    const auto at                                         = [&](const std::array<int, 3>& coordinate) {
        return source.snapshot.signed_distance_at(coordinate[2],
                                                  coordinate[1],
                                                  coordinate[0],
                                                  source.id.lod);
    };
    const float projected_sdf = at(projected_coordinate);
    const float inward_sdf    = at(inward_coordinate);
    const float cells_outward = static_cast<float>(distance_into_fine /
                                                   coarse_cell);
    return boundary_sdf + (projected_sdf - inward_sdf) * cells_outward;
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

// Combines self_id's own field with whichever boundary_neighbors apply at (x,y,z). A face
// neighbor fades in smoothly over a few cells so the seam is not a visible one-cell ridge; an
// edge or corner neighbor only ever owns the exact shared lattice line/point (extending it into
// the volume would create ridges following the LOD border instead of removing them). Where more
// than one neighbor could apply at the same lattice point, the coarsest one wins -- every chunk
// touching that point independently reaches the same neighbor-selection decision (it is a pure
// function of should_render, not of arrival order), so they all bake in the identical value.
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

    constexpr int transition_blend_layers = 4;
    constexpr int exact_derivative_layers = 1;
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
        const float coarse_sdf = contact_axes == 1
                                     ? sample_coarse_face_extension(source,
                                                                    world_position,
                                                                    fixed_axis,
                                                                    layers_inward * self_cell)
                                     : sample_coarse_edge_or_corner(source, world_position);
        if (layers_inward == 0) {
            if (source.id.lod < exact_lod)
                continue;
            if (source.id.lod > exact_lod) {
                exact_lod          = source.id.lod;
                exact_coarse_sum   = 0.0f;
                exact_coarse_count = 0;
            }
            exact_coarse_sum += coarse_sdf;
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
        // Marching tetrahedra is piecewise linear between lattice layers. Holding the exact coarse
        // extension through the first fine layer makes the first fine cell share the coarse
        // tetrahedron's derivative. A smooth weight whose derivative is zero only at the boundary
        // is insufficient here: its first discrete sample would already change that cell's slope.
        const float t       = contact_axes == 1 && layers_inward > exact_derivative_layers
                                  ? static_cast<float>(layers_inward - exact_derivative_layers) /
                                        static_cast<float>(transition_blend_layers - exact_derivative_layers)
                                  : 0.0f;
        const float weight  = 1.0f - t * t * (3.0f - 2.0f * t);
        weighted_coarse    += coarse_sdf * weight;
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

struct welded_mesh_data {
    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> normals;
    std::vector<uint32_t>  indices;
};

struct weld_key {
    int64_t x;
    int64_t y;
    int64_t z;
    auto    operator==(const weld_key&) const noexcept -> bool = default;

    struct hasher {
        [[nodiscard]] auto operator()(const weld_key& key) const noexcept -> size_t {
            const auto mix = [](uint64_t value) {
                value ^= value >> 30;
                value *= 0xbf58476d1ce4e5b9ULL;
                value ^= value >> 27;
                value *= 0x94d049bb133111ebULL;
                return value ^ (value >> 31);
            };
            uint64_t hash = mix(static_cast<uint64_t>(key.x));
            hash          = mix(hash ^ static_cast<uint64_t>(key.y));
            hash          = mix(hash ^ static_cast<uint64_t>(key.z));
            return static_cast<size_t>(hash);
        }
    };
};

[[nodiscard]] auto weld_vertices(std::span<const glm::vec3> raw_positions,
                                 std::span<const glm::vec3> raw_normals,
                                 float                      cell_size) -> welded_mesh_data {
    welded_mesh_data result;
    result.positions.reserve(raw_positions.size() / 2);
    result.normals.reserve(raw_normals.size() / 2);
    result.indices.reserve(raw_positions.size());

    // Store vertex indices in a contiguous open-addressed table. A node-based map allocates
    // separately for every welded vertex, multiplying allocator work across meshing workers.
    // Keys and output order retain the existing quantization and first-occurrence semantics.
    constexpr uint32_t    empty = std::numeric_limits<uint32_t>::max();
    std::vector<weld_key> keys;
    keys.reserve(raw_positions.size() / 2);
    std::vector<uint32_t> lookup(std::bit_ceil(std::max(size_t{16}, raw_positions.size() / 2)), empty);
    const auto            find_slot = [&](const weld_key& key) {
        const size_t mask = lookup.size() - 1;
        size_t       slot = weld_key::hasher{}(key)&mask;
        while (lookup[slot] != empty && keys[lookup[slot]] != key)
            slot = (slot + 1) & mask;
        return slot;
    };
    const double quantization = 1000000.0 / static_cast<double>(cell_size);
    for (size_t i = 0; i < raw_positions.size(); ++i) {
        const glm::vec3 position = raw_positions[i];
        const weld_key  key{std::llround(static_cast<double>(position.x) * quantization),
                            std::llround(static_cast<double>(position.y) * quantization),
                            std::llround(static_cast<double>(position.z) * quantization)};
        size_t          slot  = find_slot(key);
        uint32_t        index = lookup[slot];
        if (index == empty) {
            // Keep at least half the slots empty, including fields with almost no shared vertices.
            if ((keys.size() + 1) * 2 > lookup.size()) {
                lookup.assign(lookup.size() * 2, empty);
                for (size_t vertex = 0; vertex < keys.size(); ++vertex)
                    lookup[find_slot(keys[vertex])] = static_cast<uint32_t>(vertex);
                slot = find_slot(key);
            }
            index = static_cast<uint32_t>(result.positions.size());
            keys.push_back(key);
            lookup[slot] = index;
            result.positions.push_back(position);
            result.normals.push_back(raw_normals[i]);
        } else {
            result.normals[index] += raw_normals[i];
        }
        result.indices.push_back(index);
    }
    for (glm::vec3& normal : result.normals) {
        const float length = glm::length(normal);
        normal             = length > 1e-8f ? normal / length : glm::vec3{0.0f, 0.0f, 1.0f};
    }
    return result;
}

// A tetrahedral lattice has seven positively directed edge types. Two rolling vertex planes
// retain every edge shared with the next Z slice, using O(side^2) scratch rather than a hash
// lookup and triangle soup. Exact zero samples share one vertex across all incident edge types.
struct indexed_surface {
    static constexpr size_t   side  = k_chunk_size_in_cells + 1;
    static constexpr size_t   plane = side * side;
    static constexpr uint32_t empty = std::numeric_limits<uint32_t>::max();
    welded_mesh_data          mesh;
    std::vector<uint32_t>     edges = std::vector<uint32_t>(2 * plane * 7, empty);
    std::vector<uint32_t>     zeros = std::vector<uint32_t>(2 * plane, empty);
    std::vector<uint8_t>      used;

    auto begin_slice(int z) -> void {
        if (z == 0)
            return;
        const size_t first = static_cast<size_t>((z + 1) % 2) * plane;
        std::fill_n(edges.begin() + first * 7, plane * 7, empty);
        std::fill_n(zeros.begin() + first, plane, empty);
    }
    auto edge(const tet_vertex& first, const tet_vertex& second) -> uint32_t {
        const auto&  a         = first.sample < second.sample ? first : second;
        const auto&  b         = first.sample < second.sample ? second : first;
        const size_t delta     = b.sample - a.sample;
        const size_t direction = delta % side + 2 * ((delta / side) % side) + 4 * (delta / plane);
        auto&        cached    = edges[(a.sample % (2 * plane)) * 7 + direction - 1];
        if (cached != empty)
            return cached;
        uint32_t* zero = a.signed_distance == 0 ? &zeros[a.sample % (2 * plane)] : b.signed_distance == 0 ? &zeros[b.sample % (2 * plane)]
                                                                                                          : nullptr;
        if (zero && *zero != empty)
            return cached = *zero;
        cached = static_cast<uint32_t>(mesh.positions.size());
        mesh.positions.push_back(interpolate_edge(a, b));
        mesh.normals.push_back({0, 0, 0});
        used.push_back(0);
        if (zero)
            *zero = cached;
        return cached;
    }
    auto triangle(uint32_t a, uint32_t b, uint32_t c, glm::vec3 outward) -> void {
        glm::vec3 normal = glm::cross(mesh.positions[b] - mesh.positions[a], mesh.positions[c] - mesh.positions[a]);
        if (glm::dot(normal, outward) < 0) {
            std::swap(b, c);
            normal = -normal;
        }
        const float length = glm::length(normal);
        if (length <= 1e-8f)
            return;
        normal /= length;
        for (const auto index : {a, b, c}) {
            mesh.normals[index] += normal;
            used[index]          = 1;
            mesh.indices.push_back(index);
        }
    }
    auto finish() -> void {
        // Degenerate cuts may have requested vertices without emitting a triangle.
        if (std::ranges::find(used, uint8_t{0}) != used.end()) {
            std::vector<uint32_t> remap(used.size());
            size_t                next = 0;
            for (size_t i = 0; i < used.size(); ++i) {
                if (!used[i])
                    continue;
                remap[i]             = static_cast<uint32_t>(next);
                mesh.positions[next] = mesh.positions[i];
                mesh.normals[next++] = mesh.normals[i];
            }
            mesh.positions.resize(next);
            mesh.normals.resize(next);
            for (auto& index : mesh.indices)
                index = remap[index];
        }
        for (auto& normal : mesh.normals) {
            const float length = glm::length(normal);
            normal             = length > 1e-8f ? normal / length : glm::vec3{0, 0, 1};
        }
    }
};

auto polygonize_indexed_tetrahedron(const std::array<tet_vertex, 4>& vertices, indexed_surface& surface) -> void {
    std::array<int, 4> inside{}, outside{};
    int                solid_count = 0, open_count = 0;
    glm::vec3          solid_sum{0}, open_sum{0};
    for (int i = 0; i < 4; ++i) {
        if (vertices[i].signed_distance <= 0) {
            inside[solid_count++]  = i;
            solid_sum             += vertices[i].position;
        } else {
            outside[open_count++]  = i;
            open_sum              += vertices[i].position;
        }
    }
    if (!solid_count || !open_count)
        return;
    const auto outward = open_sum / static_cast<float>(open_count) - solid_sum / static_cast<float>(solid_count);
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

[[nodiscard]] auto build_smooth_terrain_mesh(const terrain_mesh_input& input, int lod, bool reference = false) -> cpu_mesh {
    cpu_mesh mesh;
    if (input.self.m_content != terrain_system::chunk_content::surface || !input.self.m_surface)
        return mesh;

    const float            cell_size = static_cast<float>(terrain_system::cell_size_in_meters(lod));
    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> normals;
    indexed_surface        surface;
    const size_t           reserve = k_chunk_size_in_cells * k_chunk_size_in_cells * 16;
    surface.mesh.positions.reserve(reserve);
    surface.mesh.normals.reserve(reserve);
    surface.mesh.indices.reserve(reserve * 6);
    if (reference) {
        positions.reserve(reserve * 6);
        normals.reserve(reserve * 6);
    }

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

    {
        perf_zone_cpu zone("terrain:mesh_polygonize");
        for (int z = 0; z < static_cast<int>(k_chunk_size_in_cells); ++z) {
            surface.begin_slice(z);
            for (int y = 0; y < static_cast<int>(k_chunk_size_in_cells); ++y) {
                for (int x = 0; x < static_cast<int>(k_chunk_size_in_cells); ++x) {
                    std::array<float, 8> sdf{};
                    uint8_t              solid_mask = 0;
                    for (int corner = 0; corner < 8; ++corner) {
                        const auto offset = corner_offset(corner);
                        sdf[static_cast<size_t>(corner)] =
                            field[sample_index(z + offset[2], y + offset[1], x + offset[0])];
                        if (sdf[static_cast<size_t>(corner)] <= 0.0f)
                            solid_mask |= static_cast<uint8_t>(1u << corner);
                    }
                    if (solid_mask == 0 || solid_mask == 0xff)
                        continue;

                    std::array<tet_vertex, 8> corners{};
                    for (int corner = 0; corner < 8; ++corner) {
                        const auto offset                    = corner_offset(corner);
                        corners[static_cast<size_t>(corner)] = {
                            .position        = glm::vec3{static_cast<float>(x + offset[0]),
                                                         static_cast<float>(y + offset[1]),
                                                         static_cast<float>(z + offset[2])}
                                     *
                                               cell_size,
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
                        if (reference)
                            polygonize_tetrahedron(vertices, positions, normals);
                        else
                            polygonize_indexed_tetrahedron(vertices, surface);
                    }
                }
            }
        }
    }

    welded_mesh_data welded;
    if (reference) {
        perf_zone_cpu zone("terrain:mesh_weld_reference");
        welded = weld_vertices(positions, normals, cell_size);
    } else {
        perf_zone_cpu zone("terrain:mesh_finalize");
        surface.finish();
        welded = std::move(surface.mesh);
    }
    if (welded.positions.empty())
        return mesh;
    perf_zone_cpu zone("terrain:mesh_pack");
    const size_t  vertex_count = welded.positions.size();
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

auto run_debug_self_check(uint64_t seed) -> void {
    using namespace terrain_system;
    log_info("terrain mesh self-check: starting (seed={})", seed);

    // Compare the accelerated weld against an independent ordered-map reference, including
    // negative coordinates, quantization ties, repeated positions, cancellation, and table growth.
    const auto check_weld = [](std::span<const glm::vec3> positions, std::span<const glm::vec3> normals, float cell_size) {
        welded_mesh_data                           expected;
        std::map<std::array<int64_t, 3>, uint32_t> reference;
        const double                               quantization = 1000000.0 / static_cast<double>(cell_size);
        for (size_t i = 0; i < positions.size(); ++i) {
            const auto                   position = positions[i];
            const std::array<int64_t, 3> key{
                std::llround(static_cast<double>(position.x) * quantization),
                std::llround(static_cast<double>(position.y) * quantization),
                std::llround(static_cast<double>(position.z) * quantization)};
            const auto [it, inserted] = reference.try_emplace(key, static_cast<uint32_t>(expected.positions.size()));
            if (inserted) {
                expected.positions.push_back(position);
                expected.normals.push_back(normals[i]);
            } else
                expected.normals[it->second] += normals[i];
            expected.indices.push_back(it->second);
        }
        for (auto& normal : expected.normals) {
            const auto length = glm::length(normal);
            normal            = length > 1e-8f ? normal / length : glm::vec3{0, 0, 1};
        }
        const auto actual = weld_vertices(positions, normals, cell_size);
        if (actual.positions != expected.positions || actual.normals != expected.normals || actual.indices != expected.indices)
            throw std::runtime_error("terrain vertex welding differs from reference");
    };
    check_weld({}, {}, 0.25f);
    std::vector<glm::vec3> weld_positions, weld_normals;
    for (int i = 0; i < 4096; ++i) {
        weld_positions.push_back({static_cast<float>(i - 2048), static_cast<float>(i % 17), static_cast<float>(i % 31)});
        weld_normals.push_back({1, 0, 0});
    }
    check_weld(weld_positions, weld_normals, 0.25f);
    for (int i = 0; i < 4096; ++i) {
        weld_positions.push_back(weld_positions[static_cast<size_t>(i)]);
        weld_normals.push_back({-1, 0, 0});
    }
    for (const float offset : {-1.0f, -0.5f, -0.25f, 0.0f, 0.25f, 0.5f, 1.0f}) {
        weld_positions.push_back({offset * 0.25e-6f, 0, 0});
        weld_normals.push_back({0, 1, 0});
    }
    check_weld(weld_positions, weld_normals, 0.25f);
    check_weld(weld_positions, weld_normals, 4096.0f);

    auto            payload = std::make_shared<chunk_surface_data>();
    constexpr float center  = static_cast<float>(k_chunk_size_in_cells) * 0.5f;
    constexpr float radius  = static_cast<float>(k_chunk_size_in_cells) * 0.3125f;
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z)
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y)
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x) {
                const float sdf = glm::length(glm::vec3{x - center, y - center, z - center}) - radius;
                payload->signed_distance.data[z][y][x] =
                    static_cast<int16_t>(std::lround(sdf * k_sdf_units_per_cell));
            }
    for (int z = 0; z < static_cast<int>(k_chunk_size_in_cells); ++z)
        for (int y = 0; y < static_cast<int>(k_chunk_size_in_cells); ++y)
            for (int x = 0; x < static_cast<int>(k_chunk_size_in_cells); ++x) {
                double fraction_sum = 0.0;
                for (int dz = 0; dz < 2; ++dz)
                    for (int dy = 0; dy < 2; ++dy)
                        for (int dx = 0; dx < 2; ++dx)
                            fraction_sum += payload->signed_distance.data[z + dz][y + dy][x + dx] <= 0 ? 1.0 : 0.0;
                payload->density.data[z][y][x] = static_cast<uint8_t>(std::lround(fraction_sum / 8.0 * 255.0));
            }
    chunk sphere{.m_content = chunk_content::surface, .m_surface = std::move(payload)};

    const cpu_mesh       cubic_sphere_mesh = build_terrain_mesh({.self = sphere}, 0, terrain_mesh_algorithm::cubic);
    const manifold_stats cubic_stats       = compute_manifold_stats(cubic_sphere_mesh);
    log_info("terrain mesh self-check: cubic sphere -> {} triangles, {} non-manifold edges (expect >0, 0)",
             cubic_stats.triangles,
             cubic_stats.non_manifold_edges);

    const auto check_indexed = [](const terrain_mesh_input& input, int lod) {
        const auto indexed          = build_smooth_terrain_mesh(input, lod);
        const auto reference        = build_smooth_terrain_mesh(input, lod, true);
        const auto actual_indices   = indexed.indices().indices();
        const auto expected_indices = reference.indices().indices();
        if (actual_indices.size() != expected_indices.size())
            throw std::runtime_error("indexed terrain changed triangle count");
        const float tolerance = static_cast<float>(cell_size_in_meters(lod)) * 8e-6f;
        for (size_t i = 0; i < actual_indices.size(); ++i) {
            const auto actual   = indexed.vertices().positions()[actual_indices[i]];
            const auto expected = reference.vertices().positions()[expected_indices[i]];
            if (glm::length(actual - expected) > tolerance)
                throw std::runtime_error("indexed terrain changed surface geometry");
        }
        for (const auto normal : indexed.vertices().normals())
            if (!std::isfinite(normal.x) || !std::isfinite(normal.y) || !std::isfinite(normal.z) || std::abs(glm::length(normal) - 1) > 1e-4f)
                throw std::runtime_error("indexed terrain produced an invalid normal");
    };
    check_indexed({.self = sphere}, 0);
    auto plane = std::make_shared<chunk_surface_data>();
    for (size_t z = 0; z < k_chunk_size_in_vertices; ++z)
        for (size_t y = 0; y < k_chunk_size_in_vertices; ++y)
            for (size_t x = 0; x < k_chunk_size_in_vertices; ++x)
                plane->signed_distance.data[z][y][x] = static_cast<int16_t>((static_cast<int>(x) - static_cast<int>(k_chunk_size_in_cells / 2)) * 256);
    check_indexed({
                      .self = {.m_content = chunk_content::surface, .m_surface = plane}
    },
                  0);
    check_indexed({
                      .self = {.m_content = chunk_content::surface, .m_surface = plane}
    },
                  14);

    const cpu_mesh       smooth_sphere_mesh = build_terrain_mesh({.self = sphere}, 0, terrain_mesh_algorithm::smooth);
    const manifold_stats smooth_stats       = compute_manifold_stats(smooth_sphere_mesh);
    log_info("terrain mesh self-check: smooth sphere -> {} triangles, {} non-manifold edges (expect >0, 0)",
             smooth_stats.triangles,
             smooth_stats.non_manifold_edges);

    // A single solid cell in an otherwise-empty chunk must produce exactly one exposed cube: 6
    // faces, 12 triangles, entirely closed (0 non-manifold edges) -- the minimal case that would
    // catch a face-winding, face-culling, or index-buffer mistake in the cube mesher itself.
    auto single_cell_payload = std::make_shared<chunk_surface_data>();
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z)
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y)
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x)
                single_cell_payload->signed_distance.data[z][y][x] = 4096; // far outside (empty)
    for (int dz = 0; dz < 2; ++dz)
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx)
                single_cell_payload->signed_distance.data[10 + dz][10 + dy][10 + dx] = -4096; // inside (solid)
    single_cell_payload->density.data[10][10][10] = 255;
    chunk                single_cell{.m_content = chunk_content::surface, .m_surface = std::move(single_cell_payload)};
    const cpu_mesh       single_cell_mesh  = build_terrain_mesh({.self = single_cell}, 0, terrain_mesh_algorithm::cubic);
    const manifold_stats single_cell_stats = compute_manifold_stats(single_cell_mesh);
    log_info("terrain mesh self-check: single solid cell -> {} triangles, {} non-manifold edges "
             "(expect 12, 0)",
             single_cell_stats.triangles,
             single_cell_stats.non_manifold_edges);

    // A LOD0 chunk immediately to the right of a LOD1 chunk must inherit the LOD1 field on its
    // negative-X face. This directly verifies the coordinate mapping used to close mixed-LOD
    // boundaries, including a non-axis-aligned contour on that face.
    const chunk_id coarse_id{.lod = 1, .z = 0, .y = 0, .x = 0};
    const chunk_id fine_id{.lod = 0, .z = 0, .y = 0, .x = 2};
    auto           coarse_payload = std::make_shared<chunk_surface_data>();
    auto           fine_payload   = std::make_shared<chunk_surface_data>();
    const double   coarse_cell    = cell_size_in_meters(coarse_id.lod);
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y) {
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x) {
                // Include a component normal to the shared face. A correct transition preserves
                // this tilted plane throughout the blend band; copying only the face value inward
                // would incorrectly flatten that component into a shelf.
                const double sdf                              = (x * coarse_cell - chunk_span_in_meters(coarse_id.lod)) * 0.5 +
                                                                y * coarse_cell + z * coarse_cell * 0.375 - 6.0;
                coarse_payload->signed_distance.data[z][y][x] = static_cast<int16_t>(
                    std::lround(sdf / coarse_cell * k_sdf_units_per_cell));
                const double fine_cell                      = cell_size_in_meters(fine_id.lod);
                const double fine_sdf                       = x * fine_cell * 0.5 + y * fine_cell +
                                                              z * fine_cell * 0.375 - 6.0;
                fine_payload->signed_distance.data[z][y][x] = static_cast<int16_t>(
                    std::lround(fine_sdf / fine_cell * k_sdf_units_per_cell));
            }
        }
    }
    chunk                          coarse{.m_content = chunk_content::surface, .m_surface = coarse_payload};
    chunk                          fine{.m_content = chunk_content::surface, .m_surface = fine_payload};
    const smooth_boundary_neighbor face_source{
        .id                = coarse_id,
        .snapshot          = coarse,
        .contact_direction = {-1, 0, 0}
    };
    terrain_mesh_input transition_input{.self_id = fine_id, .self = fine};
    transition_input.boundary_neighbors.push_back(face_source);
    double max_face_error = 0.0;
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y) {
            const glm::dvec3 point    = chunk_origin_in_meters(fine_id) +
                                        glm::dvec3{0.0,
                                                   y * cell_size_in_meters(fine_id.lod),
                                                   z * cell_size_in_meters(fine_id.lod)};
            const float      expected = sample_coarse_face(face_source, point, 0);
            const float      actual   = sample_smooth_sdf(transition_input, fine_id.lod, z, y, 0);
            max_face_error            = std::max(max_face_error,
                                                 std::abs(static_cast<double>(expected - actual)));
        }
    }
    log_info("terrain mesh self-check: mixed-LOD shared-face scalar max error = {:.6f}m (expect 0)",
             max_face_error);

    double max_transition_band_error = 0.0;
    for (int x = 0; x <= 4; ++x) {
        for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
            for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y) {
                const float expected      = fine.signed_distance_at(z, y, x, fine_id.lod);
                const float actual        = sample_smooth_sdf(transition_input, fine_id.lod, z, y, x);
                max_transition_band_error = std::max(
                    max_transition_band_error,
                    std::abs(static_cast<double>(expected - actual)));
            }
        }
    }
    log_info("terrain mesh self-check: affine mixed-LOD transition-band max error = {:.6f}m (expect 0)",
             max_transition_band_error);

    // A non-affine coarse cube distinguishes the actual face tetrahedron derivative from the old
    // parallel-slice estimate. Make the fine field deliberately unrelated as well: the first fine
    // layer must still be the exact continuation of the coarse tetrahedron, because blending there
    // would change the piecewise-linear surface derivative at the seam.
    auto derivative_coarse_payload = std::make_shared<chunk_surface_data>();
    auto derivative_fine_payload   = std::make_shared<chunk_surface_data>();
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y) {
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x) {
                derivative_coarse_payload->signed_distance.data[z][y][x] = static_cast<int16_t>(
                    -12000 + 53 * x + 7 * y * y + 5 * z * z + 3 * y * z);
                derivative_fine_payload->signed_distance.data[z][y][x] = static_cast<int16_t>(
                    8000 - 11 * x + 17 * y - 19 * z);
            }
        }
    }
    const chunk derivative_coarse{
        .m_content = chunk_content::surface,
        .m_surface = derivative_coarse_payload,
    };
    const chunk derivative_fine{
        .m_content = chunk_content::surface,
        .m_surface = derivative_fine_payload,
    };
    const smooth_boundary_neighbor derivative_source{
        .id                = coarse_id,
        .snapshot          = derivative_coarse,
        .contact_direction = {-1, 0, 0},
    };
    terrain_mesh_input derivative_input{.self_id = fine_id, .self = derivative_fine};
    derivative_input.boundary_neighbors.push_back(derivative_source);
    double       max_derivative_error = 0.0;
    const double fine_cell            = cell_size_in_meters(fine_id.lod);
    for (int z = 1; z < static_cast<int>(k_chunk_size_in_cells); z += 2) {
        for (int y = 1; y < static_cast<int>(k_chunk_size_in_cells); y += 2) {
            const glm::dvec3 boundary_point = chunk_origin_in_meters(fine_id) +
                                              glm::dvec3{0.0, y * fine_cell, z * fine_cell};
            const glm::dvec3 coarse_lattice =
                (boundary_point - chunk_origin_in_meters(coarse_id)) / coarse_cell;
            const int   coarse_y  = static_cast<int>(std::floor(coarse_lattice.y));
            const int   coarse_z  = static_cast<int>(std::floor(coarse_lattice.z));
            const float projected = derivative_coarse.signed_distance_at(
                coarse_z,
                coarse_y,
                static_cast<int>(k_chunk_size_in_cells),
                coarse_id.lod);
            const float inward = derivative_coarse.signed_distance_at(
                coarse_z,
                coarse_y,
                static_cast<int>(k_chunk_size_in_cells) - 1,
                coarse_id.lod);
            const float expected_delta  = (projected - inward) * static_cast<float>(fine_cell / coarse_cell);
            const float actual_boundary = sample_smooth_sdf(derivative_input, fine_id.lod, z, y, 0);
            const float actual_first    = sample_smooth_sdf(derivative_input, fine_id.lod, z, y, 1);
            max_derivative_error        = std::max(
                max_derivative_error,
                std::abs(static_cast<double>((actual_first - actual_boundary) - expected_delta)));
        }
    }
    log_info("terrain mesh self-check: non-affine mixed-LOD first-cell derivative max error = {:.6f}m "
             "(expect 0)",
             max_derivative_error);

    // At the fine chunk's negative-X/negative-Y edge, a LOD2 neighbor must win over the LOD1 face
    // neighbor. This is a genuine two-axis edge contact (contact_axes==2, routed through
    // sample_coarse_edge_or_corner), not a second face.
    const chunk_id edge_coarse_id{.lod = 2, .z = 0, .y = -4, .x = 0};
    auto           edge_coarse_payload = std::make_shared<chunk_surface_data>();
    const double   edge_coarse_cell    = cell_size_in_meters(edge_coarse_id.lod);
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z)
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y)
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x) {
                const double sdf                                   = x * edge_coarse_cell + z * edge_coarse_cell * 0.625 - 20.0;
                edge_coarse_payload->signed_distance.data[z][y][x] = static_cast<int16_t>(
                    std::lround(sdf / edge_coarse_cell * k_sdf_units_per_cell));
            }
    chunk                          edge_coarse{.m_content = chunk_content::surface, .m_surface = edge_coarse_payload};
    const smooth_boundary_neighbor edge_source{
        .id                = edge_coarse_id,
        .snapshot          = edge_coarse,
        .contact_direction = {-1, -1, 0}
    };
    transition_input.boundary_neighbors.push_back(edge_source);
    double max_edge_error = 0.0;
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
        const glm::dvec3 point    = chunk_origin_in_meters(fine_id) +
                                    glm::dvec3{0.0, 0.0, z * cell_size_in_meters(fine_id.lod)};
        const float      expected = sample_coarse_edge_or_corner(edge_source, point);
        const float      actual   = sample_smooth_sdf(transition_input, fine_id.lod, z, 0, 0);
        max_edge_error            = std::max(max_edge_error, std::abs(static_cast<double>(expected - actual)));
    }
    log_info("terrain mesh self-check: mixed-LOD canonical edge scalar max error = {:.6f}m (expect 0)",
             max_edge_error);

    // A genuine three-axis corner: a LOD3 neighbor must win over both the LOD2 edge and the LOD1
    // face at the single shared corner vertex, exercising contact_axes==3 end to end.
    const chunk_id corner_coarse_id{.lod = 3, .z = 0, .y = -8, .x = -8};
    auto           corner_coarse_payload = std::make_shared<chunk_surface_data>();
    const double   corner_coarse_cell    = cell_size_in_meters(corner_coarse_id.lod);
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z)
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y)
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x) {
                const double sdf                                     = x * corner_coarse_cell * 0.4 + y * corner_coarse_cell * 0.3 -
                                                                       z * corner_coarse_cell * 0.5 - 15.0;
                corner_coarse_payload->signed_distance.data[z][y][x] = static_cast<int16_t>(
                    std::lround(sdf / corner_coarse_cell * k_sdf_units_per_cell));
            }
    chunk                          corner_coarse{.m_content = chunk_content::surface, .m_surface = corner_coarse_payload};
    const smooth_boundary_neighbor corner_source{
        .id                = corner_coarse_id,
        .snapshot          = corner_coarse,
        .contact_direction = {-1, -1, -1}
    };
    transition_input.boundary_neighbors.push_back(corner_source);
    const glm::dvec3 corner_point    = chunk_origin_in_meters(fine_id);
    const float      corner_expected = sample_coarse_edge_or_corner(corner_source, corner_point);
    const float      corner_actual   = sample_smooth_sdf(transition_input, fine_id.lod, 0, 0, 0);
    log_info("terrain mesh self-check: mixed-LOD canonical corner scalar error = {:.6f}m (expect 0)",
             std::abs(static_cast<double>(corner_expected - corner_actual)));

    check_indexed(transition_input, fine_id.lod);
    const cpu_mesh transition_mesh        = build_terrain_mesh(transition_input, fine_id.lod, terrain_mesh_algorithm::smooth);
    size_t         vertices_outside_owner = 0;
    const float    fine_span              = static_cast<float>(chunk_span_in_meters(fine_id.lod));
    for (glm::vec3 position : transition_mesh.vertices().positions()) {
        if (position.x < 0.0f || position.y < 0.0f || position.z < 0.0f ||
            position.x > fine_span || position.y > fine_span || position.z > fine_span)
            ++vertices_outside_owner;
    }
    log_info("terrain mesh self-check: mixed-LOD vertices outside owning chunk = {} (expect 0)",
             vertices_outside_owner);
    if (smooth_stats.triangles == 0 || smooth_stats.non_manifold_edges || cubic_stats.triangles == 0 || cubic_stats.non_manifold_edges || single_cell_stats.triangles != 12 || single_cell_stats.non_manifold_edges || vertices_outside_owner)
        throw std::runtime_error("terrain mesh topology self-check failed");
    log_info("terrain mesh self-check: indexed geometry, normals, and topology passed");
}

} // namespace terrain_render
