#include "gameplay/terrain.hpp"
#include "core/thread_pool.hpp"
#include "gameplay/terrain_cover.hpp"
#include "log/log.hpp"
#include "perf/zone_marker.hpp"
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

deterministic_generation_cache<web_gather_key, web_gather_result, web_gather_key::hasher> g_web_gather_cache;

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
    const web_gather_key key{seed, root};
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
        const double weight = terrain_noise_layer_weight(detail_lod, layer.lod);
        if (weight > 0.0)
            sdf += layer.amplitude_meters * weight * terrain_layer_noise(seed, position, layer);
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

auto generate_terrain_chunk(uint64_t                      seed,
                            chunk_id                      id,
                            std::span<const terrain_edit> edits,
                            uint64_t                      source_revision) -> chunk {
    perf_zone_cpu                                  zone("terrain:chunk_generate", std::source_location::current(), {.lod = id.lod, .chunk_x = id.x, .chunk_y = id.y, .chunk_z = id.z, .revision = source_revision});
    const double                                   cell_size = cell_size_in_meters(id.lod);
    const double                                   span      = chunk_span_in_meters(id.lod);
    const glm::dvec3                               origin    = chunk_origin_in_meters(id);
    const std::shared_ptr<const web_gather_result> web       = gather_web_for_root(seed, id.get_root());

    // Value noise's bounded quintic derivative plus the exact SDF and CSG operators gives a
    // conservative global Lipschitz bound below 5.0. This test is therefore safe: it cannot throw
    // away a surface hidden inside the chunk.
    constexpr double field_lipschitz_bound = 5.0;
    const glm::dvec3 center                = origin + glm::dvec3(span * 0.5);
    const double     center_sdf            = sample_cascade_sdf(seed, center, id.lod, *web, edits);
    const double     radius                = std::sqrt(3.0) * span * 0.5;
    if (center_sdf - field_lipschitz_bound * radius > 0.0)
        return {.m_content = chunk_content::empty, .m_source_revision = source_revision};
    if (center_sdf + field_lipschitz_bound * radius < 0.0)
        return {.m_content = chunk_content::solid, .m_source_revision = source_revision};

    const generated_terrain_noise generated_noise = generate_terrain_noise(seed, id);
    auto                          surface         = std::make_shared<chunk_surface_data>();
    {
        perf_zone_cpu lattice_zone("terrain:sdf_lattice");
        for (size_t z = 0; z < k_chunk_size_in_vertices; ++z) {
            for (size_t y = 0; y < k_chunk_size_in_vertices; ++y) {
                for (size_t x = 0; x < k_chunk_size_in_vertices; ++x) {
                    const glm::dvec3 position              = origin + glm::dvec3(static_cast<double>(x) * cell_size,
                                                                                 static_cast<double>(y) * cell_size,
                                                                                 static_cast<double>(z) * cell_size);
                    double           sdf                   = accelerated_distance_to_web(position, *web);
                    sdf                                    = apply_generated_terrain_noise(sdf, generated_noise, z, y, x);
                    sdf                                    = apply_terrain_edits(sdf, position, edits);
                    surface->signed_distance.data[z][y][x] = encode_sdf(sdf, cell_size);
                }
            }
        }
    }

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
    perf_zone_cpu zone("terrain:chunk_request", std::source_location::current(), {.lod = id.lod, .chunk_x = id.x, .chunk_y = id.y, .chunk_z = id.z});
    for (;;) {
        generation_input input;
        {
            std::scoped_lock lock(m_lock);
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
                return generate_terrain_chunk(m_seed, id, input.edits, input.revision);
            });

        std::optional<chunk> result;
        {
            std::scoped_lock       lock(m_lock);
            const generation_input current = capture_generation_input_locked(id);
            if (current.revision == revision) {
                if (const auto found = m_chunks.find(id);
                    found != m_chunks.end() && found->second.m_source_revision == revision) {
                    result = found->second;
                } else {
                    chunk published     = *built;
                    published.m_version = m_next_chunk_version++;
                    m_chunks.insert_or_assign(id, published);
                    m_data_revision.fetch_add(1, std::memory_order_release);
                    result = std::move(published);
                }
            }
        }
        m_chunk_builds.erase(build_key);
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
                              *gather_web_for_root(m_seed, root),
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
    m_edit_revision.fetch_add(1, std::memory_order_release);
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
                                                          *gather_web_for_root(m_seed, root),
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
    m_edit_revision.fetch_add(1, std::memory_order_release);
    return true;
}

