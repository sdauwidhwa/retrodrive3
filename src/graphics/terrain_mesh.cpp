#include "graphics/terrain_mesh.hpp"

#include "graphics/cpu/mesh.hpp"
#include "log/log.hpp"

#include <map>

namespace terrain_render {

namespace {

using terrain_system::k_chunk_size_in_cells;

[[nodiscard]] constexpr auto corner_offset(int corner) noexcept -> std::array<int, 3> {
    return {corner & 1, (corner >> 1) & 1, (corner >> 2) & 1};
}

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

[[nodiscard]] auto sample_coarse_face(const terrain_transition_source& source,
                                      glm::dvec3                       world_position,
                                      int                              fixed_axis) noexcept -> float {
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
    const int fixed     = std::clamp(static_cast<int>(std::lround(lattice[fixed_axis])),
                                     0,
                                     static_cast<int>(k_chunk_size_in_cells));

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

    // Marching tetrahedra splits every cube face along its low/low -> high/high diagonal. Using
    // that same pair of triangles (instead of bilinear filtering) makes a subdivided fine face an
    // exact refinement of the coarse face's scalar field.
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

[[nodiscard]] auto sample_coarse_edge_or_corner(const terrain_transition_source& source,
                                                glm::dvec3                       world_position) noexcept -> float {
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

[[nodiscard]] auto sample_meshing_sdf(const terrain_mesh_input& input,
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
    int           exact_lod               = -1;
    float         exact_coarse_sum        = 0.0f;
    int           exact_coarse_count      = 0;
    int           blend_lod               = -1;
    float         weighted_coarse         = 0.0f;
    float         total_weight            = 0.0f;
    float         strongest_weight        = 0.0f;
    for (const terrain_transition_source& source : input.coarse_boundary_sources) {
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

        // A face constraint is smoothly faded into the fine field. An edge/corner source only
        // owns the exact shared lattice line/point; extending that constraint into the volume
        // creates the visible ridges that used to follow LOD borders.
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
                                     ? sample_coarse_face(source, world_position, fixed_axis)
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
        const float t       = contact_axes == 1
                                  ? static_cast<float>(layers_inward) / static_cast<float>(transition_blend_layers)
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

struct manifold_stats {
    size_t triangles{};
    size_t non_manifold_edges{};
};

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

    std::unordered_map<weld_key, uint32_t, weld_key::hasher> lookup;
    lookup.reserve(raw_positions.size() / 2);
    const double quantization = 1000000.0 / static_cast<double>(cell_size);
    for (size_t i = 0; i < raw_positions.size(); ++i) {
        const glm::vec3 position = raw_positions[i];
        const weld_key  key{std::llround(static_cast<double>(position.x) * quantization),
                            std::llround(static_cast<double>(position.y) * quantization),
                            std::llround(static_cast<double>(position.z) * quantization)};
        const auto [it, inserted] = lookup.try_emplace(key, static_cast<uint32_t>(result.positions.size()));
        if (inserted) {
            result.positions.push_back(position);
            result.normals.push_back(raw_normals[i]);
        } else {
            result.normals[it->second] += raw_normals[i];
        }
        result.indices.push_back(it->second);
    }
    for (glm::vec3& normal : result.normals) {
        const float length = glm::length(normal);
        normal             = length > 1e-8f ? normal / length : glm::vec3{0.0f, 0.0f, 1.0f};
    }
    return result;
}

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

} // namespace

auto build_terrain_mesh(const terrain_mesh_input& input, int lod) -> cpu_mesh {
    cpu_mesh mesh;
    if (input.self.m_content != terrain_system::chunk_content::surface || !input.self.m_surface)
        return mesh;

    const float            cell_size = static_cast<float>(terrain_system::cell_size_in_meters(lod));
    std::vector<glm::vec3> positions;
    std::vector<glm::vec3> normals;
    positions.reserve(32768);
    normals.reserve(32768);

    // Boundary selection now considers face, edge, and corner sources. Cache each lattice sample
    // once instead of repeating that work for all eight cells incident to an interior vertex.
    constexpr size_t vertex_side  = k_chunk_size_in_cells + 1;
    const auto       sample_index = [](int z, int y, int x) {
        return (static_cast<size_t>(z) * vertex_side + static_cast<size_t>(y)) * vertex_side +
               static_cast<size_t>(x);
    };
    std::vector<float> meshing_sdf(vertex_side * vertex_side * vertex_side);
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z)
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y)
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x)
                meshing_sdf[sample_index(z, y, x)] = sample_meshing_sdf(input, lod, z, y, x);

    for (int z = 0; z < static_cast<int>(k_chunk_size_in_cells); ++z) {
        for (int y = 0; y < static_cast<int>(k_chunk_size_in_cells); ++y) {
            for (int x = 0; x < static_cast<int>(k_chunk_size_in_cells); ++x) {
                std::array<float, 8> sdf{};
                uint8_t              solid_mask = 0;
                for (int corner = 0; corner < 8; ++corner) {
                    const auto offset = corner_offset(corner);
                    sdf[static_cast<size_t>(corner)] =
                        meshing_sdf[sample_index(z + offset[2], y + offset[1], x + offset[0])];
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
                    };
                }
                for (const auto& tetrahedron : k_cube_tetrahedra) {
                    const std::array<tet_vertex, 4> vertices{
                        corners[static_cast<size_t>(tetrahedron[0])],
                        corners[static_cast<size_t>(tetrahedron[1])],
                        corners[static_cast<size_t>(tetrahedron[2])],
                        corners[static_cast<size_t>(tetrahedron[3])],
                    };
                    polygonize_tetrahedron(vertices, positions, normals);
                }
            }
        }
    }

