#include "gameplay/game_state.hpp"

#include "core/thread_pool.hpp"
#include "gameplay/client_state.hpp"
#include "graphics/renderer.hpp"
#include "graphics/terrain_render_manager.hpp"
#include "log/log.hpp"
#include "perf/zone_marker.hpp"
#include "ui/dom_node.hpp"
#include "ui/dom_render.hpp"

namespace terrain_system {

namespace {

[[nodiscard]] constexpr auto hash_mix(uint64_t value) noexcept -> uint64_t {
    value ^= value >> 30;
    value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27;
    value *= 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

[[nodiscard]] auto junction_cell_of(glm::dvec3 position) noexcept -> glm::ivec3 {
    return {static_cast<int>(std::floor(position.x / k_junction_grid_cell_size)),
            static_cast<int>(std::floor(position.y / k_junction_grid_cell_size)),
            static_cast<int>(std::floor(position.z / k_junction_grid_cell_size))};
}

[[nodiscard]] auto junction_center_for_cell(uint64_t seed, glm::ivec3 cell) noexcept -> glm::dvec3 {
    uint64_t hash = seed;
    hash          = hash_mix(hash ^ static_cast<uint64_t>(static_cast<int64_t>(cell.x)));
    hash          = hash_mix(hash ^ static_cast<uint64_t>(static_cast<int64_t>(cell.y)));
    hash          = hash_mix(hash ^ static_cast<uint64_t>(static_cast<int64_t>(cell.z)));
    hash          = hash_mix(hash ^ 0x11ULL);

    const auto jitter_axis = [&](uint64_t salt) {
        hash = hash_mix(hash + salt);
        return (static_cast<double>(hash % 1000000ULL) / 1000000.0) * 0.6 + 0.2;
    };
    return {(static_cast<double>(cell.x) + jitter_axis(1)) * k_junction_grid_cell_size,
            (static_cast<double>(cell.y) + jitter_axis(2)) * k_junction_grid_cell_size,
            (static_cast<double>(cell.z) + jitter_axis(3)) * k_junction_grid_cell_size};
}

[[nodiscard]] auto link_spawns(uint64_t seed, glm::dvec3 a, glm::dvec3 b) noexcept -> bool {
    glm::ivec3 cell_a = junction_cell_of(a);
    glm::ivec3 cell_b = junction_cell_of(b);
    if (std::tie(cell_b.x, cell_b.y, cell_b.z) < std::tie(cell_a.x, cell_a.y, cell_a.z))
        std::swap(cell_a, cell_b);

    uint64_t hash = seed;
    for (int coordinate : {cell_a.x, cell_a.y, cell_a.z, cell_b.x, cell_b.y, cell_b.z})
        hash = hash_mix(hash ^ static_cast<uint64_t>(static_cast<int64_t>(coordinate)));
    hash = hash_mix(hash ^ 0x77ULL);
    return (static_cast<double>(hash % 1000000ULL) / 1000000.0) < k_link_spawn_chance;
}

[[nodiscard]] auto distance_to_link_surface(glm::dvec3 point, glm::dvec3 a, glm::dvec3 b) noexcept -> double {
    const glm::dvec3 ab        = b - a;
    const double     length_sq = glm::dot(ab, ab);
    const double     t         = std::clamp(length_sq > 0.0 ? glm::dot(point - a, ab) / length_sq : 0.0, 0.0, 1.0);
    return glm::distance(point, a + ab * t) - k_link_radius;
}

struct web_primitive {
    glm::dvec3 a;
    glm::dvec3 b;
    double     radius;
};

struct web_bvh_node {
    glm::dvec3 min_corner{};
    glm::dvec3 max_corner{};
    double     max_radius{};
    size_t     begin{};
    size_t     count{};
    int        left{-1};
    int        right{-1};

    [[nodiscard]] auto is_leaf() const noexcept -> bool { return left < 0; }
};

struct web_gather_result {
    lod15_meta_list_junction   junctions;
    lod15_meta_list_links      links;
    std::vector<web_primitive> primitives;
    std::vector<size_t>        primitive_indices;
    std::vector<web_bvh_node>  bvh;
};

[[nodiscard]] auto point_aabb_distance(glm::dvec3 point, glm::dvec3 min_corner, glm::dvec3 max_corner) noexcept -> double {
    const glm::dvec3 closest{std::clamp(point.x, min_corner.x, max_corner.x),
                             std::clamp(point.y, min_corner.y, max_corner.y),
                             std::clamp(point.z, min_corner.z, max_corner.z)};
    return glm::distance(point, closest);
}

auto build_web_bvh_node(web_gather_result& web, size_t begin, size_t end) -> int {
    const int node_index = static_cast<int>(web.bvh.size());
    web.bvh.emplace_back();

    glm::dvec3 min_corner{std::numeric_limits<double>::max()};
    glm::dvec3 max_corner{std::numeric_limits<double>::lowest()};
    glm::dvec3 centroid_min{std::numeric_limits<double>::max()};
    glm::dvec3 centroid_max{std::numeric_limits<double>::lowest()};
    double     max_radius = 0.0;
    for (size_t i = begin; i < end; ++i) {
        const web_primitive& primitive = web.primitives[web.primitive_indices[i]];
        min_corner                     = glm::min(min_corner, glm::min(primitive.a, primitive.b));
        max_corner                     = glm::max(max_corner, glm::max(primitive.a, primitive.b));
        const glm::dvec3 centroid      = (primitive.a + primitive.b) * 0.5;
        centroid_min                   = glm::min(centroid_min, centroid);
        centroid_max                   = glm::max(centroid_max, centroid);
        max_radius                     = std::max(max_radius, primitive.radius);
    }

    web_bvh_node node{.min_corner = min_corner,
                      .max_corner = max_corner,
                      .max_radius = max_radius,
                      .begin      = begin,
                      .count      = end - begin};
    if (end - begin > 8) {
        const glm::dvec3 extent = centroid_max - centroid_min;
        const int        axis   = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
        const size_t     middle = begin + (end - begin) / 2;
        std::nth_element(web.primitive_indices.begin() + static_cast<std::ptrdiff_t>(begin),
                         web.primitive_indices.begin() + static_cast<std::ptrdiff_t>(middle),
                         web.primitive_indices.begin() + static_cast<std::ptrdiff_t>(end),
                         [&](size_t lhs, size_t rhs) {
                             const glm::dvec3 lhs_center = (web.primitives[lhs].a + web.primitives[lhs].b) * 0.5;
                             const glm::dvec3 rhs_center = (web.primitives[rhs].a + web.primitives[rhs].b) * 0.5;
                             return lhs_center[axis] < rhs_center[axis];
                         });
        node.left  = build_web_bvh_node(web, begin, middle);
        node.right = build_web_bvh_node(web, middle, end);
        node.count = 0;
    }
    web.bvh[static_cast<size_t>(node_index)] = node;
    return node_index;
}

auto build_web_acceleration(web_gather_result& web) -> void {
    web.primitives.reserve(web.junctions.junction_centers.size() + web.links.links.size());
    for (glm::dvec3 center : web.junctions.junction_centers)
        web.primitives.push_back({center, center, k_junction_radius});
    for (const auto& link : web.links.links)
        web.primitives.push_back({link[0], link[1], k_link_radius});

    web.primitive_indices.resize(web.primitives.size());
    for (size_t i = 0; i < web.primitive_indices.size(); ++i)
        web.primitive_indices[i] = i;
    if (!web.primitives.empty())
        build_web_bvh_node(web, 0, web.primitives.size());
}

[[nodiscard]] auto primitive_distance(glm::dvec3 point, const web_primitive& primitive) noexcept -> double {
    if (primitive.a == primitive.b)
        return glm::distance(point, primitive.a) - primitive.radius;

    const glm::dvec3 ab        = primitive.b - primitive.a;
    const double     length_sq = glm::dot(ab, ab);
    const double     t         = std::clamp(glm::dot(point - primitive.a, ab) / length_sq, 0.0, 1.0);
    return glm::distance(point, primitive.a + ab * t) - primitive.radius;
}

[[nodiscard]] auto bvh_node_lower_bound(glm::dvec3 point, const web_bvh_node& node) noexcept -> double {
    return point_aabb_distance(point, node.min_corner, node.max_corner) - node.max_radius;
}

[[nodiscard]] auto accelerated_distance_to_web(glm::dvec3 point, const web_gather_result& web) noexcept -> double {
    if (web.bvh.empty())
        return std::numeric_limits<double>::max();

    double              closest = std::numeric_limits<double>::max();
    std::array<int, 64> stack{};
    size_t              stack_size = 0;
    stack[stack_size++]            = 0;

    while (stack_size > 0) {
        const web_bvh_node& node = web.bvh[static_cast<size_t>(stack[--stack_size])];
        if (bvh_node_lower_bound(point, node) >= closest)
            continue;

        if (node.is_leaf()) {
            for (size_t i = node.begin; i < node.begin + node.count; ++i)
                closest = std::min(closest, primitive_distance(point, web.primitives[web.primitive_indices[i]]));
            continue;
        }

        const web_bvh_node& left        = web.bvh[static_cast<size_t>(node.left)];
        const web_bvh_node& right       = web.bvh[static_cast<size_t>(node.right)];
        const double        left_bound  = bvh_node_lower_bound(point, left);
        const double        right_bound = bvh_node_lower_bound(point, right);
        if (left_bound < right_bound) {
            if (right_bound < closest)
                stack[stack_size++] = node.right;
            if (left_bound < closest)
                stack[stack_size++] = node.left;
        } else {
            if (left_bound < closest)
                stack[stack_size++] = node.left;
            if (right_bound < closest)
                stack[stack_size++] = node.right;
        }
    }
    return closest;
}

struct web_gather_key {
    uint64_t seed;
    chunk_id root;
    auto     operator==(const web_gather_key&) const noexcept -> bool = default;

    struct hasher {
        [[nodiscard]] auto operator()(const web_gather_key& key) const noexcept -> size_t {
            const size_t a = std::hash<uint64_t>{}(key.seed);
            const size_t b = chunk_id::hasher{}(key.root);
            return a ^ (b + 0x9e3779b97f4a7c15ULL + (a << 6) + (a >> 2));
        }
    };
};

std::mutex                                                                    g_web_gather_mutex;
std::unordered_map<web_gather_key, web_gather_result, web_gather_key::hasher> g_web_gather_cache;

[[nodiscard]] auto gather_web_for_root(uint64_t seed, chunk_id root) -> const web_gather_result& {
    const web_gather_key key{seed, root};
    {
        std::scoped_lock lock(g_web_gather_mutex);
        if (const auto it = g_web_gather_cache.find(key); it != g_web_gather_cache.end())
            return it->second;
    }

    const glm::dvec3  root_min = chunk_origin_in_meters(root);
    const glm::dvec3  root_max = root_min + glm::dvec3(chunk_span_in_meters(root.lod));
    web_gather_result result;
    result.junctions = generate_junctions_near(seed,
                                               root_min - glm::dvec3(k_link_max_length),
                                               root_max + glm::dvec3(k_link_max_length));
    result.links     = generate_links(seed, result.junctions);
    build_web_acceleration(result);

    std::scoped_lock lock(g_web_gather_mutex);
    return g_web_gather_cache.try_emplace(key, std::move(result)).first->second;
}

[[nodiscard]] auto lattice_hash(uint64_t seed, int64_t x, int64_t y, int64_t z, uint64_t salt) noexcept -> uint64_t {
    uint64_t hash = hash_mix(seed ^ salt);
    hash          = hash_mix(hash ^ static_cast<uint64_t>(x));
    hash          = hash_mix(hash ^ static_cast<uint64_t>(y));
    hash          = hash_mix(hash ^ static_cast<uint64_t>(z));
    return hash;
}

[[nodiscard]] auto lattice_value(uint64_t seed, int64_t x, int64_t y, int64_t z, uint64_t salt) noexcept -> double {
    const uint64_t bits = lattice_hash(seed, x, y, z, salt) >> 11;
    return static_cast<double>(bits) * (2.0 / 9007199254740991.0) - 1.0;
}

[[nodiscard]] constexpr auto smoothstep5(double value) noexcept -> double {
    return value * value * value * (value * (value * 6.0 - 15.0) + 10.0);
}

[[nodiscard]] auto value_noise(uint64_t   seed,
                               glm::dvec3 position,
                               double     wavelength,
                               uint64_t   salt) noexcept -> double {
    const glm::dvec3 scaled = position / wavelength;
    const int64_t    ix     = static_cast<int64_t>(std::floor(scaled.x));
    const int64_t    iy     = static_cast<int64_t>(std::floor(scaled.y));
    const int64_t    iz     = static_cast<int64_t>(std::floor(scaled.z));
    const double     fx     = smoothstep5(scaled.x - static_cast<double>(ix));
    const double     fy     = smoothstep5(scaled.y - static_cast<double>(iy));
    const double     fz     = smoothstep5(scaled.z - static_cast<double>(iz));

    std::array<double, 8> corner{};
    for (int z = 0; z < 2; ++z)
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x)
                corner[static_cast<size_t>(z * 4 + y * 2 + x)] =
                    lattice_value(seed, ix + x, iy + y, iz + z, salt);

    const auto   lerp = [](double a, double b, double t) { return a + (b - a) * t; };
    const double z0y0 = lerp(corner[0], corner[1], fx);
    const double z0y1 = lerp(corner[2], corner[3], fx);
    const double z1y0 = lerp(corner[4], corner[5], fx);
    const double z1y1 = lerp(corner[6], corner[7], fx);
    return lerp(lerp(z0y0, z0y1, fy), lerp(z1y0, z1y1, fy), fz);
}

[[nodiscard]] auto terrain_layer_noise(uint64_t                   seed,
                                       glm::dvec3                 position,
                                       const terrain_noise_layer& layer) noexcept -> double {
    // Two octaves give each checkpoint an unmistakable shape instead of a barely perceptible
    // smooth bias. The weights still keep the result in [-1, 1] and preserve global continuity.
    return 0.75 * value_noise(seed, position, layer.wavelength_meters, layer.salt) +
           0.25 * value_noise(seed,
                              position,
                              layer.wavelength_meters * 0.5,
                              layer.salt ^ 0x9e3779b97f4a7c15ULL);
}

[[nodiscard]] auto apply_terrain_edits(double                        sdf,
                                       glm::dvec3                    position,
                                       std::span<const terrain_edit> edits) noexcept -> double {
    for (const terrain_edit& edit : edits) {
        const double brush_sdf = glm::distance(position, edit.center) - edit.radius;
        if (edit.operation == terraform_operation::add_solid)
            sdf = std::min(sdf, brush_sdf);
        else
            sdf = std::max(sdf, -brush_sdf);
    }
    return sdf;
}

[[nodiscard]] auto sample_cascade_sdf(uint64_t                      seed,
                                      glm::dvec3                    position,
                                      int                           detail_lod,
                                      const web_gather_result&      web,
                                      std::span<const terrain_edit> edits) noexcept -> double {
    double sdf = accelerated_distance_to_web(position, web);
    for (const terrain_noise_layer& layer : k_terrain_noise_layers) {
        if (detail_lod <= layer.lod)
            sdf += layer.amplitude_meters * terrain_layer_noise(seed, position, layer);
    }
    return apply_terrain_edits(sdf, position, edits);
}

[[nodiscard]] auto encode_sdf(double sdf, double cell_size) noexcept -> int16_t {
    const double in_cells = std::clamp(sdf / cell_size, -127.996, 127.996);
    return static_cast<int16_t>(std::lround(in_cells * k_sdf_units_per_cell));
}

[[nodiscard]] auto sphere_intersects_aabb(const terrain_edit& edit,
                                          glm::dvec3          min_corner,
                                          glm::dvec3          max_corner) noexcept -> bool {
    return point_aabb_distance(edit.center, min_corner, max_corner) <= edit.radius;
}

[[nodiscard]] auto revision_for_edits(std::span<const terrain_edit> edits) noexcept -> uint64_t {
    uint64_t revision = 0;
    for (const terrain_edit& edit : edits)
        revision = hash_mix(revision ^ edit.id);
    return revision;
}

} // namespace

auto generate_junctions_near(uint64_t seed, glm::dvec3 min_corner, glm::dvec3 max_corner)
    -> lod15_meta_list_junction {
    const glm::ivec3         min_cell = junction_cell_of(min_corner);
    const glm::ivec3         max_cell = junction_cell_of(max_corner);
    lod15_meta_list_junction result;
    for (int z = min_cell.z; z <= max_cell.z; ++z)
        for (int y = min_cell.y; y <= max_cell.y; ++y)
            for (int x = min_cell.x; x <= max_cell.x; ++x)
                result.junction_centers.push_back(junction_center_for_cell(seed, {x, y, z}));
    return result;
}

auto generate_links(uint64_t seed, const lod15_meta_list_junction& junctions) -> lod15_meta_list_links {
    lod15_meta_list_links result;
    for (size_t i = 0; i < junctions.junction_centers.size(); ++i) {
        for (size_t j = i + 1; j < junctions.junction_centers.size(); ++j) {
            const glm::dvec3 a        = junctions.junction_centers[i];
            const glm::dvec3 b        = junctions.junction_centers[j];
            const double     distance = glm::distance(a, b);
            if (distance > 0.0 && distance <= k_link_max_length && link_spawns(seed, a, b))
                result.links.push_back({a, b});
        }
    }
    return result;
}

auto distance_to_web(glm::dvec3                      point,
                     const lod15_meta_list_junction& junctions,
                     const lod15_meta_list_links&    links) noexcept -> double {
    double closest = std::numeric_limits<double>::max();
    for (glm::dvec3 center : junctions.junction_centers)
        closest = std::min(closest, glm::distance(point, center) - k_junction_radius);
    for (const auto& link : links.links)
        closest = std::min(closest, distance_to_link_surface(point, link[0], link[1]));
    return closest;
}

auto locate(glm::dvec3 world_position, int lod) noexcept -> chunk_lookup {
    const int64_t lod_span  = int64_t{1} << lod;
    const double  cell_size = cell_size_in_meters(lod);
    const auto    axis      = [&](double coordinate) -> std::pair<int64_t, int> {
        const int64_t lod0_index = static_cast<int64_t>(std::floor(coordinate / k_lod0_chunk_size_in_meters));
        const int64_t aligned    = lod0_index & -lod_span;
        const double  origin     = static_cast<double>(aligned) * k_lod0_chunk_size_in_meters;
        const int     local      = std::clamp(static_cast<int>(std::floor((coordinate - origin) / cell_size)),
                                              0,
                                              static_cast<int>(k_chunk_size_in_cells) - 1);
        return {aligned, local};
    };
    const auto [x, local_x] = axis(world_position.x);
    const auto [y, local_y] = axis(world_position.y);
    const auto [z, local_z] = axis(world_position.z);
    return {
        {lod, z, y, x},
        local_z,
        local_y,
        local_x
    };
}

auto chunk_ids_in_range(glm::dvec3 position, int lod, int margin_chunks) -> std::vector<chunk_id> {
    const chunk_id        center = locate(position, lod).id;
    const int64_t         span   = int64_t{1} << lod;
    std::vector<chunk_id> result;
    const int             side = margin_chunks * 2 + 1;
    result.reserve(static_cast<size_t>(side * side * side));
    for (int z = -margin_chunks; z <= margin_chunks; ++z)
        for (int y = -margin_chunks; y <= margin_chunks; ++y)
            for (int x = -margin_chunks; x <= margin_chunks; ++x)
                result.push_back({lod,
                                  center.z + z * span,
                                  center.y + y * span,
                                  center.x + x * span});
    return result;
}

auto generate_terrain_chunk(uint64_t                      seed,
                            chunk_id                      id,
                            std::span<const terrain_edit> edits,
                            uint64_t                      source_revision) -> chunk {
    const double             cell_size = cell_size_in_meters(id.lod);
    const double             span      = chunk_span_in_meters(id.lod);
    const glm::dvec3         origin    = chunk_origin_in_meters(id);
    const web_gather_result& web       = gather_web_for_root(seed, id.get_root());

    // Value noise's bounded quintic derivative plus the exact SDF and CSG operators gives a
    // conservative global Lipschitz bound below 5.0. This test is therefore safe: it cannot throw
    // away a surface hidden inside the chunk.
    constexpr double field_lipschitz_bound = 5.0;
    const glm::dvec3 center                = origin + glm::dvec3(span * 0.5);
    const double     center_sdf            = sample_cascade_sdf(seed, center, id.lod, web, edits);
    const double     radius                = std::sqrt(3.0) * span * 0.5;
    if (center_sdf - field_lipschitz_bound * radius > 0.0)
        return {.m_content = chunk_content::empty, .m_source_revision = source_revision};
    if (center_sdf + field_lipschitz_bound * radius < 0.0)
        return {.m_content = chunk_content::solid, .m_source_revision = source_revision};

    auto surface = std::make_shared<chunk_surface_data>();
    for (size_t z = 0; z < k_chunk_size_in_vertices; ++z) {
        for (size_t y = 0; y < k_chunk_size_in_vertices; ++y) {
            for (size_t x = 0; x < k_chunk_size_in_vertices; ++x) {
                const glm::dvec3 position              = origin + glm::dvec3(static_cast<double>(x) * cell_size,
                                                                             static_cast<double>(y) * cell_size,
                                                                             static_cast<double>(z) * cell_size);
                const double     sdf                   = sample_cascade_sdf(seed, position, id.lod, web, edits);
                surface->signed_distance.data[z][y][x] = encode_sdf(sdf, cell_size);
            }
        }
    }

    // Eight vertex samples form a bounded, cell-centred volume-fraction estimate. This data is
    // for gameplay density queries; marching never mistakes it for a vertex field.
    const double cell_half_diagonal = std::sqrt(3.0) * cell_size * 0.5;
    for (size_t z = 0; z < k_chunk_size_in_cells; ++z) {
        for (size_t y = 0; y < k_chunk_size_in_cells; ++y) {
            for (size_t x = 0; x < k_chunk_size_in_cells; ++x) {
                double fraction_sum = 0.0;
                for (size_t dz = 0; dz < 2; ++dz)
                    for (size_t dy = 0; dy < 2; ++dy)
                        for (size_t dx = 0; dx < 2; ++dx) {
                            const double sdf  = static_cast<double>(surface->signed_distance.data[z + dz][y + dy][x + dx]) /
                                                k_sdf_units_per_cell * cell_size;
                            fraction_sum     += std::clamp(0.5 - sdf / (2.0 * cell_half_diagonal), 0.0, 1.0);
                        }
                surface->density.data[z][y][x] = static_cast<uint8_t>(std::lround(fraction_sum / 8.0 * 255.0));
            }
        }
    }

    return {.m_content         = chunk_content::surface,
            .m_surface         = std::move(surface),
            .m_source_revision = source_revision};
}

auto world::capture_generation_input_locked(chunk_id id) const -> generation_input {
    generation_input result;
    const glm::dvec3 min_corner = chunk_origin_in_meters(id);
    const glm::dvec3 max_corner = min_corner + glm::dvec3(chunk_span_in_meters(id.lod));
    if (const auto root_it = m_edit_ids_by_root.find(id.get_root()); root_it != m_edit_ids_by_root.end()) {
        result.edits.reserve(root_it->second.size());
        for (terrain_edit_id edit_id : root_it->second) {
            if (const auto edit_it = m_edits.find(edit_id);
                edit_it != m_edits.end() && sphere_intersects_aabb(edit_it->second, min_corner, max_corner))
                result.edits.push_back(edit_it->second);
        }
    }
    std::sort(result.edits.begin(), result.edits.end(), [](const terrain_edit& a, const terrain_edit& b) {
        return a.id < b.id;
    });
    result.revision = revision_for_edits(result.edits);
    return result;
}

auto world::get_or_create_chunk(chunk_id id) -> chunk {
    for (;;) {
        generation_input input;
        {
            std::scoped_lock lock(m_lock);
            input = capture_generation_input_locked(id);
            if (const auto it = m_chunks.find(id);
                it != m_chunks.end() && it->second.m_source_revision == input.revision)
                return it->second;
        }

        chunk built = generate_terrain_chunk(m_seed, id, input.edits, input.revision);

        std::scoped_lock       lock(m_lock);
        const generation_input current = capture_generation_input_locked(id);
        if (current.revision != input.revision)
            continue;
        built.m_version = m_next_chunk_version++;
        m_chunks.insert_or_assign(id, built);
        ++m_revision;
        return built;
    }
}

auto world::try_get_chunk(chunk_id id) const -> std::optional<chunk> {
    std::scoped_lock lock(m_lock);
    const auto       it = m_chunks.find(id);
    return it == m_chunks.end() ? std::nullopt : std::optional<chunk>{it->second};
}

auto world::chunk_is_current(chunk_id id) const -> bool {
    std::scoped_lock lock(m_lock);
    const auto       it = m_chunks.find(id);
    return it != m_chunks.end() && it->second.m_source_revision == capture_generation_input_locked(id).revision;
}

auto world::revision() const -> uint64_t {
    std::scoped_lock lock(m_lock);
    return m_revision;
}

auto world::edit_revision() const -> uint64_t {
    std::scoped_lock lock(m_lock);
    return m_edit_revision;
}

auto world::sample_signed_distance(glm::dvec3 world_position, int detail_lod) const -> double {
    std::vector<terrain_edit> edits;
    {
        std::scoped_lock lock(m_lock);
        edits.reserve(m_edits.size());
        for (const auto& [id, edit] : m_edits)
            edits.push_back(edit);
    }
    std::sort(edits.begin(), edits.end(), [](const terrain_edit& a, const terrain_edit& b) { return a.id < b.id; });
    const chunk_id root = locate(world_position, 15).id;
    return sample_cascade_sdf(m_seed,
                              world_position,
                              std::clamp(detail_lod, 0, 15),
                              gather_web_for_root(m_seed, root),
                              edits);
}

auto world::terraform_sphere(glm::dvec3          center,
                             double              radius,
                             terraform_operation operation,
                             uint8_t             material) -> terrain_edit_id {
    if (!(radius > 0.0) || !std::isfinite(radius))
        throw std::invalid_argument("terraform sphere radius must be finite and positive");

    std::scoped_lock   lock(m_lock);
    const terrain_edit edit{.id        = m_next_edit_id++,
                            .operation = operation,
                            .center    = center,
                            .radius    = radius,
                            .material  = material};
    m_edits.emplace(edit.id, edit);

    const chunk_id min_root  = locate(center - glm::dvec3(radius), 15).id;
    const chunk_id max_root  = locate(center + glm::dvec3(radius), 15).id;
    const int64_t  root_span = int64_t{1} << 15;
    for (int64_t z = min_root.z; z <= max_root.z; z += root_span)
        for (int64_t y = min_root.y; y <= max_root.y; y += root_span)
            for (int64_t x = min_root.x; x <= max_root.x; x += root_span)
                m_edit_ids_by_root[{15, z, y, x}].push_back(edit.id);
    ++m_revision;
    ++m_edit_revision;
    return edit.id;
}

auto world::extract_sphere(glm::dvec3 center, double radius, uint32_t samples_per_axis)
    -> terrain_extraction_result {
    if (!(radius > 0.0) || !std::isfinite(radius))
        throw std::invalid_argument("terrain extraction radius must be finite and positive");
    if (samples_per_axis < 2 || samples_per_axis > 128)
        throw std::invalid_argument("terrain extraction samples_per_axis must be in [2, 128]");

    // Snapshot edits once: calling sample_signed_distance for each point would repeatedly lock and
    // copy the edit set. The estimate is intentionally a pre-edit snapshot; simultaneous editor
    // commands are serialized by the gameplay command stream in normal use.
    std::vector<terrain_edit> edits;
    {
        std::scoped_lock lock(m_lock);
        edits.reserve(m_edits.size());
        for (const auto& [id, edit] : m_edits)
            edits.push_back(edit);
    }
    std::sort(edits.begin(), edits.end(), [](const terrain_edit& a, const terrain_edit& b) { return a.id < b.id; });

    const double     spacing        = radius * 2.0 / static_cast<double>(samples_per_axis);
    const double     cell_volume    = spacing * spacing * spacing;
    const glm::dvec3 min_corner     = center - glm::dvec3(radius);
    uint64_t         solid_samples  = 0;
    uint32_t         inside_samples = 0;
    for (uint32_t z = 0; z < samples_per_axis; ++z) {
        for (uint32_t y = 0; y < samples_per_axis; ++y) {
            for (uint32_t x = 0; x < samples_per_axis; ++x) {
                const glm::dvec3 position = min_corner +
                                            glm::dvec3{(static_cast<double>(x) + 0.5) * spacing,
                                                       (static_cast<double>(y) + 0.5) * spacing,
                                                       (static_cast<double>(z) + 0.5) * spacing};
                const glm::dvec3 offset   = position - center;
                if (glm::dot(offset, offset) > radius * radius)
                    continue;
                ++inside_samples;
                const chunk_id root  = locate(position, 15).id;
                const double   sdf   = sample_cascade_sdf(m_seed,
                                                          position,
                                                          0,
                                                          gather_web_for_root(m_seed, root),
                                                          edits);
                solid_samples       += sdf <= 0.0 ? 1u : 0u;
            }
        }
    }

    const terrain_edit_id edit_id = terraform_sphere(center, radius, terraform_operation::remove_solid);
    return {.edit_id                     = edit_id,
            .estimated_removed_volume_m3 = static_cast<double>(solid_samples) * cell_volume,
            .sample_spacing_meters       = spacing,
            .samples_inside_brush        = inside_samples};
}

auto world::remove_terrain_edit(terrain_edit_id id) -> bool {
    std::scoped_lock lock(m_lock);
    if (!m_edits.erase(id))
        return false;
    for (auto& [root, ids] : m_edit_ids_by_root)
        std::erase(ids, id);
    ++m_revision;
    ++m_edit_revision;
    return true;
}

auto sample_open_space(world& target_world, glm::dvec3 world_position, double radius) -> open_space_result {
    return target_world.sample_signed_distance(world_position, 0) > radius
               ? open_space_result::open
               : open_space_result::closed;
}

auto world_partition::update(world& target_world, thread_pool& workers) -> void {
    const bool pois_changed = std::exchange(m_pois_dirty, false);
    if (pois_changed) {
        std::vector<chunk_id> roots;
        constexpr int         root_margin = k_poi_lod_split_chunks + 1;
        for (const auto& [poi, position] : m_pois) {
            for (const chunk_id root : chunk_ids_in_range(position, 15, root_margin))
                roots.push_back(root);
        }
        std::sort(roots.begin(), roots.end(), [](const chunk_id& a, const chunk_id& b) {
            return std::tie(a.z, a.y, a.x) < std::tie(b.z, b.y, b.x);
        });
        roots.erase(std::unique(roots.begin(), roots.end()), roots.end());

        // Subdivide once against the union of all POIs. Merging independently selected leaf sets can
        // place one POI's coarse leaf on top of another's fine descendants; using the minimum distance
        // at each node produces one valid, non-overlapping octree for everybody.
        std::unordered_map<chunk_id, double, chunk_id::hasher> desired;
        std::function<void(chunk_id)>                          select_for_all_pois = [&](chunk_id node) {
            double distance = std::numeric_limits<double>::max();
            for (const auto& [poi, position] : m_pois)
                distance = std::min(distance, distance_point_to_chunk_aabb(position, node));
            if (node.lod > 0 &&
                distance <= static_cast<double>(k_poi_lod_split_chunks) * chunk_span_in_meters(node.lod)) {
                for (const chunk_id child : node.get_childs())
                    select_for_all_pois(child);
                return;
            }
            desired.emplace(node, distance);
        };
        for (const chunk_id root : roots)
            select_for_all_pois(root);

        std::unordered_map<chunk_id, double, chunk_id::hasher> requested = desired;
        for (const auto& [leaf, distance] : desired) {
            chunk_id ancestor = leaf;
            while (ancestor.lod < 15) {
                ancestor                  = ancestor.get_parent();
                const auto [it, inserted] = requested.try_emplace(ancestor, distance);
                if (!inserted)
                    it->second = std::min(it->second, distance);
            }
        }

        m_desired   = std::move(desired);
        m_requested = std::move(requested);
        m_roots     = std::move(roots);
        m_ordered_requested.assign(m_requested.begin(), m_requested.end());
        std::sort(m_ordered_requested.begin(), m_ordered_requested.end(), [](const auto& a, const auto& b) {
            if (a.second != b.second)
                return a.second < b.second;
            return a.first.lod > b.first.lod;
        });
        m_generation_scan_complete = false;
        {
            std::scoped_lock lock(m_generation_lock);
            m_requested_for_generation.clear();
            m_requested_for_generation.reserve(m_requested.size());
            for (const auto& [id, distance] : m_requested)
                m_requested_for_generation.insert(id);
            for (auto it = m_generation_in_flight.begin(); it != m_generation_in_flight.end();) {
                if (m_requested_for_generation.contains(it->first))
                    ++it;
                else
                    it = m_generation_in_flight.erase(it);
            }
        }
    }

    const uint64_t world_revision = target_world.revision();
    const uint64_t edit_revision  = target_world.edit_revision();
    if (edit_revision != m_last_edit_revision)
        m_generation_scan_complete = false;

    // Select a non-overlapping ready cover. A branch only replaces its parent when all eight child
    // subtrees can cover it, preventing the startup holes of the previous leaf-only renderer.
    if (pois_changed || world_revision != m_last_world_revision) {
        std::unordered_map<chunk_id, double, chunk_id::hasher> next_render;
        next_render.reserve(m_render.size());
        // Record successful insertions so a failed child branch can roll back only its own work
        // instead of scanning the complete render cover for overlapping descendants.
        std::vector<chunk_id> insertions;
        insertions.reserve(m_render.size());
        std::function<bool(chunk_id)> choose_ready_cover = [&](chunk_id node) {
            const size_t rollback_size = insertions.size();
            if (m_desired.contains(node)) {
                if (target_world.try_get_chunk(node)) {
                    const auto [it, inserted] = next_render.emplace(node, m_requested.at(node));
                    if (inserted)
                        insertions.push_back(node);
                    return true;
                }
                return false;
            }

            bool children_ready = true;
            for (const chunk_id child : node.get_childs()) {
                if (!m_requested.contains(child) || !choose_ready_cover(child)) {
                    children_ready = false;
                    break;
                }
            }
            if (children_ready)
                return true;

            while (insertions.size() > rollback_size) {
                next_render.erase(insertions.back());
                insertions.pop_back();
            }
            if (target_world.try_get_chunk(node)) {
                const auto [it, inserted] = next_render.emplace(node, m_requested.at(node));
                if (inserted)
                    insertions.push_back(node);
                return true;
            }
            return false;
        };
        for (chunk_id root : m_roots)
            choose_ready_cover(root);

        const bool topology_changed = next_render.size() != m_render.size() ||
                                      std::ranges::any_of(next_render, [&](const auto& entry) { return !m_render.contains(entry.first); });
        if (next_render != m_render)
            m_render = std::move(next_render);
        if (topology_changed)
            ++m_render_revision;
        m_last_world_revision = world_revision;
    }
    m_last_edit_revision = edit_revision;

    constexpr size_t max_in_flight              = 64;
    constexpr size_t max_submissions_per_update = 16;
    if (m_generation_scan_complete)
        return;

    size_t submitted     = 0;
    bool   scan_complete = true;
    for (const auto& [id, distance] : m_ordered_requested) {
        if (submitted >= max_submissions_per_update) {
            scan_complete = false;
            break;
        }
        if (target_world.chunk_is_current(id))
            continue;
        uint64_t generation_ticket = 0;
        {
            std::scoped_lock lock(m_generation_lock);
            if (m_generation_in_flight.size() >= max_in_flight) {
                scan_complete = false;
                break;
            }
            if (m_generation_in_flight.contains(id))
                continue;
            generation_ticket          = m_next_generation_ticket++;
            m_generation_in_flight[id] = generation_ticket;
        }

        ++submitted;
        workers.submit([this, &target_world, id, generation_ticket] {
            {
                std::scoped_lock lock(m_generation_lock);
                const auto       in_flight = m_generation_in_flight.find(id);
                if (in_flight == m_generation_in_flight.end() ||
                    in_flight->second != generation_ticket ||
                    !m_requested_for_generation.contains(id))
                    return;
            }
            static_cast<void>(target_world.get_or_create_chunk(id));
            std::scoped_lock lock(m_generation_lock);
            if (const auto it = m_generation_in_flight.find(id);
                it != m_generation_in_flight.end() && it->second == generation_ticket)
                m_generation_in_flight.erase(it);
        },
                       13); // FIFO admission order already preserves nearby parent-before-child progress
    }
    m_generation_scan_complete = scan_complete;
}

auto run_debug_self_check(uint64_t seed) -> void {
    log_info("terrain self-check: starting (seed={})", seed);
    world sample_world(seed);

    {
        const chunk_id           root{15, 0, 0, 0};
        const web_gather_result& web           = gather_web_for_root(seed, root);
        double                   max_bvh_error = 0.0;
        for (int sample = 0; sample < 256; ++sample) {
            const uint64_t   bits = hash_mix(seed + static_cast<uint64_t>(sample));
            const glm::dvec3 unit{static_cast<double>((bits >> 0) & 0xffff) / 65535.0,
                                  static_cast<double>((bits >> 16) & 0xffff) / 65535.0,
                                  static_cast<double>((bits >> 32) & 0xffff) / 65535.0};
            const glm::dvec3 point       = chunk_origin_in_meters(root) + unit * chunk_span_in_meters(root.lod);
            const double     brute       = distance_to_web(point, web.junctions, web.links);
            const double     accelerated = accelerated_distance_to_web(point, web);
            max_bvh_error                = std::max(max_bvh_error, std::abs(brute - accelerated));
        }
        log_info("terrain self-check: topology BVH max error across 256 probes = {:.6f}m (expect 0)",
                 max_bvh_error);

        const chunk_id           left_root{15, 0, 0, -(int64_t{1} << 15)};
        const web_gather_result& left_web              = gather_web_for_root(seed, left_root);
        double                   max_root_border_error = 0.0;
        for (int z = 0; z <= 32; ++z) {
            for (int y = 0; y <= 32; ++y) {
                const glm::dvec3 point{0.0,
                                       static_cast<double>(y) * cell_size_in_meters(15),
                                       static_cast<double>(z) * cell_size_in_meters(15)};
                const double     from_left  = accelerated_distance_to_web(point, left_web);
                const double     from_right = accelerated_distance_to_web(point, web);
                max_root_border_error       = std::max(max_root_border_error, std::abs(from_left - from_right));
            }
        }
        log_info("terrain self-check: adjacent-root shared-border max error = {:.6f}m (expect 0)",
                 max_root_border_error);
    }

    // Direct LOD generation must not materialize either descendants or ancestors.
    const chunk lod9        = sample_world.get_or_create_chunk({9, 0, 0, 0});
    const bool  lod8_absent = !sample_world.try_get_chunk({8, 0, 0, 0}).has_value();
    const bool  lod0_absent = !sample_world.try_get_chunk({0, 0, 0, 0}).has_value();
    log_info("terrain self-check: direct LOD9 content={}, LOD8 absent={}, LOD0 absent={} (expect true, true)",
             static_cast<int>(lod9.m_content),
             lod8_absent,
             lod0_absent);

    const lod15_meta_list_junction nearby =
        generate_junctions_near(seed, glm::dvec3{-200000.0}, glm::dvec3{200000.0});
    if (!nearby.junction_centers.empty()) {
        const glm::dvec3   center         = nearby.junction_centers.front();
        const glm::dvec3   surface_point  = center + glm::dvec3{k_junction_radius, 0.0, 0.0};
        const double       lod15_sdf      = sample_world.sample_signed_distance(surface_point, 15);
        const double       lod12_sdf      = sample_world.sample_signed_distance(surface_point, 12);
        const double       lod9_sdf       = sample_world.sample_signed_distance(surface_point, 9);
        const chunk_lookup surface_lookup = locate(surface_point, 12);
        const chunk        surface_chunk  = sample_world.get_or_create_chunk(surface_lookup.id);
        log_info("terrain self-check: cascade at a base surface -- LOD15={:.1f}, LOD12={:.1f}, "
                 "LOD9={:.1f}m; direct LOD12 content={} (noise displacement bounds 3072m then 384m)",
                 lod15_sdf,
                 lod12_sdf,
                 lod9_sdf,
                 static_cast<int>(surface_chunk.m_content));

        const double                    before                 = sample_world.sample_signed_distance(center);
        const chunk_id                  edited_chunk_id        = locate(center, 3).id;
        const chunk                     cached_before_edit     = sample_world.get_or_create_chunk(edited_chunk_id);
        const terrain_extraction_result extraction             = sample_world.extract_sphere(center, 5000.0, 8);
        const terrain_edit_id           edit                   = extraction.edit_id;
        const bool                      cache_stale_after_edit = !sample_world.chunk_is_current(edited_chunk_id);
        const chunk                     rebuilt_after_edit     = sample_world.get_or_create_chunk(edited_chunk_id);
        const double                    after                  = sample_world.sample_signed_distance(center);
        sample_world.remove_terrain_edit(edit);
        const bool   cache_stale_after_remove = !sample_world.chunk_is_current(edited_chunk_id);
        const chunk  rebuilt_after_remove     = sample_world.get_or_create_chunk(edited_chunk_id);
        const double restored                 = sample_world.sample_signed_distance(center);
        log_info("terrain self-check: terraform CSG at junction center {:.1f} -> {:.1f} -> {:.1f}m "
                 "(expect negative, positive, restored); cache stale edit/remove={}, {}, "
                 "versions {} -> {} -> {}",
                 before,
                 after,
                 restored,
                 cache_stale_after_edit,
                 cache_stale_after_remove,
                 cached_before_edit.m_version,
                 rebuilt_after_edit.m_version,
                 rebuilt_after_remove.m_version);
        log_info("terrain self-check: extraction estimated {:.1f}m^3 with {:.1f}m spacing (expect >0)",
                 extraction.estimated_removed_volume_m3,
                 extraction.sample_spacing_meters);
    }

    {
        thread_pool     workers{4, 0, 15};
        world_partition partition;
        partition.set_poi(1, glm::dvec3{0.0});
        const auto             attention_start = std::chrono::steady_clock::now();
        const auto             deadline        = attention_start + std::chrono::seconds(10);
        std::optional<int64_t> first_lod0_ms;
        do {
            partition.update(sample_world, workers);
            if (!first_lod0_ms && std::ranges::any_of(partition.render_chunks(), [](const auto& entry) {
                    return entry.first.lod == 0;
                })) {
                first_lod0_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - attention_start)
                                    .count();
            }
            if (!partition.desired_chunks().empty() &&
                partition.render_chunks().size() == partition.desired_chunks().size())
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (std::chrono::steady_clock::now() < deadline);
        log_info("terrain self-check: attention has {} eventual leaves and {} chunks in its "
                 "current non-overlapping ready cover",
                 partition.desired_chunks().size(),
                 partition.render_chunks().size());
        const size_t desired_lod0 = static_cast<size_t>(std::ranges::count_if(
            partition.desired_chunks(),
            [](const auto& entry) { return entry.first.lod == 0; }));
        const size_t ready_lod0   = static_cast<size_t>(std::ranges::count_if(
            partition.render_chunks(),
            [](const auto& entry) { return entry.first.lod == 0; }));
        log_info("terrain self-check: LOD0 leaves desired={}, ready={} (expect equal and >0)",
                 desired_lod0,
                 ready_lod0);
        log_info("terrain self-check: first ready LOD0 cover appeared after {}ms",
                 first_lod0_ms.value_or(-1));
        const auto    settled_start   = std::chrono::steady_clock::now();
        constexpr int settled_updates = 100;
        for (int iteration = 0; iteration < settled_updates; ++iteration)
            partition.update(sample_world, workers);
        const auto settled_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::steady_clock::now() - settled_start)
                                    .count();
        log_info("terrain self-check: settled attention update averages {:.2f}ms",
                 static_cast<double>(settled_us) / 1000.0 / settled_updates);

        partition.set_poi(1, glm::dvec3{7.5, 0.5, 0.5});
        const glm::dvec3 centered_poi = partition.pois().at(1);
        log_info("terrain self-check: POI snaps to LOD0 center ({:.1f}, {:.1f}, {:.1f}) "
                 "(expect 4, 4, 4)",
                 centered_poi.x,
                 centered_poi.y,
                 centered_poi.z);

        partition.set_poi(2, glm::dvec3{12.0, 0.0, 0.0});
        partition.update(sample_world, workers);
        std::vector<chunk_id> combined_leaves;
        combined_leaves.reserve(partition.desired_chunks().size());
        for (const auto& [id, distance] : partition.desired_chunks())
            combined_leaves.push_back(id);
        size_t overlaps = 0;
        for (size_t i = 0; i < combined_leaves.size(); ++i)
            for (size_t j = i + 1; j < combined_leaves.size(); ++j)
                overlaps += chunk_aabb_overlaps(combined_leaves[i], combined_leaves[j]) ? 1 : 0;
        log_info("terrain self-check: combined two-POI octree has {} overlapping leaf pairs (expect 0)",
                 overlaps);
        workers.shutdown();
    }