auto sample_open_space(world& target_world, glm::dvec3 world_position, double radius) -> open_space_result {
    return target_world.sample_signed_distance(world_position, 0) > radius
               ? open_space_result::open
               : open_space_result::closed;
}

auto interest_roots(glm::dvec3 position) -> std::vector<chunk_id> {
    constexpr int         margin         = k_poi_lod_split_chunks + 1;
    constexpr int         ratio          = static_cast<int>(k_lod_reference_chunk_cells) / static_cast<int>(k_chunk_size_in_cells);
    const double          reference_span = k_lod_reference_chunk_cells * cell_size_in_meters(15);
    const int64_t         x              = static_cast<int64_t>(std::floor(position.x / reference_span));
    const int64_t         y              = static_cast<int64_t>(std::floor(position.y / reference_span));
    const int64_t         z              = static_cast<int64_t>(std::floor(position.z / reference_span));
    std::vector<chunk_id> roots;
    constexpr int         side = (2 * margin + 1) * ratio;
    roots.reserve(side * side * side);
    for (int dz = -margin * ratio; dz < (margin + 1) * ratio; ++dz)
        for (int dy = -margin * ratio; dy < (margin + 1) * ratio; ++dy)
            for (int dx = -margin * ratio; dx < (margin + 1) * ratio; ++dx)
                roots.push_back({.lod = 15, .z = (z * ratio + dz) * (int64_t{1} << 15), .y = (y * ratio + dy) * (int64_t{1} << 15), .x = (x * ratio + dx) * (int64_t{1} << 15)});
    return roots;
}

auto world_partition::update(world& target_world, thread_pool& workers) -> void {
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

        workers.submit([this, &target_world, id, generation_ticket] {
            {
                std::scoped_lock lock(m_generation_lock);
                const auto       in_flight = m_generation_in_flight.find(id);
                if (in_flight == m_generation_in_flight.end() ||
                    in_flight->second.ticket != generation_ticket ||
                    !m_requested_for_generation.contains(id))
                    return;
                in_flight->second.phase = generation_job_phase::running;
            }
            static_cast<void>(target_world.get_or_create_chunk(id));
            std::scoped_lock lock(m_generation_lock);
            if (const auto it = m_generation_in_flight.find(id);
                it != m_generation_in_flight.end() && it->second.ticket == generation_ticket)
                m_generation_in_flight.erase(it);
            m_completion_revision.fetch_add(1, std::memory_order_release);
        },
                       13,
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

        workers.submit([this, &target_world, root, generation_ticket] {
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
            m_completion_revision.fetch_add(1, std::memory_order_release);
        },
                       13,
                       "terrain:root_task");
    }
    m_requests_dirty           = false;
    m_seen_data_revision       = data_revision;
    m_seen_edit_revision       = edit_revision;
    m_seen_completion_revision = completion_revision;
}

