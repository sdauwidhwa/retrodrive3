#include "gameplay/tree.hpp"
#include "gameplay/biome.hpp"
#include "gameplay/game_content.hpp"
#include "gameplay/game_data_error.hpp"
#include "gameplay/terrain.hpp"
#include "perf/zone_marker.hpp"
#include "utils/seeded_random.hpp"

namespace {
constexpr uint64_t k_salt_trees          = 0x7ee5ULL;
constexpr double   k_tree_slope_cosine   = 0.766;       // 40 degrees.
constexpr double   k_tree_gravity        = 2.0;         // Metres per second squared; weaker gravity grows none.
constexpr double   k_tree_spacing        = 1.5;         // Metres between trunks, beyond their radii.
constexpr double   k_tree_sink           = 0.3;
constexpr double   k_tree_surface_search = k_tree_cell; // Farther than half the cell's diagonal, with a margin.

auto inside(tree_cell_id cell, glm::dvec3 position) -> bool { return tree_cell_of(position) == cell; }
}

auto compile_tree_species_definition(const tree_species_definition& definition) -> void {
    const auto positive = [](double value) { return value > 0 && std::isfinite(value); };
    if (std::to_underlying(definition.canopy) >= std::to_underlying(tree_canopy_shape::count))
        throw game_data_field_error("canopy", "needs a canopy shape");
    if (!positive(definition.height_minimum))
        throw game_data_field_error("height_minimum", "needs a positive height");
    if (!(definition.height_maximum >= definition.height_minimum && definition.height_maximum <= k_tree_height_limit))
        throw game_data_field_error("height_maximum", "needs a height from the minimum to 60");
    if (!positive(definition.trunk_radius_minimum))
        throw game_data_field_error("trunk_radius_minimum", "needs a positive radius");
    if (!(definition.trunk_radius_maximum >= definition.trunk_radius_minimum && definition.trunk_radius_maximum <= k_tree_trunk_limit))
        throw game_data_field_error("trunk_radius_maximum", "needs a radius from the minimum to 4");
    if (!(positive(definition.canopy_radius) && definition.canopy_radius <= 1))
        throw game_data_field_error("canopy_radius", "needs a fraction above 0, up to 1");
    if (!(definition.canopy_base >= 0 && definition.canopy_base < 1))
        throw game_data_field_error("canopy_base", "needs a fraction from 0, below 1");
    for (const auto& [name, color] : {
             std::pair{"trunk_color",  definition.trunk_color },
             {"canopy_color", definition.canopy_color}
    })
        if (glm::any(glm::lessThan(color, glm::vec3{0})) || glm::any(glm::greaterThan(color, glm::vec3{1})))
            throw game_data_field_error(name, "needs red, green and blue from 0 to 1");
    if (!(definition.snap_per_metre >= 0 && definition.snap_per_metre <= 1000))
        throw game_data_field_error("snap_per_metre", "needs a count from 0 to 1000");
    if (definition.snap_per_metre > 0 && definition.snap_items.empty())
        throw game_data_field_error("snap_items", "needs an item to snap off");
}

auto tree_species_of(tree_species species) -> const tree_species_definition& { return game_content().tree_species.at(species.value); }

auto tree_cell_of(glm::dvec3 position) -> tree_cell_id {
    const auto cell = glm::floor(position / k_tree_cell);
    return {static_cast<int64_t>(cell.x), static_cast<int64_t>(cell.y), static_cast<int64_t>(cell.z)};
}

auto tree_cell_origin(tree_cell_id cell) -> glm::dvec3 {
    return glm::dvec3{static_cast<double>(cell.x), static_cast<double>(cell.y), static_cast<double>(cell.z)} * k_tree_cell;
}

auto tree_canopy_radius(const tree& value) -> float {
    return static_cast<float>(tree_species_of(value.species).canopy_radius) * value.height;
}

