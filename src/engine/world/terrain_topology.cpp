#include "engine/world/terrain_topology.hpp"
#include "engine/world/terrain_coord.hpp"
#include "engine/world/terrain_noise.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include <glm/geometric.hpp>

namespace terrain_topology {

namespace {

// Distinct tags so independent fields (occupancy vs. jitter vs. bend vs. pyramid levels) never
// accidentally correlate, matching terrain_generation.cpp's existing XOR-a-constant-into-seed
// convention.
constexpr std::uint64_t k_occupancy_tag = 0x4A554E430ULL;
constexpr std::uint64_t k_jitter_x_tag  = 0x4A495454A0ULL;
constexpr std::uint64_t k_jitter_y_tag  = 0x4A495454B0ULL;
constexpr std::uint64_t k_jitter_z_tag  = 0x4A495454C0ULL;
constexpr std::uint64_t k_bend_tag      = 0x42454E44ULL;
constexpr std::uint64_t k_edge_tag      = 0x45444745ULL;
constexpr std::int64_t  k_hub_tag       = 1;
constexpr std::int64_t  k_cylinder_tag  = 2;

auto wz_lattice_cell_less(glm::i64vec3 a, glm::i64vec3 b) noexcept -> bool {
    if (a.x != b.x)
        return a.x < b.x;
    if (a.y != b.y)
        return a.y < b.y;
    return a.z < b.z;
}

// Canonical (lo, hi) ordering of a pair of lattice cells, so a hash keyed on them agrees regardless
// of which endpoint is passed first — shared by wz_junctions_connected and cylinder_bend_offset.
auto canonical_lattice_pair(glm::i64vec3 cell_a, glm::i64vec3 cell_b) noexcept -> std::pair<glm::i64vec3, glm::i64vec3> {
    return wz_lattice_cell_less(cell_a, cell_b) ? std::pair{cell_a, cell_b} : std::pair{cell_b, cell_a};
}

auto quadratic_bezier_point(glm::dvec3 p0, glm::dvec3 control, glm::dvec3 p1, double t) noexcept -> glm::dvec3 {
    const double one_minus_t = 1.0 - t;
    return one_minus_t * one_minus_t * p0 + 2.0 * one_minus_t * t * control + t * t * p1;
}

auto quadratic_bezier_tangent(glm::dvec3 p0, glm::dvec3 control, glm::dvec3 p1, double t) noexcept -> glm::dvec3 {
    return 2.0 * (1.0 - t) * (control - p0) + 2.0 * t * (p1 - control);
}

} // namespace

auto junction_in_cell(const topology_params& params, glm::i64vec3 lattice_cell) noexcept -> std::optional<glm::dvec3> {
    // Deliberate exception to "uniform at large scale": lattice cell {0,0,0} always has a junction,
    // fixed exactly at world position (0,0,0) rather than jittered — every other cell in the world
    // stays purely probabilistic. With real inter-junction spacing on the order of 100-400km (see
    // junction_lattice_cell_size/junction_occupancy_probability), a spawn point placed anywhere
    // fixed and seed-independent (client_state.cpp's initialize_client_state) would otherwise have
    // no guarantee of anything nearby to see across the overwhelming majority of seeds.
    if (lattice_cell == glm::i64vec3{0, 0, 0})
        return glm::dvec3{0.0};

    const std::uint64_t occupancy_hash =
        terrain_noise::hash_u64(params.seed ^ k_occupancy_tag, lattice_cell.x, lattice_cell.y, lattice_cell.z);
    if (terrain_noise::hash_to_unit_interval(occupancy_hash) >= params.junction_occupancy_probability)
        return std::nullopt;

    // Jitter stays within [0.5 - fraction/2, 0.5 + fraction/2] of the cell — strictly inside, never
    // touching a neighboring cell, which is what makes a fixed-ring neighbor search exact.
    const double half_span = 0.5 * params.junction_jitter_fraction;
    const auto   jitter_of = [&](std::uint64_t tag) noexcept {
        const std::uint64_t h = terrain_noise::hash_u64(params.seed ^ tag, lattice_cell.x, lattice_cell.y, lattice_cell.z);
        return 0.5 + (terrain_noise::hash_to_unit_interval(h) * 2.0 - 1.0) * half_span;
    };

    const double     cell_size = params.junction_lattice_cell_size;
    const glm::dvec3 cell_min{
        static_cast<double>(lattice_cell.x) * cell_size,
        static_cast<double>(lattice_cell.y) * cell_size,
        static_cast<double>(lattice_cell.z) * cell_size,
    };
    return cell_min + glm::dvec3{jitter_of(k_jitter_x_tag), jitter_of(k_jitter_y_tag), jitter_of(k_jitter_z_tag)} * cell_size;
}

auto junctions_in_region(const topology_params& params, glm::dvec3 region_min, glm::dvec3 region_max) noexcept -> junction_neighbor_list {
    junction_neighbor_list result;

    // Expand by the hard link-length cap in every direction, then scan every lattice cell
    // overlapping the expanded box — see this field's own comment for why this exact margin (not
    // some smaller hand-picked ring) is what makes two neighboring root chunks agree on a link.
    const glm::dvec3   margin{params.cylinder_max_edge_length};
    const glm::i64vec3 cell_min = terrain_coord::world_to_cell_index(region_min - margin, params.junction_lattice_cell_size);
    const glm::i64vec3 cell_max = terrain_coord::world_to_cell_index(region_max + margin, params.junction_lattice_cell_size);

    for (std::int64_t z = cell_min.z; z <= cell_max.z; ++z) {
        for (std::int64_t y = cell_min.y; y <= cell_max.y; ++y) {
            for (std::int64_t x = cell_min.x; x <= cell_max.x; ++x) {
                const glm::i64vec3 cell{x, y, z};
                if (const std::optional<glm::dvec3> junction = junction_in_cell(params, cell))
                    result.push_back({.position = *junction, .lattice_cell = cell});
            }
        }
    }
    return result;
}

auto junctions_near(const topology_params& params, glm::dvec3 world_position) noexcept -> junction_neighbor_list {
    return junctions_in_region(params, world_position, world_position);
}

auto wz_junctions_connected(const topology_params& params, glm::i64vec3 cell_a, glm::dvec3 pos_a, glm::i64vec3 cell_b,
                           glm::dvec3 pos_b) noexcept -> bool {
    if (glm::length(pos_b - pos_a) > params.cylinder_max_edge_length)
        return false;

    const auto [lo, hi] = canonical_lattice_pair(cell_a, cell_b);
    const std::uint64_t pair_hash = terrain_noise::hash_u64(terrain_noise::hash_u64(params.seed ^ k_edge_tag, lo.x, lo.y, lo.z), hi.x, hi.y, hi.z);
    return terrain_noise::hash_to_unit_interval(pair_hash) < params.cylinder_edge_probability;
}

auto cylinder_bend_offset(const topology_params& params, glm::i64vec3 cell_a, glm::dvec3 pos_a, glm::i64vec3 cell_b,
                          glm::dvec3 pos_b) noexcept -> glm::dvec3 {
    // Canonical (lo, hi) ordering so the offset — and hence the whole curve — agrees regardless of
    // which endpoint is passed first.
    const bool          wz_a_first = wz_lattice_cell_less(cell_a, cell_b);
    const auto [lo, hi]           = canonical_lattice_pair(cell_a, cell_b);
    const glm::dvec3 lo_pos = wz_a_first ? pos_a : pos_b;
    const glm::dvec3 hi_pos = wz_a_first ? pos_b : pos_a;

    const glm::dvec3 chord  = hi_pos - lo_pos;
    const double       length = glm::length(chord);
    if (length < 1e-9)
        return glm::dvec3{0.0};

    const glm::dvec3    axis_dir  = chord / length;
    const std::uint64_t pair_hash = terrain_noise::hash_u64(terrain_noise::hash_u64(params.seed ^ k_bend_tag, lo.x, lo.y, lo.z), hi.x, hi.y, hi.z);
    const glm::dvec3    random_dir{
        terrain_noise::hash_to_signed_unit(terrain_noise::hash_u64(pair_hash, 1, 0, 0)),
        terrain_noise::hash_to_signed_unit(terrain_noise::hash_u64(pair_hash, 0, 1, 0)),
        terrain_noise::hash_to_signed_unit(terrain_noise::hash_u64(pair_hash, 0, 0, 1)),
    };

    const glm::dvec3 perpendicular        = random_dir - axis_dir * glm::dot(random_dir, axis_dir);
    const double       perpendicular_length = glm::length(perpendicular);
    if (perpendicular_length < 1e-9)
        return glm::dvec3{0.0}; // degenerate (random_dir landed on the axis) — treat as a straight segment

    return (perpendicular / perpendicular_length) * (params.cylinder_bend_fraction * length);
}

auto nearest_point_on_cylinder_axis(glm::dvec3 pos_a, glm::dvec3 pos_b, glm::dvec3 bend_offset, glm::dvec3 world_position) noexcept
    -> glm::dvec3 {
    const glm::dvec3 control = 0.5 * (pos_a + pos_b) + bend_offset;

    const glm::dvec3 chord          = pos_b - pos_a;
    const double       chord_length_sq = glm::dot(chord, chord);
    double              t                = chord_length_sq > 1e-9 ? glm::dot(world_position - pos_a, chord) / chord_length_sq : 0.0;
    t                                    = std::clamp(t, 0.0, 1.0);

    const glm::dvec3 second_derivative = 2.0 * (pos_b - 2.0 * control + pos_a); // constant over t

    for (int iteration = 0; iteration < 2; ++iteration) {
        const glm::dvec3 point         = quadratic_bezier_point(pos_a, control, pos_b, t);
        const glm::dvec3 tangent       = quadratic_bezier_tangent(pos_a, control, pos_b, t);
        const glm::dvec3 to_point      = point - world_position;
        const double       first_derivative  = glm::dot(to_point, tangent);
        const double       curvature_term = glm::dot(tangent, tangent) + glm::dot(to_point, second_derivative);
        if (std::abs(curvature_term) < 1e-9)
            break;
        t = std::clamp(t - first_derivative / curvature_term, 0.0, 1.0);
    }
    return quadratic_bezier_point(pos_a, control, pos_b, t);
}

auto resolve_topology_context(const topology_params& params, glm::dvec3 region_min, glm::dvec3 region_max) noexcept -> topology_context {
    topology_context result;
    result.junctions = junctions_in_region(params, region_min, region_max);

    for (std::size_t i = 0; i < result.junctions.size(); ++i) {
        for (std::size_t j = i + 1; j < result.junctions.size(); ++j) {
            const located_junction& a = result.junctions[i];
            const located_junction& b = result.junctions[j];
            if (!wz_junctions_connected(params, a.lattice_cell, a.position, b.lattice_cell, b.position))
                continue;
            if (result.edges.size() >= topology_context::max_edges)
                continue;
            const glm::dvec3 bend = cylinder_bend_offset(params, a.lattice_cell, a.position, b.lattice_cell, b.position);
            // A quadratic bezier's maximum perpendicular deviation from its own straight chord is
            // exactly half the bend offset's magnitude (reached at t=0.5) — so any point farther
            // than cylinder_radius + that deviation from the *chord* provably can't be within
            // cylinder_radius of the true (bent) curve either. safety_margin additionally covers
            // the largest pyramid band (3x the coarsest level's cell_size) refine_topology_depth's
            // noise gate could still care about, so a rejected edge is guaranteed irrelevant to
            // the gate too, not just to the raw depth sign — see sample_raw_topology_depth's own
            // comment for where this is spent.
            const double safety_margin = params.pyramid_levels.empty() ? 0.0 : 3.0 * params.pyramid_levels.front().cell_size;
            const double reject_radius   = params.cylinder_radius + 0.5 * glm::length(bend) + safety_margin;
            result.edges.push_back({.pos_a = a.position, .pos_b = b.position, .bend_offset = bend, .reject_radius = reject_radius});
        }
    }
    return result;
}

auto sample_raw_topology_depth(const topology_context& context, const topology_params& params, glm::dvec3 world_position) noexcept
    -> topology_depth {
    topology_depth result;

    for (const located_junction& junction : context.junctions) {
        const double distance = glm::length(world_position - junction.position);
        const double depth    = params.junction_hub_radius - distance;
        if (depth > result.hub_depth) {
            result.hub_depth  = depth;
            result.hub_center = junction.position;
        }
    }

    for (const topology_edge& edge : context.edges) {
        // Cheap reject before the expensive Newton-iteration curve distance below: distance to
        // the edge's straight *chord* is O(1) (a projection + clamp, no iteration), and
        // reject_radius already accounts for how far the true bent curve could deviate from that
        // chord (see resolve_topology_context's own comment) — skipping here is exact, not a
        // heuristic, for whether this edge could matter to the eventual "biggest depth wins"
        // result. This is what keeps a chunk's ~100-250 candidate edges (a real count once the
        // search radius correctly matches cylinder_max_edge_length — see topology_params's own
        // comment) from each paying a full Newton iteration for every one of a chunk's ~32000
        // cells, when only a handful are ever close enough to matter for any given cell.
        const glm::dvec3 chord            = edge.pos_b - edge.pos_a;
        const double       chord_length_sq = glm::dot(chord, chord);
        const double       chord_t =
            chord_length_sq > 1e-9 ? std::clamp(glm::dot(world_position - edge.pos_a, chord) / chord_length_sq, 0.0, 1.0) : 0.0;
        const glm::dvec3 to_chord = world_position - (edge.pos_a + chord_t * chord);
        if (glm::dot(to_chord, to_chord) > edge.reject_radius * edge.reject_radius)
            continue;

        const glm::dvec3 point = nearest_point_on_cylinder_axis(edge.pos_a, edge.pos_b, edge.bend_offset, world_position);
        const double       depth = params.cylinder_radius - glm::length(world_position - point);
        if (depth > result.cylinder_depth) {
            result.cylinder_depth      = depth;
            result.cylinder_axis_point = point;
        }
    }
    return result;
}

auto sample_raw_topology_depth(const topology_params& params, glm::dvec3 world_position) noexcept -> topology_depth {
    return sample_raw_topology_depth(resolve_topology_context(params, world_position, world_position), params, world_position);
}

auto refine_topology_depth(const topology_params& params, int level_index, glm::dvec3 world_position,
                           const topology_depth& parent) noexcept -> topology_depth {
    const pyramid_level& level = params.pyramid_levels[static_cast<std::size_t>(level_index)];
    const double            band  = 3.0 * level.cell_size;
    const auto               gate  = [&](double depth) noexcept {
        return std::clamp(1.0 - std::abs(depth) / band, 0.0, 1.0);
    };

    topology_depth refined = parent;
    if (const double g = gate(parent.hub_depth); g > 0.0) {
        const glm::dvec3 to_point  = world_position - parent.hub_center;
        const double        distance = glm::length(to_point);
        const glm::dvec3 direction = distance > 1e-9 ? to_point / distance : glm::dvec3{1.0, 0.0, 0.0};
        const std::uint64_t hub_seed = terrain_noise::hash_u64(params.seed, k_hub_tag, level_index, 0);
        refined.hub_depth += level.amplitude * g *
            terrain_noise::value_noise3(hub_seed, direction * (params.junction_hub_radius / level.cell_size));
    }
    if (const double g = gate(parent.cylinder_depth); g > 0.0) {
        const std::uint64_t cylinder_seed = terrain_noise::hash_u64(params.seed, k_cylinder_tag, level_index, 0);
        refined.cylinder_depth += level.amplitude * g * terrain_noise::value_noise3(cylinder_seed, world_position / level.cell_size);
    }
    return refined;
}

auto topology_sample_from_depth(const topology_depth& depth) noexcept -> topology_sample {
    topology_sample sample;
    sample.depth = std::max(depth.hub_depth, depth.cylinder_depth);
    const bool wz_hub_dominant = depth.hub_depth >= depth.cylinder_depth;
    sample.nearest_center       = wz_hub_dominant ? depth.hub_center : depth.cylinder_axis_point;
    sample.biome = !(sample.depth > 0.0) ? root_biome::void_space : (wz_hub_dominant ? root_biome::conjunction : root_biome::cylinder);
    return sample;
}

auto pyramid_level_count_for_cell_size(const topology_params& params, double min_cell_size) noexcept -> int {
    int count = 0;
    for (const pyramid_level& level : params.pyramid_levels) {
        if (level.cell_size < min_cell_size)
            break;
        ++count;
    }
    return count;
}

namespace {

auto walk_pyramid(const topology_params& params, glm::dvec3 world_position, topology_depth depth, int level_count) noexcept
    -> topology_sample {
    const int clamped_level_count = std::min(level_count, static_cast<int>(params.pyramid_levels.size()));
    for (int level_index = 0; level_index < clamped_level_count; ++level_index) {
        const topology_depth refined    = refine_topology_depth(params, level_index, world_position, depth);
        const bool               any_change = refined.hub_depth != depth.hub_depth || refined.cylinder_depth != depth.cylinder_depth;
        depth                                 = refined;
        if (!any_change)
            break; // every remaining (finer) level's band is <= this one's — its gate is provably 0 too
    }

    return topology_sample_from_depth(depth);
}

} // namespace

auto sample_topology(const topology_context& context, const topology_params& params, glm::dvec3 world_position, int level_count) noexcept
    -> topology_sample {
    return walk_pyramid(params, world_position, sample_raw_topology_depth(context, params, world_position), level_count);
}

auto sample_topology(const topology_params& params, glm::dvec3 world_position, int level_count) noexcept -> topology_sample {
    return sample_topology(resolve_topology_context(params, world_position, world_position), params, world_position, level_count);
}

} // namespace terrain_topology