    log_info("terrain self-check: done");
}

} // namespace terrain_system

auto gameplay_tick(game_state& state, float fixed_dt, glm::dvec3 poi_position, thread_pool& workers) -> void {
    perf_zone_cpu zone("gameplay_tick");
    state.object_registry.snapshot_previous_transforms();
    if (state.has_physics()) {
        state.request_physics().step(fixed_dt);
        state.object_registry.sync_physics_transforms(state.request_physics());
    }
    state.object_registry.tick();

    constexpr terrain_system::poi_id placeholder_gameplay_poi = 0;
    state.terrain_interest.set_poi(placeholder_gameplay_poi, poi_position);
    state.terrain_interest.update(state.terrain_world, workers);
}

auto render_tick(game_state&             state,
                 const client_state&     client,
                 render_scene&           scene,
                 renderer&               engine,
                 rendered_window&        window,
                 terrain_render_manager& terrain_renderer,
                 thread_pool&            workers,
                 float                   alpha,
                 const dom_tree&         ui_tree,
                 const dom_render&       ui_renderer) -> void {
    perf_zone_cpu zone("render_tick");
    state.object_registry.sync_render_transforms(scene, alpha);
    terrain_renderer.update(engine, scene, workers, state.terrain_world, state.terrain_interest);

    const VkExtent2D extent = window.extent();
    ui_renderer.submit(ui_tree, ui_tree.root(), engine.begin_frame_uploads(), scene);
    const float              aspect = extent.height == 0 ? 1.0f : static_cast<float>(extent.width) / static_cast<float>(extent.height);
    const render_submit_desc submit{
        .p_scene                = &scene,
        .lighting               = {.ambient_radiance            = {0.06f, 0.07f, 0.08f, 1.0f},
                                   .directional_light_direction = {-0.35f, -0.8f, -0.45f, 0.0f},
                                   .directional_light_radiance  = {1.15f, 1.08f, 0.96f, 0.0f}},
        .fog                    = {.color             = {0.015f, 0.02f, 0.04f, 1.0f},
                                   .density           = 1.0f / 100000.0f,
                                   .power             = 1.35f,
                                   .min_transmittance = 0.15f},
        .render_origin_world    = client.render_origin.position,
        .render_to_clip         = client.camera.render_to_clip(aspect, client.render_origin.position),
        .camera_render_position = client.camera.position_relative_to(client.render_origin.position),
        .camera_near_z          = client.camera.near_z,
        .camera_far_z           = client.camera.far_z,
    };
    engine.render_submit(submit);
}