auto tree_trunk_distance(const tree& value, glm::dvec3 point) -> double {
    const glm::dvec3 up{value.up};
    const double     along = std::clamp(glm::dot(point - value.base, up), 0.0, static_cast<double>(value.height));
    return glm::distance(point, value.base + up * along) - value.trunk_radius;
}

auto tree_snap_count(const tree& value) -> uint32_t {
    return static_cast<uint32_t>(tree_species_of(value.species).snap_per_metre * value.height);
}

auto tree_snapped_item(const tree& value, uint32_t snapped) -> item_kind {
    const auto& items = tree_species_of(value.species).snap_items;
    return items[snapped % items.size()].index;
}

// Candidates draw all their random numbers before any test, so refusing one never moves another.
// The cell's biome and gravity hold for all its trees.
auto trees_in_cell(uint64_t seed, tree_cell_id cell) -> std::vector<tree> {
    perf_zone_cpu    zone("trees_in_cell");
    const glm::dvec3 origin = tree_cell_origin(cell);
    const glm::dvec3 center = origin + glm::dvec3{k_tree_cell / 2};
    if (std::abs(terrain_system::generated_signed_distance(seed, center, 0)) > k_tree_surface_search)
        return {};
    const auto surface = terrain_system::project_to_generated_surface(seed, center, 0.5, 8);
    if (!surface)
        return {};
    const auto& definition = biome_of(biome_at(seed, *surface, biome_depth(seed, *surface)));
    if (definition.trees.empty() || !(definition.tree_density > 0))
        return {};
    const auto gravity = terrain_system::environment_at(seed, center).gravity;
    if (glm::length(gravity) < k_tree_gravity)
        return {};
    const glm::dvec3 up   = -glm::normalize(gravity);
    const double     keep = definition.tree_density / k_tree_density_limit;
    double           total{};
    for (const auto& entry : definition.trees)
        total += entry.weight;

    seeded_random     random{terrain_system::lattice_hash(seed, cell.x, cell.y, cell.z, k_salt_trees)};
    std::vector<tree> out;
    for (uint16_t index = 0; index < k_tree_candidates; ++index) {
        glm::dvec3 start;
        for (int axis = 0; axis < 3; ++axis)
            start[axis] = origin[axis] + k_tree_cell * random.next();
        const double roll = random.next(), size = random.next(), kind = random.next() * total;
        if (roll >= keep)
            continue;
        const auto point = terrain_system::project_to_generated_surface(seed, start, 0.1, 8);
        if (!point || !inside(cell, *point))
            continue;
        const auto   normal = glm::normalize(terrain_system::generated_gradient(seed, *point, 0.25));
        const double slope  = glm::dot(normal, up);
        if (slope < k_tree_slope_cosine)
            continue;

        tree_species species = definition.trees.back().species.index;
        double       below{};
        for (const auto& entry : definition.trees) {
            below += entry.weight;
            if (kind < below) {
                species = entry.species.index;
                break;
            }
        }
        const auto&  shape  = tree_species_of(species);
        const double height = shape.height_minimum + (shape.height_maximum - shape.height_minimum) * size;
        const double radius = shape.trunk_radius_minimum + (shape.trunk_radius_maximum - shape.trunk_radius_minimum) * size;
        if (std::ranges::any_of(out, [&](const tree& other) { return glm::distance(other.base, *point) < radius + other.trunk_radius + k_tree_spacing; }))
            continue;
        // Open sky over the crown: no trees in caves or under overhangs.
        if (terrain_system::generated_signed_distance(seed, *point + up * (0.5 * height), 0) <= 0 || terrain_system::generated_signed_distance(seed, *point + up * height, 0) <= 0)
            continue;
        const double sink = radius * std::sqrt(1 - slope * slope) / slope + k_tree_sink;
        out.push_back({
            .id           = {cell, index},
            .species      = species,
            .base         = *point - up * sink,
            .up           = glm::vec3{up},
            .height       = static_cast<float>(height + sink),
            .trunk_radius = static_cast<float>(radius),
        });
    }
    return out;
}