auto run_debug_self_check(uint64_t seed) -> void {
    for (const glm::dvec3 position : {
             glm::dvec3{0},
             glm::dvec3{-1},
             glm::dvec3{-262144, 262144, -524288}
    }) {
        const auto       roots            = interest_roots(position);
        const double     reference_span   = k_lod_reference_chunk_cells * cell_size_in_meters(15);
        const glm::dvec3 reference_origin = glm::floor(position / reference_span) * reference_span;
        constexpr int    margin           = k_poi_lod_split_chunks + 1;
        const auto       expected_min     = reference_origin - glm::dvec3{margin * reference_span};
        const auto       expected_max     = reference_origin + glm::dvec3{(margin + 1) * reference_span};
        const auto       actual_min       = chunk_origin_in_meters(roots.front());
        const auto       actual_max       = chunk_origin_in_meters(roots.back()) + glm::dvec3{chunk_span_in_meters(15)};
        if (actual_min != expected_min || actual_max != expected_max || lod_split_distance_in_meters(0) != 8.0)
            throw std::runtime_error("chunk-size experiment changed physical interest coverage");
    }

    log_info("terrain self-check: starting (seed={})", seed);
    world sample_world(seed);

    {
        deterministic_generation_cache<uint64_t, uint64_t> cache;
        const bool                                         missing_not_ready = !cache.try_get(7);
        std::atomic<uint32_t>                              generation_calls{0};
        std::atomic<uint32_t>                              waiters_started{0};
        std::atomic<bool>                                  producer_ready{false};
        std::atomic<bool>                                  release_producer{false};
        std::array<uint64_t, 8>                            results{};
        std::vector<std::jthread>                          callers;
        callers.emplace_back([&] {
            results[0] = *cache.get_or_generate(7, [&] {
                ++generation_calls;
                producer_ready = true;
                while (!release_producer.load())
                    std::this_thread::yield();
                return uint64_t{42};
            });
        });
        while (!producer_ready.load())
            std::this_thread::yield();
        const bool in_progress_not_ready = !cache.try_get(7);
        for (size_t i = 1; i < results.size(); ++i) {
            callers.emplace_back([&, i] {
                ++waiters_started;
                results[i] = *cache.get_or_generate(7, [&] {
                    ++generation_calls;
                    return uint64_t{99};
                });
            });
        }
        while (waiters_started.load() != results.size() - 1)
            std::this_thread::yield();
        release_producer = true;
        callers.clear(); // jthread destruction joins before inspecting results
        const auto ready             = cache.try_get(7);
        const bool shared_one_result = missing_not_ready && in_progress_not_ready && ready && *ready == 42 &&
                                       generation_calls.load() == 1 &&
                                       std::ranges::all_of(results, [](uint64_t value) { return value == 42; });
        log_info("terrain self-check: deterministic non-blocking readiness and single-flight result={} (expect true)",
                 shared_one_result);
    }

    {
        const std::array<chunk_id, 4> ids{
            {{0, -1, 2, -3}, {9, -512, 1024, -1536}, {13, -8192, 16384, -24576}, {14, -16384, 32768, -49152}}
        };
        bool   exact     = true;
        double max_error = 0.0;
        for (chunk_id id : ids) {
            const generated_terrain_noise generated = generate_terrain_noise(seed, id);
            const glm::dvec3              origin    = chunk_origin_in_meters(id);
            const double                  cell      = cell_size_in_meters(id.lod);
            for (size_t z = 0; z < k_chunk_size_in_vertices; ++z) {
                for (size_t y = 0; y < k_chunk_size_in_vertices; ++y) {
                    for (size_t x = 0; x < k_chunk_size_in_vertices; ++x) {
                        const glm::dvec3 position = origin + glm::dvec3(static_cast<double>(x) * cell,
                                                                        static_cast<double>(y) * cell,
                                                                        static_cast<double>(z) * cell);
                        double           expected = 0.0;
                        for (const terrain_noise_layer& layer : k_terrain_noise_layers) {
                            const double amplitude  = layer.amplitude_meters *
                                                      terrain_noise_layer_weight(id.lod, layer.lod);
                            expected               += amplitude * terrain_layer_noise(seed, position, layer);
                        }
                        const double actual  = apply_generated_terrain_noise(0.0, generated, z, y, x);
                        exact               &= actual == expected;
                        max_error            = std::max(max_error, std::abs(actual - expected));
                    }
                }
            }
        }
        log_info("terrain self-check: cached checkpoint/intermediate noise matches complete scalar lattices exactly={}, max error={:.9f} (expect true, 0)",
                 exact,
                 max_error);
    }

    {
        const chunk_id                                 root{15, 0, 0, 0};
        const std::shared_ptr<const web_gather_result> web           = gather_web_for_root(seed, root);
        double                                         max_bvh_error = 0.0;
        for (int sample = 0; sample < 256; ++sample) {
            const uint64_t   bits = hash_mix(seed + static_cast<uint64_t>(sample));
            const glm::dvec3 unit{static_cast<double>((bits >> 0) & 0xffff) / 65535.0,
                                  static_cast<double>((bits >> 16) & 0xffff) / 65535.0,
                                  static_cast<double>((bits >> 32) & 0xffff) / 65535.0};
            const glm::dvec3 point       = chunk_origin_in_meters(root) + unit * chunk_span_in_meters(root.lod);
            const double     brute       = distance_to_web(point, web->junctions, web->links);
            const double     accelerated = accelerated_distance_to_web(point, *web);
            max_bvh_error                = std::max(max_bvh_error, std::abs(brute - accelerated));
        }
        log_info("terrain self-check: topology BVH max error across 256 probes = {:.6f}m (expect 0)",
                 max_bvh_error);

        const chunk_id                                 left_root{15, 0, 0, -(int64_t{1} << 15)};
        const std::shared_ptr<const web_gather_result> left_web              = gather_web_for_root(seed, left_root);
        double                                         max_root_border_error = 0.0;
        for (int z = 0; z <= static_cast<int>(k_chunk_size_in_cells); ++z) {
            for (int y = 0; y <= static_cast<int>(k_chunk_size_in_cells); ++y) {
                const glm::dvec3 point{0.0,
                                       static_cast<double>(y) * cell_size_in_meters(15),
                                       static_cast<double>(z) * cell_size_in_meters(15)};
                const double     from_left  = accelerated_distance_to_web(point, *left_web);
                const double     from_right = accelerated_distance_to_web(point, *web);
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
                 "LOD9={:.1f}m; direct LOD12 content={} (checkpoint amplitudes {:.0f}m then {:.0f}m)",
                 lod15_sdf,
                 lod12_sdf,
                 lod9_sdf,
                 static_cast<int>(surface_chunk.m_content),
                 k_terrain_noise_layers[0].amplitude_meters,
                 k_terrain_noise_layers[1].amplitude_meters);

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
        world_partition   partition;
        thread_pool       workers{4, 0, 15};
        const interest_id interest = partition.register_interest();
        partition.set_poi(interest, 1, glm::dvec3{0.0});
        const auto&            view            = *partition.find_interest(interest);
        const auto             attention_start = std::chrono::steady_clock::now();
        const auto             deadline        = attention_start + std::chrono::seconds(30);
        std::optional<int64_t> first_lod0_ms;
        do {
            partition.update(sample_world, workers);
            if (!first_lod0_ms && std::ranges::any_of(view.data_ready_chunks(), [](const auto& entry) {
                    return entry.first.lod == 0;
                })) {
                first_lod0_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - attention_start)
                                    .count();
            }
            if (!view.desired_chunks().empty() &&
                view.data_ready_chunks().size() == view.desired_chunks().size() &&
                std::ranges::all_of(partition.requested_chunks(), [&](const auto& entry) {
                    return sample_world.chunk_is_current(entry.first);
                }))
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (std::chrono::steady_clock::now() < deadline);
        log_info("terrain self-check: attention has {} eventual leaves and {} chunks in its "
                 "current non-overlapping ready cover",
                 view.desired_chunks().size(),
                 view.data_ready_chunks().size());
        const size_t desired_lod0 = static_cast<size_t>(std::ranges::count_if(
            view.desired_chunks(),
            [](const auto& entry) { return entry.first.lod == 0; }));
        const size_t ready_lod0   = static_cast<size_t>(std::ranges::count_if(
            view.data_ready_chunks(),
            [](const auto& entry) { return entry.first.lod == 0; }));
        log_info("terrain self-check: LOD0 leaves desired={}, ready={} (expect equal and >0)",
                 desired_lod0,
                 ready_lod0);
        log_info("terrain self-check: first ready LOD0 cover appeared after {}ms",
                 first_lod0_ms.value_or(-1));
        if (ready_lod0 == 0 || ready_lod0 != desired_lod0 ||
            !std::ranges::all_of(partition.requested_chunks(), [&](const auto& entry) {
                return sample_world.chunk_is_current(entry.first);
            }))
            throw std::runtime_error("stationary terrain generation did not finish before the deadline");
        size_t surface_chunks = 0;
        for (const auto& [id, distance] : partition.requested_chunks()) {
            const auto value  = sample_world.try_get_chunk(id);
            surface_chunks   += value && value->m_surface != nullptr;
        }
        fmt::print("Terrain {} cells: {} requested, {} leaves, {} surface payloads, {} payload bytes, first LOD0 {} ms\n",
                   k_chunk_size_in_cells,
                   partition.requested_chunks().size(),
                   view.desired_chunks().size(),
                   surface_chunks,
                   surface_chunks * sizeof(chunk_surface_data),
                   first_lod0_ms.value_or(-1));
        partition.update(sample_world, workers);
        const uint64_t settled_selection = view.selection_revision();
        const auto     settled_start     = std::chrono::steady_clock::now();
        constexpr int  settled_updates   = 10000;
        for (int iteration = 0; iteration < settled_updates; ++iteration) {
            partition.set_poi(interest, 1, glm::dvec3{0.0});
            partition.update(sample_world, workers);
        }
        if (view.selection_revision() != settled_selection)
            throw std::runtime_error("stationary terrain interest rebuilt its selection");
        const auto settled_us = std::chrono::duration<double, std::micro>(
                                    std::chrono::steady_clock::now() - settled_start)
                                    .count();
        log_info("terrain self-check: settled attention update averages {:.4f}ms",
                 static_cast<double>(settled_us) / 1000.0 / settled_updates);

        partition.set_poi(interest, 2, glm::dvec3{4.0, 0.0, 0.0});
        partition.update(sample_world, workers);
        std::vector<chunk_id> combined_leaves;
        combined_leaves.reserve(view.desired_chunks().size());
        for (const auto& [id, distance] : view.desired_chunks())
            combined_leaves.push_back(id);
        // Octree-aligned overlap and neighbor checks stay linear in leaf count. An all-pairs
        // check would make a matched-coverage 16-cell experiment quadratic in its larger cover.
        const auto inspect_cover = [](std::span<const chunk_id> cover) {
            const chunk_id_set ids(cover.begin(), cover.end());
            size_t             overlaps   = 0;
            int                difference = 0;
            for (const auto id : cover) {
                auto ancestor = id;
                while (ancestor.lod < 15) {
                    ancestor  = ancestor.get_parent();
                    overlaps += ids.contains(ancestor);
                }
                const int64_t span = int64_t{1} << id.lod;
                for (int z = -1; z <= 1; ++z)
                    for (int y = -1; y <= 1; ++y)
                        for (int x = -1; x <= 1; ++x) {
                            if (!(x || y || z))
                                continue;
                            const auto offset = [&](int direction) { return direction < 0 ? int64_t{-1} : direction > 0 ? span
                                                                                                                        : span / 2; };
                            chunk_id   probe{.lod = 0, .z = id.z + offset(z), .y = id.y + offset(y), .x = id.x + offset(x)};
                            while (probe.lod < 15) {
                                probe = probe.get_parent();
                                if (probe.lod > id.lod && ids.contains(probe))
                                    difference = std::max(difference, probe.lod - id.lod);
                            }
                        }
            }
            return std::pair{overlaps, difference};
        };
        const std::array overlap_fixture{
            chunk_id{1, 0, 0, 0},
            chunk_id{0, 0, 0, 0}
        };
        const std::array seam_fixture{
            chunk_id{2, 0, 0, 0},
            chunk_id{0, 0, 0, 4}
        };
        if (inspect_cover(overlap_fixture).first != 1 || inspect_cover(seam_fixture).second != 2)
            throw std::runtime_error("terrain cover validation fixture failed");
        const auto [overlaps, max_touching_lod_difference] = inspect_cover(combined_leaves);
        log_info("terrain self-check: combined two-POI octree has {} overlapping leaf pairs (expect 0)",
                 overlaps);
        log_info("terrain self-check: cubic LOD cover max face/edge/corner difference={} (expect <=1)",
                 max_touching_lod_difference);

        // desired_chunks() is a single top-down recursion and is non-overlapping by construction,
        // so it can never catch a real overlap bug. data_ready_chunks() is select_ready_cover's actual
        // partial-readiness fallback/rollback output -- the cover terrain_render_manager consumes
        // -- so it is the one that actually needs checking here.
        std::vector<chunk_id> combined_render;
        combined_render.reserve(view.data_ready_chunks().size());
        for (const auto& [id, distance] : view.data_ready_chunks())
            combined_render.push_back(id);
        const auto render_overlaps = inspect_cover(combined_render).first;
        log_info("terrain self-check: combined two-POI ready cover has {} overlapping leaf pairs (expect 0)",
                 render_overlaps);
        if (overlaps != 0 || render_overlaps != 0 || max_touching_lod_difference > 1)
            throw std::runtime_error("terrain interest cover overlap or LOD balance regression");

        const interest_id other_interest = partition.register_interest();
        partition.set_poi(other_interest, 1, glm::dvec3{0.0});
        partition.update(sample_world, workers);
        const auto& other_view = *partition.find_interest(other_interest);
        if (other_view.data_ready_chunks().empty())
            throw std::runtime_error("new terrain interest could not reuse generated data");
        const uint64_t selection_before_edit       = view.selection_revision();
        const uint64_t other_selection_before_edit = other_view.selection_revision();
        const chunk_id edited_chunk                = locate(glm::dvec3{1.0}, 0).id;
        const auto     old_snapshot                = *sample_world.try_get_chunk(edited_chunk);
        const uint64_t old_data_revision           = sample_world.data_revision();
        const auto     edit                        = sample_world.terraform_sphere(glm::dvec3{1.0}, 0.5, terraform_operation::add_solid);
        const auto     wait_for_current            = [&] {
            const auto timeout = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            do {
                partition.update(sample_world, workers);
                if (std::ranges::all_of(partition.requested_chunks(), [&](const auto& entry) {
                        return sample_world.chunk_is_current(entry.first);
                    })) {
                    partition.update(sample_world, workers);
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now() < timeout);
            throw std::runtime_error("terrain edit failed to wake stationary generation");
        };
        wait_for_current();
        const auto edited_snapshot = *sample_world.try_get_chunk(edited_chunk);
        if (edited_snapshot.m_version == old_snapshot.m_version ||
            sample_world.data_revision() == old_data_revision ||
            view.selection_revision() != selection_before_edit ||
            other_view.selection_revision() != other_selection_before_edit)
            throw std::runtime_error("terrain edit failed to publish fresh data without rebuilding interest selection");
        if (!sample_world.remove_terrain_edit(edit))
            throw std::runtime_error("terrain self-check edit removal failed");
        wait_for_current();
        if (sample_world.try_get_chunk(edited_chunk)->m_version == edited_snapshot.m_version)
            throw std::runtime_error("terrain edit removal failed to regenerate a stationary request");
        log_info("terrain self-check: stationary edits and removal regenerated shared data without rebuilding selections");
        workers.shutdown();
    }

    log_info("terrain self-check: done");
}

} // namespace terrain_system