    if (positions.empty())
        return mesh;

    welded_mesh_data welded       = weld_vertices(positions, normals, cell_size);
    const size_t     vertex_count = welded.positions.size();
    mesh.vertices().set_positions(std::move(welded.positions));
    mesh.vertices().set_normals(std::move(welded.normals));
    mesh.vertices().set_tangents(std::vector<glm::vec4>(vertex_count, {1.0f, 0.0f, 0.0f, 1.0f}));
    mesh.vertices().set_texcoords0(std::vector<glm::vec2>(vertex_count, {0.0f, 0.0f}));

    mesh.set_index_data(std::make_shared<cpu_mesh_index>(std::move(welded.indices)));
    return mesh;
}

auto run_debug_self_check(uint64_t seed) -> void {
    using namespace terrain_system;
    log_info("terrain mesh self-check: starting (seed={})", seed);

    auto            payload = std::make_shared<chunk_surface_data>();
    constexpr float center  = 16.0f;
    constexpr float radius  = 10.0f;
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z)
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y)
            for (int x = 0; x <= static_cast<int>(k_chunk_size_in_cells); ++x) {
                const float sdf = glm::length(glm::vec3{x - center, y - center, z - center}) - radius;
                payload->signed_distance.data[z][y][x] =
                    static_cast<int16_t>(std::lround(sdf * k_sdf_units_per_cell));
            }
    chunk                sphere{.m_content = chunk_content::surface, .m_surface = std::move(payload)};
    const cpu_mesh       sphere_mesh = build_terrain_mesh({.self = sphere}, 0);
    const manifold_stats stats       = compute_manifold_stats(sphere_mesh);
    log_info("terrain mesh self-check: sphere -> {} triangles, {} non-manifold edges (expect >0, 0)",
             stats.triangles,
             stats.non_manifold_edges);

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
                const double sdf                              = y * coarse_cell + z * coarse_cell * 0.375 - 6.0;
                coarse_payload->signed_distance.data[z][y][x] = static_cast<int16_t>(
                    std::lround(sdf / coarse_cell * k_sdf_units_per_cell));
                fine_payload->signed_distance.data[z][y][x] = 4096;
            }
        }
    }
    chunk                           coarse{.m_content = chunk_content::surface, .m_surface = coarse_payload};
    chunk                           fine{.m_content = chunk_content::surface, .m_surface = fine_payload};
    const terrain_transition_source source{
        .id                = coarse_id,
        .snapshot          = coarse,
        .contact_direction = {-1, 0, 0}
    };
    terrain_mesh_input transition_input{.self_id = fine_id, .self = fine};
    transition_input.coarse_boundary_sources.push_back(source);
    double max_transition_error = 0.0;
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
        for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y) {
            const glm::dvec3 point    = chunk_origin_in_meters(fine_id) +
                                        glm::dvec3{0.0,
                                                   y * cell_size_in_meters(fine_id.lod),
                                                   z * cell_size_in_meters(fine_id.lod)};
            const float      expected = sample_coarse_face(source, point, 0);
            const float      actual   = sample_meshing_sdf(transition_input, fine_id.lod, z, y, 0);
            max_transition_error      = std::max(max_transition_error,
                                                 std::abs(static_cast<double>(expected - actual)));
        }
    }
    log_info("terrain mesh self-check: mixed-LOD shared-face scalar max error = {:.6f}m (expect 0)",
             max_transition_error);

    // At the fine chunk's negative-X/negative-Y edge, a LOD2 neighbor must win over the LOD1
    // face neighbor. Every mesh incident to that edge therefore evaluates the same canonical
    // scalar instead of letting face-iteration order choose one and opening a corner crack.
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
    chunk                           edge_coarse{.m_content = chunk_content::surface, .m_surface = edge_coarse_payload};
    const terrain_transition_source edge_source{
        .id                = edge_coarse_id,
        .snapshot          = edge_coarse,
        .contact_direction = {0, -1, 0}
    };
    transition_input.coarse_boundary_sources.push_back(edge_source);
    double max_edge_error = 0.0;
    for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
        const glm::dvec3 point    = chunk_origin_in_meters(fine_id) +
                                    glm::dvec3{0.0, 0.0, z * cell_size_in_meters(fine_id.lod)};
        const float      expected = sample_coarse_face(edge_source, point, 1);
        const float      actual   = sample_meshing_sdf(transition_input, fine_id.lod, z, 0, 0);
        max_edge_error            = std::max(max_edge_error, std::abs(static_cast<double>(expected - actual)));
    }
    log_info("terrain mesh self-check: mixed-LOD canonical edge scalar max error = {:.6f}m (expect 0)",
             max_edge_error);

    const cpu_mesh transition_mesh        = build_terrain_mesh(transition_input, fine_id.lod);
    size_t         vertices_outside_owner = 0;
    const float    fine_span              = static_cast<float>(chunk_span_in_meters(fine_id.lod));
    for (glm::vec3 position : transition_mesh.vertices().positions()) {
        if (position.x < 0.0f || position.y < 0.0f || position.z < 0.0f ||
            position.x > fine_span || position.y > fine_span || position.z > fine_span)
            ++vertices_outside_owner;
    }
    log_info("terrain mesh self-check: mixed-LOD vertices outside owning chunk = {} (expect 0)",
             vertices_outside_owner);
    log_info("terrain mesh self-check: done");
}

} // namespace terrain_render
