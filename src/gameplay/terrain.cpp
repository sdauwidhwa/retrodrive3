#include "gameplay/terrain.hpp"
#include "core/thread_pool.hpp"
#include "gameplay/terrain_cover.hpp"
#include "log/log.hpp"
#include "perf/zone_marker.hpp"
#include <map>
#include <numbers>
#include <source_location>

namespace terrain_system {

namespace {

[[nodiscard]] constexpr auto hash_mix(uint64_t value) noexcept -> uint64_t {
    value ^= value >> 30;
    value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27;
    value *= 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

[[nodiscard]] auto chunk_aabb_touches(chunk_id a, chunk_id b) noexcept -> bool {
    const glm::dvec3 a_min          = chunk_origin_in_meters(a);
    const glm::dvec3 a_max          = a_min + glm::dvec3(chunk_span_in_meters(a.lod));
    const glm::dvec3 b_min          = chunk_origin_in_meters(b);
    const glm::dvec3 b_max          = b_min + glm::dvec3(chunk_span_in_meters(b.lod));
    const bool       closed_overlap = a_min.x <= b_max.x && b_min.x <= a_max.x &&
                                      a_min.y <= b_max.y && b_min.y <= a_max.y &&
                                      a_min.z <= b_max.z && b_min.z <= a_max.z;
    return closed_overlap && !chunk_aabb_overlaps(a, b);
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

[[nodiscard]] auto link_spawn_roll(uint64_t seed, glm::dvec3 a, glm::dvec3 b) noexcept -> double {
    glm::ivec3 cell_a = junction_cell_of(a);
    glm::ivec3 cell_b = junction_cell_of(b);
    if (std::tie(cell_b.x, cell_b.y, cell_b.z) < std::tie(cell_a.x, cell_a.y, cell_a.z))
        std::swap(cell_a, cell_b);

    uint64_t hash = seed;
    for (int coordinate : {cell_a.x, cell_a.y, cell_a.z, cell_b.x, cell_b.y, cell_b.z})
        hash = hash_mix(hash ^ static_cast<uint64_t>(static_cast<int64_t>(coordinate)));
    hash = hash_mix(hash ^ 0x77ULL);
    return static_cast<double>(hash % 1000000ULL) / 1000000.0;
}
[[nodiscard]] auto link_spawns(uint64_t seed, glm::dvec3 a, glm::dvec3 b) noexcept -> bool {
    return link_spawn_roll(seed, a, b) < k_link_spawn_chance;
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
    perf_zone_cpu zone("terrain:topology_bvh");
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

struct seeded_chunk_key {
    uint64_t seed;
    chunk_id id;
    auto     operator==(const seeded_chunk_key&) const noexcept -> bool = default;

    struct hasher {
        [[nodiscard]] auto operator()(const seeded_chunk_key& key) const noexcept -> size_t {
            const size_t a = std::hash<uint64_t>{}(key.seed);
            const size_t b = chunk_id::hasher{}(key.id);
            return a ^ (b + 0x9e3779b97f4a7c15ULL + (a << 6) + (a >> 2));
        }
    };
};

deterministic_generation_cache<seeded_chunk_key, web_gather_result, seeded_chunk_key::hasher> g_web_gather_cache;

[[nodiscard]] auto generate_web_gather(uint64_t seed, chunk_id root) -> web_gather_result {
    perf_zone_cpu     zone("terrain:root_topology", std::source_location::current(), {.lod = root.lod, .chunk_x = root.x, .chunk_y = root.y, .chunk_z = root.z});
    const glm::dvec3  root_min = chunk_origin_in_meters(root);
    const glm::dvec3  root_max = root_min + glm::dvec3(chunk_span_in_meters(root.lod));
    web_gather_result result;
    result.junctions = generate_junctions_near(seed,
                                               root_min - glm::dvec3(k_link_max_length),
                                               root_max + glm::dvec3(k_link_max_length));
    result.links     = generate_links(seed, result.junctions);
    build_web_acceleration(result);
    return result;
}

[[nodiscard]] auto gather_web_for_root(uint64_t seed, chunk_id root) -> std::shared_ptr<const web_gather_result> {
    const seeded_chunk_key key{seed, root};
    return g_web_gather_cache.get_or_generate(key, [=] { return generate_web_gather(seed, root); });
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

// A detail band reaches full strength at its checkpoint LOD, but begins appearing three levels
// earlier. Sampling the procedural band directly at each LOD keeps chunks independent while
// distributing what used to be one large checkpoint discontinuity evenly across three borders.
[[nodiscard]] constexpr auto terrain_noise_layer_weight(int detail_lod, int checkpoint_lod) noexcept -> double {
    constexpr int transition_lods = 3;
    const int     completed_steps = checkpoint_lod + transition_lods - detail_lod;
    if (completed_steps <= 0)
        return 0.0;
    if (completed_steps >= transition_lods)
        return 1.0;
    return static_cast<double>(completed_steps) / static_cast<double>(transition_lods);
}

static_assert(terrain_noise_layer_weight(15, 12) == 0.0);
static_assert(terrain_noise_layer_weight(14, 12) == 1.0 / 3.0);
static_assert(terrain_noise_layer_weight(13, 12) == 2.0 / 3.0);
static_assert(terrain_noise_layer_weight(12, 12) == 1.0);

struct generated_noise_axis {
    std::array<int64_t, k_chunk_size_in_vertices> lattice_base{};
    std::array<double, k_chunk_size_in_vertices>  blend{};
    int64_t                                       first_lattice{};
    size_t                                        lattice_count{};
};

struct generated_value_noise_lattice {
    // Axis order is X, Y, Z. Values use Z-major/Y/X indexing, matching array3d and the chunk loops.
    std::array<generated_noise_axis, 3> axes;
    std::vector<double>                 values;

    [[nodiscard]] auto at(size_t z, size_t y, size_t x) const noexcept -> double {
        const size_t size_x = axes[0].lattice_count;
        const size_t size_y = axes[1].lattice_count;
        return values[(z * size_y + y) * size_x + x];
    }
};

[[nodiscard]] auto generate_value_noise_lattice(uint64_t   seed,
                                                glm::dvec3 origin,
                                                double     sample_spacing,
                                                double     wavelength,
                                                uint64_t   salt) -> generated_value_noise_lattice {
    generated_value_noise_lattice result;
    for (size_t axis_index = 0; axis_index < result.axes.size(); ++axis_index) {
        generated_noise_axis& axis  = result.axes[axis_index];
        int64_t               first = std::numeric_limits<int64_t>::max();
        int64_t               last  = std::numeric_limits<int64_t>::lowest();
        for (size_t sample = 0; sample < k_chunk_size_in_vertices; ++sample) {
            const double  position    = origin[axis_index] + static_cast<double>(sample) * sample_spacing;
            const double  scaled      = position / wavelength;
            const int64_t base        = static_cast<int64_t>(std::floor(scaled));
            axis.lattice_base[sample] = base;
            axis.blend[sample]        = smoothstep5(scaled - static_cast<double>(base));
            first                     = std::min(first, base);
            last                      = std::max(last, base + 1);
        }
        axis.first_lattice = first;
        axis.lattice_count = static_cast<size_t>(last - first + 1);
    }

    const size_t size_x = result.axes[0].lattice_count;
    const size_t size_y = result.axes[1].lattice_count;
    const size_t size_z = result.axes[2].lattice_count;
    result.values.resize(size_x * size_y * size_z);
    for (size_t z = 0; z < size_z; ++z)
        for (size_t y = 0; y < size_y; ++y)
            for (size_t x = 0; x < size_x; ++x)
                result.values[(z * size_y + y) * size_x + x] =
                    lattice_value(seed,
                                  result.axes[0].first_lattice + static_cast<int64_t>(x),
                                  result.axes[1].first_lattice + static_cast<int64_t>(y),
                                  result.axes[2].first_lattice + static_cast<int64_t>(z),
                                  salt);
    return result;
}

[[nodiscard]] auto sample_generated_value_noise(const generated_value_noise_lattice& generated,
                                                size_t                               z,
                                                size_t                               y,
                                                size_t                               x) noexcept -> double {
    const size_t ix = static_cast<size_t>(generated.axes[0].lattice_base[x] - generated.axes[0].first_lattice);
    const size_t iy = static_cast<size_t>(generated.axes[1].lattice_base[y] - generated.axes[1].first_lattice);
    const size_t iz = static_cast<size_t>(generated.axes[2].lattice_base[z] - generated.axes[2].first_lattice);

    std::array<double, 8> corner{};
    for (size_t dz = 0; dz < 2; ++dz)
        for (size_t dy = 0; dy < 2; ++dy)
            for (size_t dx = 0; dx < 2; ++dx)
                corner[dz * 4 + dy * 2 + dx] = generated.at(iz + dz, iy + dy, ix + dx);

    const double fx   = generated.axes[0].blend[x];
    const double fy   = generated.axes[1].blend[y];
    const double fz   = generated.axes[2].blend[z];
    const auto   lerp = [](double a, double b, double t) { return a + (b - a) * t; };
    const double z0y0 = lerp(corner[0], corner[1], fx);
    const double z0y1 = lerp(corner[2], corner[3], fx);
    const double z1y0 = lerp(corner[4], corner[5], fx);
    const double z1y1 = lerp(corner[6], corner[7], fx);
    return lerp(lerp(z0y0, z0y1, fy), lerp(z1y0, z1y1, fy), fz);
}

struct generated_terrain_noise_layer {
    double                        amplitude{};
    generated_value_noise_lattice primary;
    generated_value_noise_lattice detail;
};

using generated_terrain_noise = std::vector<generated_terrain_noise_layer>;

[[nodiscard]] auto generate_terrain_noise(uint64_t seed, chunk_id id) -> generated_terrain_noise {
    perf_zone_cpu           zone("terrain:noise_prepare");
    generated_terrain_noise result;
    result.reserve(k_terrain_noise_layers.size());
    const glm::dvec3 origin         = chunk_origin_in_meters(id);
    const double     sample_spacing = cell_size_in_meters(id.lod);
    for (const terrain_noise_layer& layer : k_terrain_noise_layers) {
        const double weight = terrain_noise_layer_weight(id.lod, layer.lod);
        if (weight == 0.0)
            continue;
        result.push_back({.amplitude = layer.amplitude_meters * weight,
                          .primary   = generate_value_noise_lattice(seed,
                                                                    origin,
                                                                    sample_spacing,
                                                                    layer.wavelength_meters,
                                                                    layer.salt),
                          .detail    = generate_value_noise_lattice(seed,
                                                                    origin,
                                                                    sample_spacing,
                                                                    layer.wavelength_meters * 0.5,
                                                                    layer.salt ^ 0x9e3779b97f4a7c15ULL)});
    }
    return result;
}

[[nodiscard]] auto apply_generated_terrain_noise(double                         sdf,
                                                 const generated_terrain_noise& generated,
                                                 size_t                         z,
                                                 size_t                         y,
                                                 size_t                         x) noexcept -> double {
    for (const generated_terrain_noise_layer& layer : generated) {
        const double noise  = 0.75 * sample_generated_value_noise(layer.primary, z, y, x) +
                              0.25 * sample_generated_value_noise(layer.detail, z, y, x);
        sdf                += layer.amplitude * noise;
    }
    return sdf;
}

[[nodiscard]] auto apply_terrain_edits(double                        sdf,
                                       glm::dvec3                    position,
                                       std::span<const terrain_edit> edits,
                                       double                        influence_margin) noexcept -> double {
    for (const terrain_edit& edit : edits) {
        const double brush_sdf = glm::distance(position, edit.center) - edit.radius;
        if (brush_sdf >= influence_margin)
            continue;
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
        const double weight = terrain_noise_layer_weight(detail_lod, layer.lod);
        if (weight > 0.0)
            sdf += layer.amplitude_meters * weight * terrain_layer_noise(seed, position, layer);
    }
    return apply_terrain_edits(sdf, position, edits, std::numeric_limits<double>::infinity());
}

[[nodiscard]] auto encode_sdf(double sdf, double cell_size) noexcept -> int16_t {
    const double in_cells = std::clamp(sdf / cell_size, -127.996, 127.996);
    return static_cast<int16_t>(std::lround(in_cells * k_sdf_units_per_cell));
}
// Exact: cell sizes are powers of two, so encode_sdf(decode_sdf(q)) == q.
[[nodiscard]] auto decode_sdf(int16_t value, double cell_size) noexcept -> double {
    return static_cast<double>(value) / k_sdf_units_per_cell * cell_size;
}

constexpr size_t k_lattice_samples = k_chunk_size_in_vertices * k_chunk_size_in_vertices * k_chunk_size_in_vertices;

// Walks a baked chunk's runs in lattice order.
class baked_reader {
public:
    explicit baked_reader(const baked_chunk* p_baked) noexcept
        : m_p_baked(p_baked) {}
    auto next() noexcept -> std::optional<int16_t> {
        if (!m_p_baked)
            return std::nullopt;
        while (!m_skip && !m_store && m_run + 2 <= m_p_baked->runs.size()) {
            m_skip   = m_p_baked->runs[m_run];
            m_store  = m_p_baked->runs[m_run + 1];
            m_run   += 2;
        }
        if (m_skip) {
            --m_skip;
            return std::nullopt;
        }
        if (!m_store)
            return std::nullopt;
        --m_store;
        return m_p_baked->values[m_value++];
    }

private:
    const baked_chunk* m_p_baked;
    size_t             m_run{}, m_value{};
    uint32_t           m_skip{}, m_store{};
};

[[nodiscard]] auto baked_value_at(const baked_chunk& baked, size_t index) noexcept -> std::optional<int16_t> {
    size_t at = 0, value = 0;
    for (size_t run = 0; run + 2 <= baked.runs.size(); run += 2) {
        at += baked.runs[run];
        if (index < at)
            return std::nullopt;
        if (index < at + baked.runs[run + 1])
            return baked.values[value + (index - at)];
        at    += baked.runs[run + 1];
        value += baked.runs[run + 1];
    }
    return std::nullopt;
}

// A CSG edit also changes field values outside its sphere, so a lattice sample would depend on
// which edits its chunk happened to gather. Lattice samples ignore an edit beyond this margin, and
// every chunk, root and authoritative region gathers edits by the same margin, so every chunk
// holding a sample computes the same value for it. Two cells keep every lattice edge that crosses
// the sphere inside the margin.
[[nodiscard]] auto edit_influence_margin(int lod) noexcept -> double {
    return 2.0 * cell_size_in_meters(lod);
}

[[nodiscard]] auto edit_influences_aabb(const terrain_edit& edit,
                                        int                 lod,
                                        glm::dvec3          min_corner,
                                        glm::dvec3          max_corner) noexcept -> bool {
    return point_aabb_distance(edit.center, min_corner, max_corner) < edit.radius + edit_influence_margin(lod);
}

[[nodiscard]] auto revision_for_edits(std::span<const terrain_edit> edits, const baked_chunk* p_baked) noexcept -> uint64_t {
    uint64_t revision = p_baked ? hash_mix(p_baked->watermark ^ 0xba4edba4edULL) : 0;
    for (const terrain_edit& edit : edits)
        revision = hash_mix(revision ^ edit.id);
    return revision;
}

auto for_each_root_of(const terrain_edit& edit, const auto& visit) -> void {
    const double   reach     = edit.radius + edit_influence_margin(15);
    const auto     minimum   = edit.center - glm::dvec3{reach};
    const chunk_id min_root  = locate(glm::dvec3{std::nextafter(minimum.x, -INFINITY), std::nextafter(minimum.y, -INFINITY), std::nextafter(minimum.z, -INFINITY)}, 15).id;
    const chunk_id max_root  = locate(edit.center + glm::dvec3(reach), 15).id;
    const int64_t  root_span = int64_t{1} << 15;
    for (int64_t z = min_root.z; z <= max_root.z; z += root_span)
        for (int64_t y = min_root.y; y <= max_root.y; y += root_span)
            for (int64_t x = min_root.x; x <= max_root.x; x += root_span)
                visit(chunk_id{15, z, y, x});
}

// Every chunk, at every LOD, whose lattice the edit can change.
auto for_each_chunk_influenced(const terrain_edit& edit, const auto& visit) -> void {
    for (int lod = 0; lod <= 15; ++lod) {
        const double  reach   = edit.radius + edit_influence_margin(lod);
        const auto    minimum = edit.center - glm::dvec3{reach};
        const auto    low     = locate(glm::dvec3{std::nextafter(minimum.x, -INFINITY), std::nextafter(minimum.y, -INFINITY), std::nextafter(minimum.z, -INFINITY)}, lod).id;
        const auto    high    = locate(edit.center + glm::dvec3{reach}, lod).id;
        const int64_t span    = int64_t{1} << lod;
        for (int64_t z = low.z; z <= high.z; z += span)
            for (int64_t y = low.y; y <= high.y; y += span)
                for (int64_t x = low.x; x <= high.x; x += span) {
                    const chunk_id id{lod, z, y, x};
                    const auto     origin = chunk_origin_in_meters(id);
                    if (edit_influences_aabb(edit, lod, origin, origin + glm::dvec3{chunk_span_in_meters(lod)}))
                        visit(id);
                }
    }
}

// The encoded lattice of a chunk: the generated field, then the baked lattice where there is one,
// then the edits. Without a bake this is exactly encode(edits(generated)).
auto compute_lattice(uint64_t                                    seed,
                     chunk_id                                    id,
                     std::span<const terrain_edit>               edits,
                     const baked_chunk*                          p_baked,
                     array3d<int16_t, k_chunk_size_in_vertices>& result,
                     array3d<int16_t, k_chunk_size_in_vertices>* p_generated) -> void {
    perf_zone_cpu                                  lattice_zone("terrain:sdf_lattice");
    const double                                   cell_size       = cell_size_in_meters(id.lod);
    const glm::dvec3                               origin          = chunk_origin_in_meters(id);
    const std::shared_ptr<const web_gather_result> web             = gather_web_for_root(seed, id.get_root());
    const generated_terrain_noise                  generated_noise = generate_terrain_noise(seed, id);
    baked_reader                                   baked(p_baked);
    for (size_t z = 0; z < k_chunk_size_in_vertices; ++z) {
        for (size_t y = 0; y < k_chunk_size_in_vertices; ++y) {
            for (size_t x = 0; x < k_chunk_size_in_vertices; ++x) {
                const glm::dvec3 position = origin + glm::dvec3(static_cast<double>(x) * cell_size,
                                                                static_cast<double>(y) * cell_size,
                                                                static_cast<double>(z) * cell_size);
                double           sdf      = accelerated_distance_to_web(position, *web);
                sdf                       = apply_generated_terrain_noise(sdf, generated_noise, z, y, x);
                if (p_generated || p_baked) {
                    const auto generated = encode_sdf(sdf, cell_size);
                    if (p_generated)
                        p_generated->data[z][y][x] = generated;
                    if (p_baked)
                        sdf = decode_sdf(baked.next().value_or(generated), cell_size);
                }
                sdf                  = apply_terrain_edits(sdf, position, edits, edit_influence_margin(id.lod));
                result.data[z][y][x] = encode_sdf(sdf, cell_size);
            }
        }
    }
}

// The chunk's lattice after the given edits, kept where it differs from the generated field.
auto bake_chunk(uint64_t seed, chunk_id id, std::span<const terrain_edit> edits, const baked_chunk* p_baked, terrain_edit_id watermark) -> std::shared_ptr<const baked_chunk> {
    auto lattice   = std::make_unique<array3d<int16_t, k_chunk_size_in_vertices>>();
    auto generated = std::make_unique<array3d<int16_t, k_chunk_size_in_vertices>>();
    compute_lattice(seed, id, edits, p_baked, *lattice, generated.get());
    auto           baked = std::make_shared<baked_chunk>(baked_chunk{.id = id, .watermark = watermark});
    const int16_t* final = &lattice->data[0][0][0];
    const int16_t* base  = &generated->data[0][0][0];
    for (size_t at = 0; at < k_lattice_samples;) {
        size_t skip = 0;
        while (at + skip < k_lattice_samples && final[at + skip] == base[at + skip])
            ++skip;
        size_t store = 0;
        while (at + skip + store < k_lattice_samples && final[at + skip + store] != base[at + skip + store])
            ++store;
        if (store) {
            baked->runs.push_back(static_cast<uint32_t>(skip));
            baked->runs.push_back(static_cast<uint32_t>(store));
            baked->values.insert(baked->values.end(), final + at + skip, final + at + skip + store);
        }
        at += skip + store;
    }
    return baked;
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
    perf_zone_cpu         zone("terrain:topology_links");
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

// Value noise's bounded quintic derivative plus the exact SDF and CSG operators gives a
// conservative global Lipschitz bound below this.
constexpr double k_field_lipschitz_bound = 5.0;

auto generate_terrain_chunk(uint64_t                      seed,
                            chunk_id                      id,
                            std::span<const terrain_edit> edits,
                            uint64_t                      source_revision,
                            const baked_chunk*            p_baked) -> chunk {
    perf_zone_cpu                                  zone("terrain:chunk_generate", std::source_location::current(), {.lod = id.lod, .chunk_x = id.x, .chunk_y = id.y, .chunk_z = id.z, .revision = source_revision});
    const double                                   cell_size = cell_size_in_meters(id.lod);
    const double                                   span      = chunk_span_in_meters(id.lod);
    const glm::dvec3                               origin    = chunk_origin_in_meters(id);
    const std::shared_ptr<const web_gather_result> web       = gather_web_for_root(seed, id.get_root());

    // The Lipschitz bound makes this test safe: it cannot throw away a surface hidden inside the
    // chunk. Baked edits are gone, so a baked chunk is never classified from its centre.
    if (!p_baked) {
        const glm::dvec3 center     = origin + glm::dvec3(span * 0.5);
        const double     center_sdf = sample_cascade_sdf(seed, center, id.lod, *web, edits);
        const double     radius     = std::sqrt(3.0) * span * 0.5;
        if (center_sdf - k_field_lipschitz_bound * radius > 0.0)
            return {.m_content = chunk_content::empty, .m_source_revision = source_revision};
        if (center_sdf + k_field_lipschitz_bound * radius < 0.0)
            return {.m_content = chunk_content::solid, .m_source_revision = source_revision};
    }

    auto surface = std::make_shared<chunk_surface_data>();
    compute_lattice(seed, id, edits, p_baked, surface->signed_distance, nullptr);

    // Eight vertex samples form a bounded, cell-centred volume-fraction estimate. This data is
    // for gameplay density queries; marching never mistakes it for a vertex field.
    const double cell_half_diagonal = std::sqrt(3.0) * cell_size * 0.5;
    {
        perf_zone_cpu density_zone("terrain:density");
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
    }

    return {.m_content         = chunk_content::surface,
            .m_surface         = std::move(surface),
            .m_source_revision = source_revision};
}

auto world::capture_generation_input_locked(chunk_id id, terrain_edit_id up_to) const -> generation_input {
    generation_input result;
    if (const auto baked = m_baked.find(id); baked != m_baked.end())
        result.baked = baked->second;
    const terrain_edit_id after      = result.baked ? result.baked->watermark : 0;
    const glm::dvec3      min_corner = chunk_origin_in_meters(id);
    const glm::dvec3      max_corner = min_corner + glm::dvec3(chunk_span_in_meters(id.lod));
    if (const auto root_it = m_edit_ids_by_root.find(id.get_root()); root_it != m_edit_ids_by_root.end()) {
        result.edits.reserve(root_it->second.size());
        for (terrain_edit_id edit_id : root_it->second) {
            if (edit_id <= after || edit_id > up_to)
                continue;
            if (const auto edit_it = m_edits.find(edit_id);
                edit_it != m_edits.end() && edit_influences_aabb(edit_it->second, id.lod, min_corner, max_corner))
                result.edits.push_back(edit_it->second);
        }
    }
    std::sort(result.edits.begin(), result.edits.end(), [](const terrain_edit& a, const terrain_edit& b) {
        return a.id < b.id;
    });
    result.revision = revision_for_edits(result.edits, result.baked.get());
    return result;
}

auto world::register_edit_locked(const terrain_edit& edit) -> void {
    m_edits.emplace(edit.id, edit);
    for_each_root_of(edit, [&](chunk_id root) { m_edit_ids_by_root[root].push_back(edit.id); });
}

auto world::edit_count() const -> size_t {
    std::scoped_lock lock(m_lock);
    return m_edits.size();
}

auto world::next_edit_id() const -> terrain_edit_id {
    std::scoped_lock lock(m_lock);
    return m_next_edit_id;
}

auto world::volumes_revision() const -> uint64_t {
    std::scoped_lock lock(m_lock);
    return m_volumes_revision;
}

auto world::volumes_snapshot() const -> terrain_volumes {
    std::scoped_lock lock(m_lock);
    terrain_volumes  result{.boxes = m_baked_boxes};
    for (const auto& [id, baked] : m_baked)
        result.chunks.push_back(*baked);
    std::ranges::sort(result.chunks, {}, [](const baked_chunk& baked) { return std::tuple{baked.id.lod, baked.id.z, baked.id.y, baked.id.x}; });
    return result;
}

auto world::restore(std::span<const terrain_edit> edits, terrain_volumes volumes, terrain_edit_id next_edit_id) -> std::vector<authoritative_region> {
    std::scoped_lock lock(m_lock);
    if (m_replica || !m_edits.empty() || !m_baked.empty() || m_next_edit_id != 1 || m_edit_revision.load())
        throw std::logic_error("terrain restore requires an empty authority");
    if (!next_edit_id)
        throw std::runtime_error("invalid saved terrain edit counter");
    terrain_edit_id previous = 0;
    for (const auto& edit : edits) {
        if (edit.id <= previous || edit.id >= next_edit_id || edit.operation >= terraform_operation::count || !serial_valid(edit))
            throw std::runtime_error("invalid saved terrain edit");
        previous = edit.id;
    }
    for (auto& baked : volumes.chunks) {
        if (baked.watermark >= next_edit_id || !serial_valid(baked))
            throw std::runtime_error("invalid saved terrain volume");
        const auto id = baked.id;
        if (!m_baked.emplace(id, std::make_shared<const baked_chunk>(std::move(baked))).second)
            throw std::runtime_error("duplicate saved terrain volume");
    }
    std::vector<authoritative_region> regions;
    for (const auto& box : volumes.boxes)
        regions.push_back({.revision = regions.size() + 1, .minimum = box.minimum, .maximum = box.maximum});
    for (const auto& edit : edits) {
        register_edit_locked(edit);
        regions.push_back({.revision = regions.size() + 1, .minimum = edit.center - glm::dvec3{edit.radius}, .maximum = edit.center + glm::dvec3{edit.radius}, .edit = edit});
    }
    if (!std::ranges::all_of(regions, valid_region))
        throw std::runtime_error("invalid saved terrain bounds");
    m_baked_boxes  = std::move(volumes.boxes);
    m_next_edit_id = next_edit_id;
    m_edit_revision.store(regions.size(), std::memory_order_release);
    return regions;
}

auto world::bake_step(size_t budget, size_t threshold, thread_pool* p_workers, task_group* p_jobs) -> std::vector<authoritative_region> {
    if (m_replica)
        throw std::logic_error("only the server bakes terrain");
    terrain_edit_id watermark;
    {
        std::scoped_lock lock(m_lock);
        if (!m_bake) {
            if (m_edits.size() < threshold || m_edits.empty())
                return {};
            bake_job                                                     job{.watermark = m_next_edit_id - 1};
            std::unordered_set<chunk_id, chunk_id::hasher>               chunks;
            std::map<std::tuple<int64_t, int64_t, int64_t>, terrain_box> boxes;
            constexpr double                                             k_box_cell = 64.0;
            for (const auto& [id, edit] : m_edits) {
                for_each_chunk_influenced(edit, [&](chunk_id chunk) { chunks.insert(chunk); });
                const auto cell = glm::floor(edit.center / k_box_cell);
                const auto key  = std::tuple{static_cast<int64_t>(cell.x), static_cast<int64_t>(cell.y), static_cast<int64_t>(cell.z)};
                const auto low = edit.center - glm::dvec3{edit.radius}, high = edit.center + glm::dvec3{edit.radius};
                const auto [found, inserted] = boxes.try_emplace(key, terrain_box{low, high});
                if (!inserted)
                    found->second = {glm::min(found->second.minimum, low), glm::max(found->second.maximum, high)};
            }
            job.pending.assign(chunks.begin(), chunks.end());
            for (const auto& [key, box] : boxes)
                job.boxes.push_back(box);
            m_bake = std::move(job);
        }
        watermark = m_bake->watermark;
    }
    const auto install = [this](chunk_id id, std::shared_ptr<const baked_chunk> baked) {
        if (baked->values.empty())
            m_baked.erase(id);
        else
            m_baked.insert_or_assign(id, std::move(baked));
    };
    for (size_t step = 0; step < budget; ++step) {
        chunk_id         id;
        generation_input input;
        {
            std::scoped_lock lock(m_lock);
            if (m_bake->pending.empty() || (p_workers && m_bake->running >= budget))
                break;
            id = m_bake->pending.back();
            m_bake->pending.pop_back();
            input = capture_generation_input_locked(id, watermark);
            ++m_bake->running;
        }
        auto work = [this, id, input = std::move(input), watermark, install] {
            auto             baked = bake_chunk(m_seed, id, input.edits, input.baked.get(), watermark);
            std::scoped_lock lock(m_lock);
            install(id, std::move(baked));
            --m_bake->running;
        };
        if (!p_workers) {
            work();
            continue;
        }
        if (!p_jobs->submit(*p_workers, std::move(work), 0, "terrain:bake")) {
            std::scoped_lock lock(m_lock);
            m_bake->pending.push_back(id);
            --m_bake->running;
            break;
        }
    }
    std::scoped_lock lock(m_lock);
    if (!m_bake->pending.empty() || m_bake->running)
        return {};
    std::erase_if(m_edits, [&](const auto& item) { return item.first <= watermark; });
    m_edit_ids_by_root.clear();
    std::vector<terrain_edit_id> remaining;
    for (const auto& [id, edit] : m_edits)
        remaining.push_back(id);
    std::ranges::sort(remaining);
    for (const auto id : remaining)
        for_each_root_of(m_edits.at(id), [&](chunk_id root) { m_edit_ids_by_root[root].push_back(id); });
    std::vector<authoritative_region> regions;
    for (const auto& box : m_bake->boxes) {
        m_baked_boxes.push_back(box);
        regions.push_back({.revision = m_edit_revision.fetch_add(1, std::memory_order_acq_rel) + 1, .minimum = box.minimum, .maximum = box.maximum});
    }
    ++m_volumes_revision;
    m_bake.reset();
    return regions;
}

auto world::edits_snapshot() const -> std::vector<terrain_edit> {
    std::scoped_lock          lock(m_lock);
    std::vector<terrain_edit> result;
    for (const auto& [id, edit] : m_edits)
        result.push_back(edit);
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    return result;
}

// Chunks a baked box covers come from the server, and must include every later edit too.
auto world::required_revision_locked(chunk_id id) const -> uint64_t {
    uint64_t   revision = 0, baked = 0;
    const auto found = m_regions_by_root.find(id.get_root());
    if (found == m_regions_by_root.end())
        return 0;
    const auto minimum = chunk_origin_in_meters(id) - glm::dvec3{edit_influence_margin(id.lod)};
    const auto maximum = chunk_origin_in_meters(id) + glm::dvec3{chunk_span_in_meters(id.lod) + edit_influence_margin(id.lod)};
    for (const auto index : found->second) {
        const auto& region = m_regions[index];
        if (region.minimum.x <= maximum.x && minimum.x <= region.maximum.x && region.minimum.y <= maximum.y && minimum.y <= region.maximum.y && region.minimum.z <= maximum.z && minimum.z <= region.maximum.z) {
            revision = std::max(revision, region.revision);
            if (!region.edit)
                baked = std::max(baked, region.revision);
        }
    }
    return baked ? revision : 0;
}
auto world::required_authoritative_revision(chunk_id id) const -> uint64_t {
    std::scoped_lock lock(m_lock);
    return required_revision_locked(id);
}
auto world::can_generate_locally(chunk_id id) const -> bool {
    std::scoped_lock lock(m_lock);
    return !m_replica || required_revision_locked(id) == 0;
}

auto world::missing_authoritative_chunks(const chunk_distance_map& requested) const -> std::vector<std::pair<chunk_id, double>> {
    std::scoped_lock                         lock(m_lock);
    std::vector<std::pair<chunk_id, double>> result;
    if (!m_replica || m_regions.empty())
        return result;
    for (auto [id, distance] : requested) {
        const auto required = required_revision_locked(id);
        if (!required)
            continue;
        const auto found = m_received_revisions.find(id);
        if (found == m_received_revisions.end() || found->second < required)
            result.emplace_back(id, distance);
    }
    return result;
}
auto world::apply_authoritative_region(const authoritative_region& value) -> void {
    const double limit = (static_cast<double>(INT32_MAX) - 16) * k_junction_grid_cell_size;
    for (int axis = 0; axis < 3; ++axis)
        if (!std::isfinite(value.minimum[axis]) || !std::isfinite(value.maximum[axis]) || value.minimum[axis] > value.maximum[axis] || std::abs(value.minimum[axis]) > limit || std::abs(value.maximum[axis]) > limit || value.maximum[axis] - value.minimum[axis] > 2 * chunk_span_in_meters(15))
            throw std::invalid_argument("invalid authoritative bounds");
    std::scoped_lock lock(m_lock);
    if (!m_replica)
        throw std::logic_error("region metadata belongs to a replica");
    if (value.revision <= m_edit_revision.load())
        return;
    if (value.revision != m_edit_revision.load() + 1)
        throw std::runtime_error("terrain revision gap");
    if (value.edit) {
        if (!value.edit->id || m_edits.contains(value.edit->id) || value.edit->operation >= terraform_operation::count || !serial_valid(*value.edit))
            throw std::runtime_error("invalid replicated terrain edit");
        register_edit_locked(*value.edit);
    }
    const auto index = m_regions.size();
    m_regions.push_back(value);
    const auto        minimum = value.minimum - glm::dvec3{edit_influence_margin(15)};
    const auto        low     = locate(glm::dvec3{std::nextafter(minimum.x, -INFINITY), std::nextafter(minimum.y, -INFINITY), std::nextafter(minimum.z, -INFINITY)}, 15).id;
    const auto        high    = locate(value.maximum + glm::dvec3{edit_influence_margin(15)}, 15).id;
    constexpr int64_t span    = int64_t{1} << 15;
    for (int64_t z = low.z; z <= high.z; z += span)
        for (int64_t y = low.y; y <= high.y; y += span)
            for (int64_t x = low.x; x <= high.x; x += span)
                m_regions_by_root[{15, z, y, x}].push_back(index);
    m_edit_revision.store(value.revision, std::memory_order_release);
}
auto world::apply_authoritative_chunk(const authoritative_chunk& value) -> bool {
    if (value.id.lod < 0 || value.id.lod > 15)
        throw std::invalid_argument("invalid snapshot LOD");
    const int64_t span = int64_t{1} << value.id.lod;
    for (auto coordinate : {value.id.x, value.id.y, value.id.z})
        if (coordinate % span != 0)
            throw std::invalid_argument("unaligned snapshot address");
    if (value.value.m_content > chunk_content::surface || (value.value.m_content == chunk_content::surface && !value.value.m_surface))
        throw std::invalid_argument("invalid snapshot payload");
    std::scoped_lock lock(m_lock);
    if (!m_replica)
        throw std::logic_error("snapshots belong to a replica");
    if (value.revision > m_edit_revision.load())
        throw std::runtime_error("snapshot precedes its terrain metadata");
    if (value.revision < required_revision_locked(value.id))
        return false;
    const auto previous = m_received_revisions.find(value.id);
    if (previous != m_received_revisions.end() && previous->second > value.revision)
        return false;
    if (!value.value.m_version || (value.value.m_version >> 63))
        throw std::runtime_error("invalid server chunk version");
    m_chunks.insert_or_assign(value.id, value.value);
    m_received_revisions[value.id] = value.revision;
    m_data_revision.fetch_add(1, std::memory_order_release);
    return true;
}

auto world::get_or_create_chunk(chunk_id id) -> chunk {
    perf_zone_cpu zone("terrain:chunk_request", std::source_location::current(), {.lod = id.lod, .chunk_x = id.x, .chunk_y = id.y, .chunk_z = id.z});
    for (;;) {
        generation_input input;
        {
            std::scoped_lock lock(m_lock);
            if (m_replica && required_revision_locked(id)) {
                const auto existing = m_chunks.find(id);
                const auto received = m_received_revisions.find(id);
                if (existing != m_chunks.end() && received != m_received_revisions.end() && received->second >= required_revision_locked(id))
                    return existing->second;
                throw authoritative_chunk_pending{};
            }
            input = capture_generation_input_locked(id);
            if (const auto it = m_chunks.find(id);
                it != m_chunks.end() && it->second.m_source_revision == input.revision)
                return it->second;
        }

        const uint64_t                     revision = input.revision;
        const chunk_generation_key         build_key{.id = id, .revision = revision};
        const std::shared_ptr<const chunk> built = m_chunk_builds.get_or_generate(
            build_key,
            [this, id, input = std::move(input)] {
                // The durable world cache may have been populated after this caller captured its
                // inputs but before it won the transient single-flight entry.
                {
                    std::scoped_lock lock(m_lock);
                    if (const auto found = m_chunks.find(id);
                        found != m_chunks.end() && found->second.m_source_revision == input.revision)
                        return found->second;
                }
                return generate_terrain_chunk(m_seed, id, input.edits, input.revision, input.baked.get());
            });

        std::optional<chunk> result;
        bool                 blocked = false;
        {
            std::scoped_lock       lock(m_lock);
            const generation_input current = capture_generation_input_locked(id);
            blocked                        = m_replica && required_revision_locked(id) != 0;
            if (!blocked && current.revision == revision) {
                if (const auto found = m_chunks.find(id);
                    found != m_chunks.end() && found->second.m_source_revision == revision) {
                    result = found->second;
                } else {
                    chunk published     = *built;
                    published.m_version = m_next_chunk_version++ | (m_replica ? uint64_t{1} << 63 : 0);
                    m_chunks.insert_or_assign(id, published);
                    m_data_revision.fetch_add(1, std::memory_order_release);
                    result = std::move(published);
                }
            }
        }
        m_chunk_builds.erase(build_key);
        if (blocked)
            throw authoritative_chunk_pending{};
        if (!result)
            continue;
        return *result;
    }
}

auto world::prepare_generation_root(chunk_id id) const -> void {
    static_cast<void>(gather_web_for_root(m_seed, id.get_root()));
}

auto world::generation_root_is_ready(chunk_id id) const -> bool {
    return static_cast<bool>(g_web_gather_cache.try_get({m_seed, id.get_root()}));
}

auto world::build_chunk(chunk_id id) const -> chunk {
    if (m_replica)
        throw std::logic_error("replicas build chunks through the cache");
    generation_input input;
    {
        std::scoped_lock lock(m_lock);
        input = capture_generation_input_locked(id);
    }
    return generate_terrain_chunk(m_seed, id, input.edits, input.revision, input.baked.get());
}

auto world::chunk_source_revision(chunk_id id) const -> uint64_t {
    std::scoped_lock lock(m_lock);
    return capture_generation_input_locked(id).revision;
}

auto world::surface_may_be_near(glm::dvec3 point, double reach) const -> bool {
    {
        std::scoped_lock lock(m_lock);
        for (const auto& box : m_baked_boxes)
            if (glm::distance(glm::clamp(point, box.minimum, box.maximum), point) <= reach)
                return true;
        const auto        low = locate(point - glm::dvec3(reach), 15).id, high = locate(point + glm::dvec3(reach), 15).id;
        constexpr int64_t step = int64_t{1} << 15;
        for (int64_t z = low.z; z <= high.z; z += step)
            for (int64_t y = low.y; y <= high.y; y += step)
                for (int64_t x = low.x; x <= high.x; x += step)
                    if (const auto root = m_edit_ids_by_root.find({15, z, y, x}); root != m_edit_ids_by_root.end())
                        for (const auto edit_id : root->second)
                            if (const auto edit = m_edits.find(edit_id); edit != m_edits.end() && glm::distance(edit->second.center, point) <= reach + edit->second.radius)
                                return true;
    }
    return std::abs(generated_signed_distance(m_seed, point, 0)) <= k_field_lipschitz_bound * reach;
}

auto world::try_get_chunk(chunk_id id) const -> std::optional<chunk> {
    std::scoped_lock lock(m_lock);
    const auto       it = m_chunks.find(id);
    return it == m_chunks.end() ? std::nullopt : std::optional<chunk>{it->second};
}

auto world::chunk_is_current(chunk_id id) const -> bool {
    std::scoped_lock lock(m_lock);
    const auto       it = m_chunks.find(id);
    if (it == m_chunks.end())
        return false;
    if (m_replica)
        if (const auto required = required_revision_locked(id)) {
            const auto received = m_received_revisions.find(id);
            return received != m_received_revisions.end() && received->second >= required;
        }
    return it->second.m_source_revision == capture_generation_input_locked(id).revision;
}

auto world::sample_signed_distance(glm::dvec3 world_position, int detail_lod) const -> double {
    if (m_replica) {
        const auto address = locate(world_position, std::clamp(detail_lod, 0, 15)).id;
        if (required_authoritative_revision(address)) {
            if (!chunk_is_current(address))
                throw authoritative_chunk_pending{};
            const auto value = *try_get_chunk(address);
            const auto point = (world_position - chunk_origin_in_meters(address)) / cell_size_in_meters(address.lod);
            const int  x     = std::clamp(static_cast<int>(point.x), 0, static_cast<int>(k_chunk_size_in_cells) - 1);
            const int  y     = std::clamp(static_cast<int>(point.y), 0, static_cast<int>(k_chunk_size_in_cells) - 1);
            const int  z     = std::clamp(static_cast<int>(point.z), 0, static_cast<int>(k_chunk_size_in_cells) - 1);
            const auto f     = point - glm::dvec3{x, y, z};
            double     sum   = 0;
            for (int dz = 0; dz < 2; ++dz)
                for (int dy = 0; dy < 2; ++dy)
                    for (int dx = 0; dx < 2; ++dx)
                        sum += value.signed_distance_at(z + dz, y + dy, x + dx, address.lod) * (dx ? f.x : 1 - f.x) * (dy ? f.y : 1 - f.y) * (dz ? f.z : 1 - f.z);
            return sum;
        }
    }
    std::vector<terrain_edit> edits;
    {
        std::scoped_lock lock(m_lock);
        edits.reserve(m_edits.size());
        for (const auto& [id, edit] : m_edits)
            edits.push_back(edit);
    }
    std::sort(edits.begin(), edits.end(), [](const terrain_edit& a, const terrain_edit& b) { return a.id < b.id; });
    return sample_authority(world_position, std::clamp(detail_lod, 0, 15), edits);
}

// In a baked chunk the field is the lattice's trilinear interpolation, as replicas see snapshots.
auto world::sample_authority(glm::dvec3 position, int detail_lod, std::span<const terrain_edit> edits) const -> double {
    const auto                         address = locate(position, detail_lod).id;
    std::shared_ptr<const baked_chunk> baked;
    {
        std::scoped_lock lock(m_lock);
        if (const auto found = m_baked.find(address); found != m_baked.end())
            baked = found->second;
    }
    const auto& web = *gather_web_for_root(m_seed, address.get_root());
    if (!baked)
        return sample_cascade_sdf(m_seed, position, detail_lod, web, edits);
    std::vector<terrain_edit> later;
    for (const auto& edit : edits)
        if (edit.id > baked->watermark)
            later.push_back(edit);
    const double cell   = cell_size_in_meters(address.lod);
    const auto   origin = chunk_origin_in_meters(address);
    const auto   point  = (position - origin) / cell;
    const int    x      = std::clamp(static_cast<int>(point.x), 0, static_cast<int>(k_chunk_size_in_cells) - 1);
    const int    y      = std::clamp(static_cast<int>(point.y), 0, static_cast<int>(k_chunk_size_in_cells) - 1);
    const int    z      = std::clamp(static_cast<int>(point.z), 0, static_cast<int>(k_chunk_size_in_cells) - 1);
    const auto   f      = point - glm::dvec3{x, y, z};
    double       sum    = 0;
    for (int dz = 0; dz < 2; ++dz)
        for (int dy = 0; dy < 2; ++dy)
            for (int dx = 0; dx < 2; ++dx) {
                const auto corner  = origin + glm::dvec3{x + dx, y + dy, z + dz} * cell;
                const auto index   = (static_cast<size_t>(z + dz) * k_chunk_size_in_vertices + static_cast<size_t>(y + dy)) * k_chunk_size_in_vertices + static_cast<size_t>(x + dx);
                const auto stored  = baked_value_at(*baked, index).value_or(encode_sdf(sample_cascade_sdf(m_seed, corner, address.lod, web, {}), cell));
                const auto value   = apply_terrain_edits(decode_sdf(stored, cell), corner, later, edit_influence_margin(address.lod));
                sum               += value * (dx ? f.x : 1 - f.x) * (dy ? f.y : 1 - f.y) * (dz ? f.z : 1 - f.z);
            }
    return sum;
}

auto generated_signed_distance(uint64_t seed, glm::dvec3 position, int detail_lod) -> double {
    return sample_cascade_sdf(seed, position, std::clamp(detail_lod, 0, 15), *gather_web_for_root(seed, locate(position, 15).id), {});
}

auto generated_gradient(uint64_t seed, glm::dvec3 position, double step) -> glm::dvec3 {
    glm::dvec3 result;
    for (int axis = 0; axis < 3; ++axis) {
        glm::dvec3 offset{};
        offset[axis] = step;
        result[axis] = (generated_signed_distance(seed, position + offset, 0) - generated_signed_distance(seed, position - offset, 0)) / (2 * step);
    }
    return result;
}

auto project_to_generated_surface(uint64_t seed, glm::dvec3 position, double step, int iterations) -> std::optional<glm::dvec3> {
    double value = generated_signed_distance(seed, position, 0);
    for (int i = 0; i < iterations && std::abs(value) > 0.005; ++i) {
        const auto slope   = generated_gradient(seed, position, step);
        const auto length2 = glm::dot(slope, slope);
        if (length2 < 0.04)
            return std::nullopt;
        position -= slope * (value / length2);
        value     = generated_signed_distance(seed, position, 0);
    }
    if (std::abs(value) > 0.05)
        return std::nullopt;
    return position;
}

auto terrain_color(uint64_t seed, glm::dvec3 position, int lod) noexcept -> glm::vec3 {
    static constexpr std::array<glm::vec3, 6> palette{
        {{0.62f, 0.38f, 0.24f},
         {0.70f, 0.56f, 0.36f},
         {0.48f, 0.50f, 0.30f},
         {0.36f, 0.42f, 0.52f},
         {0.55f, 0.40f, 0.52f},
         {0.72f, 0.66f, 0.58f}}
    };
    const double cell = cell_size_in_meters(lod);
    const auto   band = [&](double wavelength, uint64_t salt) {
        const double weight = std::clamp(wavelength / (4.0 * cell) - 1.0, 0.0, 1.0);
        return weight > 0.0 ? weight * value_noise(seed, position, wavelength, salt) : 0.0;
    };
    const double region = 0.75 * value_noise(seed, position, 9000.0, 0xc0102ULL) + 0.25 * value_noise(seed, position, 3000.0, 0xc0103ULL);
    const double index  = std::clamp((region * 1.4 + 1.0) * 0.5 + 0.35 * band(400.0, 0xc0104ULL), 0.0, 1.0) * static_cast<double>(palette.size() - 1);
    const auto   low    = std::min(static_cast<size_t>(index), palette.size() - 2);
    const double blend  = smoothstep5(std::clamp(index - static_cast<double>(low), 0.0, 1.0));
    const double shade  = 1.0 + 0.18 * band(60.0, 0xc0105ULL) + 0.08 * band(4.0, 0xc0106ULL);
    const auto   albedo = glm::mix(palette[low], palette[low + 1], static_cast<float>(blend));
    return glm::clamp(albedo * static_cast<float>(shade), glm::vec3{0.0f}, glm::vec3{1.0f});
}

auto describe_generation(uint64_t seed, glm::dvec3 position) -> std::string {
    const auto  root = locate(position, 15).id;
    const auto& web  = *gather_web_for_root(seed, root);
    std::string out  = fmt::format("Root L15 {} {} {}, {} junctions, {} links\n", root.x >> 15, root.y >> 15, root.z >> 15, web.junctions.junction_centers.size(), web.links.links.size());
    if (!web.junctions.junction_centers.empty()) {
        const auto nearest  = *std::ranges::min_element(web.junctions.junction_centers, {}, [&](glm::dvec3 c) { return glm::distance(c, position); });
        const auto cell     = junction_cell_of(nearest);
        const auto jitter   = nearest / k_junction_grid_cell_size - glm::dvec3{cell};
        out                += fmt::format("Junction {} {} {} jitter {:.3f} {:.3f} {:.3f}, surface {:+.0f} m\n", cell.x, cell.y, cell.z, jitter.x, jitter.y, jitter.z, glm::distance(nearest, position) - k_junction_radius);
    }
    if (!web.links.links.empty()) {
        const auto& link = *std::ranges::min_element(web.links.links, {}, [&](const auto& l) { return distance_to_link_surface(position, l[0], l[1]); });
        const auto  a = junction_cell_of(link[0]), b = junction_cell_of(link[1]);
        out += fmt::format("Link {} {} {} to {} {} {} roll {:.3f} < {:.2f}, surface {:+.0f} m\n", a.x, a.y, a.z, b.x, b.y, b.z, link_spawn_roll(seed, link[0], link[1]), k_link_spawn_chance, distance_to_link_surface(position, link[0], link[1]));
    }
    for (const auto& layer : k_terrain_noise_layers) {
        const auto cell     = glm::floor(position / layer.wavelength_meters);
        const auto primary  = value_noise(seed, position, layer.wavelength_meters, layer.salt);
        const auto detail   = value_noise(seed, position, layer.wavelength_meters * 0.5, layer.salt ^ 0x9e3779b97f4a7c15ULL);
        out                += fmt::format("Band L{} {:.0f} m, amplitude {:.0f} m: cell {:.0f} {:.0f} {:.0f}, noise {:+.3f} {:+.3f}, {:+.1f} m\n  corners", layer.lod, layer.wavelength_meters, layer.amplitude_meters, cell.x, cell.y, cell.z, primary, detail, layer.amplitude_meters * (0.75 * primary + 0.25 * detail));
        for (int i = 0; i < 8; ++i)
            out += fmt::format(" {:+.2f}", lattice_value(seed, static_cast<int64_t>(cell.x) + (i & 1), static_cast<int64_t>(cell.y) + (i >> 1 & 1), static_cast<int64_t>(cell.z) + (i >> 2), layer.salt));
        out += '\n';
    }
    out += "Signed distance by LOD (chunk index):";
    for (int lod = 15; lod >= 0; --lod) {
        const auto id  = locate(position, lod).id;
        out           += fmt::format("{}L{} {} {} {} {:+.1f}", lod % 2 ? "\n" : "  ", lod, id.x >> lod, id.y >> lod, id.z >> lod, sample_cascade_sdf(seed, position, lod, web, {}));
    }
    return out;
}

namespace {

constexpr double k_environment_soft_edge      = 400.0;  // Softens the rock boundary so the blur varies smoothly.
constexpr double k_environment_noise_reach    = 6500.0; // Beyond the largest noise band and the soft edge.
// Nodes from one before the chunk's first cell corner to two past its last, so a B-spline sample
// anywhere in the chunk reads only this chunk.
constexpr int    k_environment_nodes          = static_cast<int>(k_chunk_size_in_cells) + 3;
// Rock occupancy is sampled at twice the node rate, covering every node's kernel, then blurred.
constexpr double k_environment_sample_spacing = k_environment_node_spacing / 2;
constexpr int    k_environment_kernel_reach   = static_cast<int>(k_environment_kernel_radius / k_environment_sample_spacing);
constexpr int    k_environment_samples        = (k_environment_nodes - 1) * 2 + 1 + 2 * k_environment_kernel_reach;
constexpr int    k_environment_block          = 4; // Samples per axis sharing one uniformity test.

// Index offsets of the sample grid points inside the kernel sphere.
auto environment_kernel() -> const std::vector<int>& {
    static const auto offsets = [] {
        std::vector<int> out;
        constexpr int    r = k_environment_kernel_reach;
        for (int z = -r; z <= r; ++z)
            for (int y = -r; y <= r; ++y)
                for (int x = -r; x <= r; ++x)
                    if (x * x + y * y + z * z <= r * r)
                        out.push_back((z * k_environment_samples + y) * k_environment_samples + x);
        return out;
    }();
    return offsets;
}

struct environment_chunk {
    chunk_content      content{chunk_content::empty};
    std::vector<float> blurred; // Surface chunks only, indexed [z][y][x].
};

deterministic_generation_cache<seeded_chunk_key, environment_chunk, seeded_chunk_key::hasher> g_environment_cache;

[[nodiscard]] auto generate_environment_chunk(uint64_t seed, chunk_id id) -> environment_chunk {
    perf_zone_cpu                                                              zone("terrain:environment", std::source_location::current(), {.lod = id.lod, .chunk_x = id.x, .chunk_y = id.y, .chunk_z = id.z});
    std::vector<std::pair<chunk_id, std::shared_ptr<const web_gather_result>>> webs;
    const auto                                                                 signed_distance = [&](glm::dvec3 position, int detail_lod) {
        const auto root  = locate(position, 15).id;
        auto       found = std::ranges::find(webs, root, &decltype(webs)::value_type::first);
        if (found == webs.end())
            found = webs.insert(webs.end(), {root, gather_web_for_root(seed, root)});
        return sample_cascade_sdf(seed, position, detail_lod, *found->second, {});
    };
    constexpr int n = k_environment_nodes, s = k_environment_samples, r = k_environment_kernel_reach, b = k_environment_block;
    const auto    nodes_origin   = chunk_origin_in_meters(id) - k_environment_node_spacing;
    const auto    samples_origin = nodes_origin - k_environment_kernel_radius;

    // The web distance is 1-Lipschitz and noise moves the surface at most k_environment_noise_reach,
    // so a block far enough from the web is uniformly rock or open.
    std::vector<float> occupancy(static_cast<size_t>(s) * s * s);
    const double       uniform_beyond = k_environment_noise_reach + b * k_environment_sample_spacing;
    for (int bz = 0; bz < s; bz += b)
        for (int by = 0; by < s; by += b)
            for (int bx = 0; bx < s; bx += b) {
                const auto   center = samples_origin + (glm::dvec3{bx, by, bz} + (b - 1) * 0.5) * k_environment_sample_spacing;
                const double web    = signed_distance(center, 15);
                for (int z = bz; z < std::min(s, bz + b); ++z)
                    for (int y = by; y < std::min(s, by + b); ++y)
                        for (int x = bx; x < std::min(s, bx + b); ++x) {
                            auto& value = occupancy[(static_cast<size_t>(z) * s + y) * s + x];
                            if (std::abs(web) > uniform_beyond)
                                value = web > 0 ? 0.0f : 1.0f;
                            else
                                value = static_cast<float>(std::clamp(0.5 - signed_distance(samples_origin + glm::dvec3{x, y, z} * k_environment_sample_spacing, k_environment_lod) / (2 * k_environment_soft_edge), 0.0, 1.0));
                        }
            }

    const auto&       kernel = environment_kernel();
    environment_chunk out{.content = chunk_content::surface, .blurred = std::vector<float>(static_cast<size_t>(n) * n * n)};
    float             lowest = 1, highest = 0;
    size_t            index = 0;
    for (int z = 0; z < n; ++z)
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x) {
                const double web   = signed_distance(nodes_origin + glm::dvec3{x, y, z} * k_environment_node_spacing, 15);
                float        value = web > 0 ? 0.0f : 1.0f;
                if (std::abs(web) <= k_environment_kernel_radius + k_environment_noise_reach) {
                    const int center = ((2 * z + r) * s + 2 * y + r) * s + 2 * x + r;
                    double    sum{};
                    for (const int offset : kernel)
                        sum += occupancy[static_cast<size_t>(center + offset)];
                    value = static_cast<float>(sum / static_cast<double>(kernel.size()));
                }
                out.blurred[index++] = value;
                lowest               = std::min(lowest, value);
                highest              = std::max(highest, value);
            }
    if (highest == 0 || lowest == 1) {
        out.content = highest == 0 ? chunk_content::empty : chunk_content::solid;
        out.blurred.clear();
    }
    return out;
}

[[nodiscard]] auto smoothstep(double edge0, double edge1, double x) -> double {
    const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

}

auto environment_altitude(double blurred_density) -> double {
    // A plane at depth h inside a sphere of radius w leaves b = (2 - 3u + u³) / 4 below it, u = h / w.
    const double b = std::clamp(blurred_density, 0.0, 1.0);
    return k_environment_kernel_radius * 2 * std::cos(std::acos(2 * b - 1) / 3 - 2 * std::numbers::pi / 3);
}

auto environment_at(uint64_t seed, glm::dvec3 position) -> environment_reading {
    // Uniform cubic B-spline over the nodes: smooth, and its gradient is exact.
    const auto        scaled                 = position / k_environment_node_spacing;
    const auto        base                   = glm::floor(scaled);
    const auto        t                      = scaled - base;
    const auto        node                   = glm::i64vec3{base};
    const auto        first                  = node & glm::i64vec3{-static_cast<int64_t>(k_chunk_size_in_cells)};
    const auto        local                  = node - first;
    // A node is one cell of the environment LOD; chunk coordinates count LOD0 chunks.
    constexpr int64_t k_lod0_chunks_per_node = (int64_t{1} << k_environment_lod) / static_cast<int64_t>(k_chunk_size_in_cells);
    const chunk_id    id{.lod = k_environment_lod, .z = first.z * k_lod0_chunks_per_node, .y = first.y * k_lod0_chunks_per_node, .x = first.x * k_lod0_chunks_per_node};
    const auto        value = g_environment_cache.get_or_generate({seed, id}, [=] { return generate_environment_chunk(seed, id); });

    const auto spline = [](double x) {
        return std::pair{
            std::array{(1 - x) * (1 - x) * (1 - x) / 6, (3 * x * x * x - 6 * x * x + 4) / 6, (-3 * x * x * x + 3 * x * x + 3 * x + 1) / 6, x * x * x / 6},
            std::array{-(1 - x) * (1 - x) / 2,          (3 * x * x - 4 * x) / 2,             (-3 * x * x + 2 * x + 1) / 2,                 x * x / 2    }
        };
    };
    double     b = value->content == chunk_content::solid ? 1.0 : 0.0;
    glm::dvec3 gradient{};
    if (value->content == chunk_content::surface) {
        const auto [wx, dx] = spline(t.x);
        const auto [wy, dy] = spline(t.y);
        const auto [wz, dz] = spline(t.z);
        for (int k = 0; k < 4; ++k)
            for (int j = 0; j < 4; ++j)
                for (int i = 0; i < 4; ++i) {
                    const auto   at  = ((local.z + k) * static_cast<int64_t>(k_environment_nodes) + local.y + j) * static_cast<int64_t>(k_environment_nodes) + local.x + i;
                    const double v   = value->blurred[static_cast<size_t>(at)];
                    b               += v * wx[i] * wy[j] * wz[k];
                    gradient        += v * glm::dvec3{dx[i] * wy[j] * wz[k], wx[i] * dy[j] * wz[k], wx[i] * wy[j] * dz[k]};
                }
        gradient /= k_environment_node_spacing;
    }

    environment_reading out{.blurred_density = std::clamp(b, 0.0, 1.0)};
    const double        w = k_environment_kernel_radius;
    out.altitude          = environment_altitude(out.blurred_density);
    const double u        = out.altitude / w;
    const double rim      = 1 - u * u;
    // The potential is a function of b alone, so the field stays conservative. Its slope per
    // metre of altitude is the plateaued gravity; db/dh = -3(1 - u²) / 4w converts to b.
    if (rim > 1e-6) {
        const double magnitude = k_environment_surface_gravity * (1 - smoothstep(k_environment_gravity_plateau, 1, std::abs(u)));
        out.gravity            = gradient * (magnitude * 4 * w / (3 * rim));
    }
    const double air_altitude = std::max(out.altitude, -w / 4);
    out.pressure              = k_environment_surface_pressure * std::exp(-air_altitude / k_environment_scale_height) * (1 - smoothstep(0.6, 1, u));
    out.temperature           = out.altitude >= 0 ? k_environment_surface_temperature + (k_environment_edge_temperature - k_environment_surface_temperature) * u
                                                  : k_environment_surface_temperature - 0.025 * out.altitude;
    out.air_density           = out.pressure * k_environment_air_molar_mass / (8.314462618 * out.temperature);
    return out;
}

auto world::terraform_sphere(glm::dvec3          center,
                             double              radius,
                             terraform_operation operation,
                             uint8_t             material) -> terrain_edit_id {
    if (m_replica)
        throw std::logic_error("only the server executes terrain edits");
    if (!(radius > 0.0) || !std::isfinite(radius))
        throw std::invalid_argument("terraform sphere radius must be finite and positive");

    std::scoped_lock lock(m_lock);
    register_edit_locked({.id = m_next_edit_id++, .operation = operation, .center = center, .radius = radius, .material = material});
    m_edit_revision.fetch_add(1, std::memory_order_release);
    const terrain_edit_id id = m_next_edit_id - 1;
    return id;
}

auto world::extract_sphere(glm::dvec3 center, double radius, uint32_t samples_per_axis, thread_pool* p_workers)
    -> terrain_extraction_result {
    if (m_replica)
        throw std::logic_error("only the server calculates extraction");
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

    const double          spacing     = radius * 2.0 / static_cast<double>(samples_per_axis);
    const double          cell_volume = spacing * spacing * spacing;
    const glm::dvec3      min_corner  = center - glm::dvec3(radius);
    // Counts are order-independent, so the result is the same however slices are shared out. The
    // caller takes slices too and cancels jobs no worker has started, so busy workers never delay it.
    std::atomic<uint32_t> next_slice{0};
    std::atomic<uint64_t> solid_samples{0};
    std::atomic<uint32_t> inside_samples{0};
    const auto            count_slices = [&] {
        for (uint32_t z; (z = next_slice.fetch_add(1, std::memory_order_relaxed)) < samples_per_axis;) {
            uint64_t solid  = 0;
            uint32_t inside = 0;
            for (uint32_t y = 0; y < samples_per_axis; ++y) {
                for (uint32_t x = 0; x < samples_per_axis; ++x) {
                    const glm::dvec3 position = min_corner +
                                                glm::dvec3{(static_cast<double>(x) + 0.5) * spacing,
                                                           (static_cast<double>(y) + 0.5) * spacing,
                                                           (static_cast<double>(z) + 0.5) * spacing};
                    const glm::dvec3 offset   = position - center;
                    if (glm::dot(offset, offset) > radius * radius)
                        continue;
                    ++inside;
                    solid += sample_authority(position, 0, edits) <= 0.0 ? 1u : 0u;
                }
            }
            solid_samples.fetch_add(solid, std::memory_order_relaxed);
            inside_samples.fetch_add(inside, std::memory_order_relaxed);
        }
    };
    task_group jobs;
    if (p_workers)
        for (size_t i = 0; i < std::min<size_t>(p_workers->worker_count(), samples_per_axis - 1); ++i)
            jobs.submit(*p_workers, count_slices, p_workers->max_priority(), "terrain:extract_samples");
    count_slices();
    jobs.cancel_and_wait();
    jobs.rethrow_if_failed();

    const terrain_edit_id edit_id = terraform_sphere(center, radius, terraform_operation::remove_solid);
    return {.edit_id                     = edit_id,
            .estimated_removed_volume_m3 = static_cast<double>(solid_samples.load()) * cell_volume,
            .sample_spacing_meters       = spacing,
            .samples_inside_brush        = inside_samples.load()};
}

auto sample_open_space(world& target_world, glm::dvec3 world_position, double radius) -> open_space_result {
    return target_world.sample_signed_distance(world_position, 0) > radius
               ? open_space_result::open
               : open_space_result::closed;
}

auto interest_roots(glm::dvec3 position) -> std::vector<chunk_id> {
    constexpr int         margin         = k_poi_lod_split_chunks + 1;
    const double          reference_span = chunk_span_in_meters(15);
    const int64_t         x              = static_cast<int64_t>(std::floor(position.x / reference_span));
    const int64_t         y              = static_cast<int64_t>(std::floor(position.y / reference_span));
    const int64_t         z              = static_cast<int64_t>(std::floor(position.z / reference_span));
    std::vector<chunk_id> roots;
    constexpr int         side = 2 * margin + 1;
    roots.reserve(side * side * side);
    for (int dz = -margin; dz <= margin; ++dz)
        for (int dy = -margin; dy <= margin; ++dy)
            for (int dx = -margin; dx <= margin; ++dx)
                roots.push_back({.lod = 15, .z = (z + dz) * (int64_t{1} << 15), .y = (y + dy) * (int64_t{1} << 15), .x = (x + dx) * (int64_t{1} << 15)});
    return roots;
}

auto world_partition::update(world& target_world, thread_pool& workers) -> void {
    m_jobs.rethrow_if_failed();
    if (m_jobs.wz_closed())
        return;
    const uint64_t data_revision       = target_world.data_revision();
    const uint64_t edit_revision       = target_world.edit_revision();
    const uint64_t completion_revision = m_completion_revision.load(std::memory_order_acquire);
    const bool     requests_changed    = m_requests_dirty;
    if (!requests_changed && data_revision == m_seen_data_revision &&
        edit_revision == m_seen_edit_revision && completion_revision == m_seen_completion_revision)
        return;

    for (auto& [interest, view] : m_interests) {
        perf_zone_cpu interest_zone("terrain:interest_update");
        const bool    selection_changed = view.m_selection_dirty;
        if (selection_changed) {
            perf_zone_cpu selection_zone("terrain:lod_selection");
            view.m_roots.clear();
            for (const auto& [poi, position] : view.m_pois)
                for (chunk_id root : interest_roots(position))
                    view.m_roots.push_back(root);
            std::sort(view.m_roots.begin(), view.m_roots.end(), [](chunk_id a, chunk_id b) {
                return std::tie(a.z, a.y, a.x) < std::tie(b.z, b.y, b.x);
            });
            view.m_roots.erase(std::unique(view.m_roots.begin(), view.m_roots.end()), view.m_roots.end());

            // Union the POIs within this consumer, not across unrelated clients. This produces
            // one non-overlapping octree per consumer while generation can share every chunk id.
            view.m_desired.clear();
            std::function<void(chunk_id)> select_for_pois = [&](chunk_id node) {
                double distance = std::numeric_limits<double>::max();
                for (const auto& [poi, position] : view.m_pois)
                    distance = std::min(distance, cubic_distance_point_to_chunk_aabb(position, node));
                if (node.lod > 0 && distance <= lod_split_distance_in_meters(node.lod)) {
                    for (chunk_id child : node.get_childs())
                        select_for_pois(child);
                    return;
                }
                view.m_desired.emplace(node, distance);
            };
            for (chunk_id root : view.m_roots)
                select_for_pois(root);
            view.m_requested       = make_ancestor_closure(view.m_desired);
            view.m_selection_dirty = false;
            ++view.m_selection_revision;
        }

        // A data-ready fallback may be stale after an edit until its replacement publishes.
        // Keeping that snapshot available avoids holes; GPU readiness is exclusively client-owned.
        if (selection_changed || data_revision != m_seen_data_revision) {
            perf_zone_cpu ready_zone("terrain:data_ready_cover");
            view.m_data_ready = select_ready_cover(view.m_roots, view.m_desired, view.m_requested, [&](chunk_id id) {
                return target_world.try_get_chunk(id).has_value();
            });
            ++view.m_revision;
        }
    }

    if (requests_changed) {
        perf_zone_cpu request_zone("terrain:request_union");
        ++m_request_revision;
        m_requested.clear();
        for (const auto& [interest, view] : m_interests) {
            for (const auto& [id, distance] : view.m_requested) {
                const auto [entry, inserted] = m_requested.try_emplace(id, distance);
                if (!inserted)
                    entry->second = std::min(entry->second, distance);
            }
        }

        m_ordered_requests.assign(m_requested.begin(), m_requested.end());
        std::sort(m_ordered_requests.begin(), m_ordered_requests.end(), [](const auto& a, const auto& b) {
            if (a.second != b.second)
                return a.second < b.second;
            return a.first.lod > b.first.lod;
        });

        m_ordered_roots.clear();
        chunk_id_set roots;
        for (const auto& [id, distance] : m_ordered_requests)
            if (roots.insert(id.get_root()).second)
                m_ordered_roots.push_back(id.get_root());

        std::scoped_lock lock(m_generation_lock);
        m_requested_for_generation.clear();
        m_requested_for_generation.reserve(m_requested.size());
        for (const auto& [id, distance] : m_requested)
            m_requested_for_generation.insert(id);
        m_requested_roots_for_generation = std::move(roots);
        for (auto it = m_generation_in_flight.begin(); it != m_generation_in_flight.end();) {
            if (m_requested_for_generation.contains(it->first) || it->second.phase == generation_job_phase::running)
                ++it;
            else
                it = m_generation_in_flight.erase(it);
        }
        for (auto it = m_root_generation_in_flight.begin(); it != m_root_generation_in_flight.end();) {
            if (m_requested_roots_for_generation.contains(it->first) || it->second.phase == generation_job_phase::running)
                ++it;
            else
                it = m_root_generation_in_flight.erase(it);
        }
    }

    if (requests_changed || edit_revision != m_seen_edit_revision)
        m_generation_candidates = m_ordered_requests;
    // Completed chunks leave the candidate list. In the settled case update() returns above
    // without traversing the thousands of already-generated chunks or acquiring their locks.
    std::erase_if(m_generation_candidates, [&](const auto& entry) {
        return target_world.chunk_is_current(entry.first);
    });

    std::unordered_map<chunk_id, bool, chunk_id::hasher> root_ready;
    root_ready.reserve(m_ordered_roots.size());
    for (chunk_id root : m_ordered_roots)
        root_ready.emplace(root, target_world.generation_root_is_ready(root));

    // Keep enough independent chunk work queued to absorb short/cheap classifications without
    // waiting for the next 60 Hz gameplay tick. The queue stays bounded relative to actual worker
    // capacity instead of admitting a fixed number that under-fills wider machines.
    const size_t max_in_flight = std::max<size_t>(64, workers.worker_count() * 2);
    for (const auto& [id, distance] : m_generation_candidates) {
        if (!target_world.can_generate_locally(id))
            continue;
        if (!root_ready.at(id.get_root()))
            continue;
        uint64_t generation_ticket = 0;
        {
            std::scoped_lock lock(m_generation_lock);
            if (m_generation_in_flight.size() >= max_in_flight)
                break;
            if (m_generation_in_flight.contains(id))
                continue;
            generation_ticket          = m_next_generation_ticket++;
            m_generation_in_flight[id] = {.ticket = generation_ticket};
        }

        m_jobs.submit(workers, [this, &target_world, id, generation_ticket] {
            {
                std::scoped_lock lock(m_generation_lock);
                const auto       in_flight = m_generation_in_flight.find(id);
                if (in_flight == m_generation_in_flight.end() ||
                    in_flight->second.ticket != generation_ticket ||
                    !m_requested_for_generation.contains(id))
                    return;
                in_flight->second.phase = generation_job_phase::running;
            }
            try { static_cast<void>(target_world.get_or_create_chunk(id)); }
            catch (const authoritative_chunk_pending&) { /* A notice arrived during base generation. */ }
            std::scoped_lock lock(m_generation_lock);
            if (const auto it = m_generation_in_flight.find(id);
                it != m_generation_in_flight.end() && it->second.ticket == generation_ticket)
                m_generation_in_flight.erase(it);
            m_completion_revision.fetch_add(1, std::memory_order_release); }, 13,
                      "terrain:chunk_task"); // FIFO admission order already preserves nearby parent-before-child progress
    }

    // Root topology jobs use their own capacity and the same FIFO priority as chunk generation.
    // Existing prerequisites therefore run before newly admitted chunks without starving chunk
    // work behind every distant root. Most importantly, no chunk job is submitted until its root
    // is ready, so workers never sleep in deterministic_generation_cache waiting for one another.
    const size_t max_roots_in_flight = max_in_flight;
    for (chunk_id root : m_ordered_roots) {
        if (root_ready.at(root))
            continue;
        uint64_t generation_ticket = 0;
        {
            std::scoped_lock lock(m_generation_lock);
            if (m_root_generation_in_flight.size() >= max_roots_in_flight)
                break;
            if (m_root_generation_in_flight.contains(root))
                continue;
            generation_ticket                 = m_next_generation_ticket++;
            m_root_generation_in_flight[root] = {.ticket = generation_ticket};
        }

        m_jobs.submit(workers, [this, &target_world, root, generation_ticket] {
            {
                std::scoped_lock lock(m_generation_lock);
                const auto       in_flight = m_root_generation_in_flight.find(root);
                if (in_flight == m_root_generation_in_flight.end() ||
                    in_flight->second.ticket != generation_ticket ||
                    !m_requested_roots_for_generation.contains(root))
                    return;
                in_flight->second.phase = generation_job_phase::running;
            }
            target_world.prepare_generation_root(root);
            std::scoped_lock lock(m_generation_lock);
            if (const auto it = m_root_generation_in_flight.find(root);
                it != m_root_generation_in_flight.end() && it->second.ticket == generation_ticket)
                m_root_generation_in_flight.erase(it);
            m_completion_revision.fetch_add(1, std::memory_order_release); }, 13, "terrain:root_task");
    }
    m_requests_dirty           = false;
    m_seen_data_revision       = data_revision;
    m_seen_edit_revision       = edit_revision;
    m_seen_completion_revision = completion_revision;
}

auto valid_chunk_id(chunk_id id) noexcept -> bool {
    if (id.lod < 0 || id.lod > 15)
        return false;
    const int64_t span  = int64_t{1} << id.lod;
    // Keep generation inside the topology grid's supported coordinate range, with headroom.
    const auto    limit = static_cast<int64_t>((static_cast<double>(INT32_MAX) - 32) * k_junction_grid_cell_size / k_lod0_chunk_size_in_meters);
    for (const auto v : {id.x, id.y, id.z})
        if (v < -limit || v > limit - span || v % span != 0)
            return false;
    return true;
}
auto valid_region(const authoritative_region& r) noexcept -> bool {
    if (!r.revision)
        return false;
    const double limit = (static_cast<double>(INT32_MAX) - 32) * k_junction_grid_cell_size;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(r.minimum[i]) || !std::isfinite(r.maximum[i]) || r.minimum[i] > r.maximum[i] || std::abs(r.minimum[i]) > limit || std::abs(r.maximum[i]) > limit || r.maximum[i] - r.minimum[i] > 2 * chunk_span_in_meters(15))
            return false;
    return true;
}
auto serial_valid(const terrain_edit& edit) noexcept -> bool {
    const double limit = (static_cast<double>(INT32_MAX) - 32) * k_junction_grid_cell_size;
    if (!std::isfinite(edit.radius) || edit.radius <= 0 || edit.radius > chunk_span_in_meters(15))
        return false;
    for (int axis = 0; axis < 3; ++axis)
        if (!std::isfinite(edit.center[axis]) || std::abs(edit.center[axis]) + edit.radius > limit)
            return false;
    return true;
}
auto serial_valid(const terrain_extraction_result& e) noexcept -> bool {
    return std::isfinite(e.estimated_removed_volume_m3) && std::isfinite(e.sample_spacing_meters) && e.estimated_removed_volume_m3 >= 0 && e.sample_spacing_meters > 0;
}
auto serial_valid(const baked_chunk& value) noexcept -> bool {
    if (!valid_chunk_id(value.id) || !value.watermark || value.runs.size() % 2)
        return false;
    uint64_t samples = 0, stored = 0;
    for (size_t run = 0; run < value.runs.size(); run += 2) {
        samples += uint64_t{value.runs[run]} + value.runs[run + 1];
        stored  += value.runs[run + 1];
    }
    return samples <= k_lattice_samples && stored == value.values.size();
}
auto serial_valid(const chunk& value) noexcept -> bool {
    return (value.m_content == chunk_content::surface) == static_cast<bool>(value.m_surface) && value.m_version && !(value.m_version >> 63);
}
} // namespace terrain_system
