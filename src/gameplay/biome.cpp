#include "gameplay/biome.hpp"
#include "gameplay/game_content.hpp"
#include "gameplay/game_data_error.hpp"
#include "gameplay/terrain.hpp"
#include "utils/deterministic_math.hpp"
#include <fmt/format.h>
#include <glm/ext/vector_int3_sized.hpp>

namespace {
constexpr uint64_t k_salt_zoom = 0xb10e0000ULL, k_salt_pick = 0xb10e1000ULL, k_salt_temperature = 0xb10e2000ULL, k_salt_humidity = 0xb10e3000ULL;
// Chance that a cell takes the region of the neighbouring parent on its side instead of its own.
constexpr double   k_zoom_neighbor_chance = 0.2;
constexpr double   k_climate_wavelength   = 4 * k_biome_region_cell;
// Spreads the bell-shaped noise so each climate value covers about as much of the world.
constexpr double   k_climate_spread       = 1.8;

using cell_coordinates = glm::i64vec3;
using region_chain     = std::array<cell_coordinates, k_biome_zoom_levels + 1>;

// The cells holding the position at each zoom level up to levels, walking up from the finest; fewer
// levels leave edges smoother.
auto region_chain_of(uint64_t seed, glm::dvec3 position, int levels) -> region_chain {
    region_chain chain{};
    auto         cell                  = cell_coordinates{glm::floor(position / (k_biome_region_cell / static_cast<double>(1 << levels)))};
    chain[static_cast<size_t>(levels)] = cell;
    for (int level = levels; level > 0; --level) {
        const uint64_t bits = terrain_system::lattice_hash(seed, cell.x, cell.y, cell.z, k_salt_zoom + static_cast<uint64_t>(level));
        for (int axis = 0; axis < 3; ++axis) {
            const int64_t child  = cell[axis];
            const int64_t parent = child >> 1;
            const double  draw   = static_cast<double>(bits >> (axis * 16) & 0xffff) / 65536.0;
            cell[axis]           = draw < k_zoom_neighbor_chance ? parent + ((child & 1) ? 1 : -1) : parent;
        }
        chain[static_cast<size_t>(level - 1)] = cell;
    }
    return chain;
}

// Unclamped: height cools temperature before clamping.
auto climate_value(uint64_t seed, glm::dvec3 position, uint64_t salt) -> double {
    const double noise = 0.75 * terrain_system::value_noise(seed, position, k_climate_wavelength, salt) + 0.25 * terrain_system::value_noise(seed, position, k_climate_wavelength / 3, salt + 1);
    return 0.5 + 0.5 * k_climate_spread * noise;
}

auto climate_of_point(uint64_t seed, glm::dvec3 position, double depth, double elevation) -> biome_climate {
    const double height = elevation + std::max(-depth, 0.0);
    const double datum  = k_biome_datum_coldest + (k_biome_datum_hottest - k_biome_datum_coldest) * climate_value(seed, position, k_salt_temperature);
    return {std::clamp(datum - height * k_biome_lapse_rate, terrain_system::k_environment_edge_temperature, k_biome_datum_hottest), std::clamp(climate_value(seed, position, k_salt_humidity), 0.0, 1.0), depth};
}

struct corner_region {
    region_chain chain;
    double       weight;
};
// The regions of the eight zoom cells around the position, weighted by smoothstep distance.
auto corner_regions(uint64_t seed, glm::dvec3 position, int levels) -> std::array<corner_region, 8> {
    const double zoom_cell = k_biome_region_cell / static_cast<double>(1 << levels);
    const auto   scaled    = position / zoom_cell - 0.5;
    const auto   corner    = glm::floor(scaled);
    auto         f         = scaled - corner;
    f                      = f * f * (3.0 - 2.0 * f);
    std::array<corner_region, 8> out;
    for (int i = 0; i < 8; ++i) {
        const cell_coordinates offset{i & 1, i >> 1 & 1, i >> 2};
        out[static_cast<size_t>(i)] = {region_chain_of(seed, (glm::dvec3{cell_coordinates{corner} + offset} + 0.5) * zoom_cell, levels), (offset.x ? f.x : 1 - f.x) * (offset.y ? f.y : 1 - f.y) * (offset.z ? f.z : 1 - f.z)};
    }
    return out;
}

auto within(const biome_range& range, double value) -> bool {
    return (!range.minimum || value >= *range.minimum) && (!range.maximum || value <= *range.maximum);
}
auto bounded(const biome_range& range) -> bool { return range.minimum || range.maximum; }
auto fits(const biome_definition& definition, biome_climate climate) -> bool {
    return definition.layer == biome_layer_at(climate.depth) && within(definition.temperature, climate.temperature) && within(definition.humidity, climate.humidity);
}

// A decision coarser than this zoom level (1024 m cells) reads the climate of the point's zoomed
// cell at this level, so snow caps survive at mountain scale.
constexpr int k_climate_level = 2;

// The climate of zoomed cells' centres at one depth. The ground's part of a cell's climate depends
// on the cell alone, so each thread remembers it for recent cells; mesh vertices arrive in spatial
// order, so nearly every lookup finds it.
class cell_climates {
public:
    cell_climates(uint64_t seed, double depth)
        : m_seed(seed)
        , m_depth(depth) {}

    auto at(const cell_coordinates& cell, int level) -> biome_climate {
        struct ground {
            uint64_t         seed{};
            int              level{-1};
            cell_coordinates cell{};
            double           temperature{}, humidity{}; // Before height above the ground cools it.
        };
        thread_local std::array<ground, 256> v_grounds;
        auto&                                entry = v_grounds[terrain_system::lattice_hash(m_seed, cell.x, cell.y, cell.z, static_cast<uint64_t>(level)) % v_grounds.size()];
        if (entry.level != level || entry.cell != cell || entry.seed != m_seed) {
            const glm::dvec3 center = (glm::dvec3{cell} + 0.5) * (k_biome_region_cell / static_cast<double>(1 << level));
            const double     datum  = k_biome_datum_coldest + (k_biome_datum_hottest - k_biome_datum_coldest) * climate_value(m_seed, center, k_salt_temperature);
            entry                   = {m_seed, level, cell, datum - biome_elevation(m_seed, center) * k_biome_lapse_rate, std::clamp(climate_value(m_seed, center, k_salt_humidity), 0.0, 1.0)};
        }
        return {std::clamp(entry.temperature - std::max(-m_depth, 0.0) * k_biome_lapse_rate, terrain_system::k_environment_edge_temperature, k_biome_datum_hottest), entry.humidity, m_depth};
    }
    auto depth() const -> double { return m_depth; }

private:
    uint64_t m_seed;
    double   m_depth;
};

auto id_hash(std::string_view id) -> uint64_t {
    uint64_t hash = 14695981039346656037ull;
    for (const char c : id)
        hash = (hash ^ static_cast<uint8_t>(c)) * 1099511628211ull;
    return hash;
}

auto parent_of(const biome_definition& definition) -> std::optional<size_t> {
    return definition.parent ? std::optional<size_t>{definition.parent->index.value} : std::nullopt;
}

// Descends the biome tree from the top-level biomes. Every depth decides in the point's zoomed cell
// of its own zoom level, among the children that fit the climate of that cell (or of its zoomed
// k_climate_level cell, if coarser) and the point's layer; finer zoom steps copy the decision, and
// nothing is checked at the point. Each candidate draws u from the cell and its own record ID and
// scores u^(1/weight), so a biome added by a data patch takes only the cells it wins. Stops at a
// biome without fitting children, or where the depth's zoom level is finer than levels.
auto pick(uint64_t seed, const region_chain& chain, int levels, cell_climates& climates) -> biome {
    const auto&           biomes = game_content().biomes;
    const auto            layer  = biome_layer_at(climates.depth());
    std::optional<size_t> chosen;
    for (int level = 0; level <= levels; level += k_biome_zoom_levels_per_depth) {
        const auto&                  cell  = chain[static_cast<size_t>(level)];
        const auto                   base  = terrain_system::lattice_hash(seed, cell.x, cell.y, cell.z, k_salt_pick + static_cast<uint64_t>(level));
        size_t                       best  = biomes.size();
        double                       score = -std::numeric_limits<double>::infinity();
        std::optional<biome_climate> climate;
        for (size_t i = 0; i < biomes.size(); ++i) {
            if (parent_of(biomes[i]) != chosen || biomes[i].layer != layer)
                continue;
            if (bounded(biomes[i].temperature) || bounded(biomes[i].humidity)) {
                if (!climate) {
                    const int at = std::min(std::max(level, k_climate_level), levels);
                    climate      = climates.at(chain[static_cast<size_t>(at)], at);
                }
                if (!fits(biomes[i], *climate))
                    continue;
            }
            const double u = (static_cast<double>(terrain_system::lattice_hash(base, 0, 0, 0, id_hash(biomes[i].id)) >> 11) + 0.5) * 0x1.0p-53;
            if (const double s = deterministic_math::log(u) / biomes[i].weight; s > score) {
                score = s;
                best  = i;
            }
        }
        if (best == biomes.size())
            break;
        chosen = best;
    }
    if (!chosen)
        throw std::logic_error("no biome fits; compiling the game data checks coverage");
    return {static_cast<uint16_t>(*chosen)};
}

auto palette_color(const biome_definition& definition, uint64_t seed, glm::dvec3 position, double cell) -> glm::vec3 {
    const auto& palette = definition.palette;
    if (palette.size() == 1)
        return palette.front();
    const double weight = std::clamp(400.0 / (4.0 * cell) - 1.0, 0.0, 1.0);
    const double broad  = 0.75 * terrain_system::value_noise(seed, position, 1500.0, 0xc0102ULL) + 0.25 * terrain_system::value_noise(seed, position, 600.0, 0xc0103ULL);
    const double fine   = weight > 0.0 ? weight * terrain_system::value_noise(seed, position, 400.0, 0xc0104ULL) : 0.0;
    const double index  = std::clamp((broad * 1.4 + 1.0) * 0.5 + 0.35 * fine, 0.0, 1.0) * static_cast<double>(palette.size() - 1);
    const auto   low    = std::min(static_cast<size_t>(index), palette.size() - 2);
    const double t      = std::clamp(index - static_cast<double>(low), 0.0, 1.0);
    const double blend  = t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
    return glm::mix(palette[low], palette[low + 1], static_cast<float>(blend));
}

// The crowns' mean colour, and the share of flat ground randomly placed crowns of mean size cover.
auto canopy_of(const biome_definition& definition) -> std::pair<glm::vec3, float> {
    glm::vec3 color{};
    double    total{}, area{};
    for (const auto& entry : definition.trees) {
        const auto&  species  = tree_species_of(entry.species.index);
        const double radius   = species.canopy_radius * 0.5 * (species.height_minimum + species.height_maximum);
        color                += static_cast<float>(entry.weight) * species.canopy_color;
        total                += entry.weight;
        area                 += entry.weight * glm::pi<double>() * radius * radius;
    }
    if (!(total > 0))
        return {};
    return {color / static_cast<float>(total), static_cast<float>(1.0 - deterministic_math::exp(-definition.tree_density / 10000.0 * area / total))};
}
}

auto compile_biome_definition(const biome_definition& definition) -> void {
    const auto positive = [](double value) { return value > 0 && std::isfinite(value); };
    if (std::to_underlying(definition.layer) >= std::to_underlying(biome_layer::count))
        throw game_data_field_error("layer", "needs a layer");
    if (!positive(definition.weight))
        throw game_data_field_error("weight", "needs a positive weight");
    for (const auto& [name, range] : {
             std::pair{"temperature", &definition.temperature},
             {"humidity",    &definition.humidity   }
    })
        if (range->minimum && range->maximum && !(*range->minimum <= *range->maximum))
            throw game_data_field_error(name, "needs a minimum no greater than its maximum");
    if (definition.palette.empty())
        throw game_data_field_error("palette", "needs a colour");
    for (size_t i = 0; i < definition.palette.size(); ++i)
        if (glm::any(glm::lessThan(definition.palette[i], glm::vec3{0})) || glm::any(glm::greaterThan(definition.palette[i], glm::vec3{1})))
            throw game_data_field_error(fmt::format("palette/{}", i), "needs red, green and blue from 0 to 1");
    for (size_t i = 0; i < definition.deposits.size(); ++i)
        if (!positive(definition.deposits[i].weight))
            throw game_data_field_error(fmt::format("deposits/{}/weight", i), "needs a positive weight");
    if (!(definition.tree_density >= 0 && definition.tree_density <= k_tree_density_limit))
        throw game_data_field_error("tree_density", fmt::format("needs a density from 0 to {:.0f}", k_tree_density_limit));
    for (size_t i = 0; i < definition.trees.size(); ++i)
        if (!positive(definition.trees[i].weight))
            throw game_data_field_error(fmt::format("trees/{}/weight", i), "needs a positive weight");
}

// The bounds split each axis into intervals that a biome covers wholly or not at all, so testing
// every bound and a point inside every interval tests everything.
auto check_biome_catalog(std::span<const biome_definition> biomes) -> void {
    for (const auto& definition : biomes) {
        const auto fail = [&](std::string_view problem) { return game_data_error(definition.id, "parent", std::string{problem}, fmt::format("biome {} {}", definition.id, problem)); };
        if (definition.parent && biomes[definition.parent->index.value].layer != definition.layer)
            throw fail("needs the layer of its parent");
        int depth = 0;
        for (auto parent = parent_of(definition); parent; parent = parent_of(biomes[*parent]))
            if (++depth >= k_biome_tree_depth)
                throw fail(fmt::format("is nested deeper than {} levels, or its parents loop", k_biome_tree_depth));
    }
    const auto probes = [&](biome_range biome_definition::* member, double lowest, double highest) {
        std::vector<double> bounds{lowest, highest};
        for (const auto& definition : biomes)
            for (const auto bound : {(definition.*member).minimum, (definition.*member).maximum})
                if (bound && *bound > lowest && *bound < highest)
                    bounds.push_back(*bound);
        std::ranges::sort(bounds);
        bounds.erase(std::ranges::unique(bounds).begin(), bounds.end());
        std::vector<double> out;
        for (size_t i = 0; i < bounds.size(); ++i) {
            out.push_back(bounds[i]);
            if (i + 1 < bounds.size())
                out.push_back(0.5 * (bounds[i] + bounds[i + 1]));
        }
        return out;
    };
    constexpr std::array<std::string_view, 4> k_layer_names{"sky", "surface", "underground", "deep underground"};
    constexpr std::array                      k_layer_depths{-k_biome_sky_altitude - 1, 0.0, k_biome_underground_depth, k_biome_deep_underground_depth};
    const auto                                temperatures = probes(&biome_definition::temperature, terrain_system::k_environment_edge_temperature, k_biome_datum_hottest);
    const auto                                humidities   = probes(&biome_definition::humidity, 0.0, 1.0);
    for (size_t layer = 0; layer < k_layer_names.size(); ++layer)
        for (const double temperature : temperatures)
            for (const double humidity : humidities)
                if (std::ranges::none_of(biomes, [&](const biome_definition& definition) { return !definition.parent && fits(definition, {temperature, humidity, k_layer_depths[layer]}); }))
                    throw std::runtime_error(fmt::format("no {} biome covers temperature {:.2f} K, humidity {:.3g}", k_layer_names[layer], temperature, humidity));
}

auto biome_depth(uint64_t seed, glm::dvec3 position) -> double { return -terrain_system::generated_signed_distance(seed, position, 0); }

auto biome_elevation(uint64_t seed, glm::dvec3 position) -> double { return terrain_system::generated_signed_distance(seed, position, 15) - terrain_system::generated_signed_distance(seed, position, k_biome_elevation_lod); }

auto biome_mesh_depth(uint64_t seed, glm::dvec3 position, int lod) -> double { return lod > k_biome_layered_mesh_lod ? 0.0 : biome_depth(seed, position); }

auto biome_layer_at(double depth) -> biome_layer {
    if (depth < -k_biome_sky_altitude)
        return biome_layer::sky;
    if (depth < k_biome_underground_depth)
        return biome_layer::surface;
    return depth < k_biome_deep_underground_depth ? biome_layer::underground : biome_layer::deep_underground;
}

auto biome_climate_at(uint64_t seed, glm::dvec3 position, double depth) -> biome_climate { return climate_of_point(seed, position, depth, biome_elevation(seed, position)); }

auto biome_at(uint64_t seed, glm::dvec3 position, double depth) -> biome {
    cell_climates climates(seed, depth);
    return pick(seed, region_chain_of(seed, position, k_biome_zoom_levels), k_biome_zoom_levels, climates);
}

auto biome_of(biome value) -> const biome_definition& { return game_content().biomes.at(value.value); }

auto terrain_color(uint64_t seed, glm::dvec3 position, int lod) -> glm::vec3 {
    const auto&   biomes = game_content().biomes;
    cell_climates climates(seed, biome_mesh_depth(seed, position, lod));
    const double  cell   = terrain_system::cell_size_in_meters(lod);
    // Region edges stop at cells of at least two vertex spacings; finer ones would alias into noise.
    int           levels = k_biome_zoom_levels;
    while (levels > 0 && k_biome_region_cell / static_cast<double>(1 << levels) < 2.0 * cell)
        --levels;
    std::array<std::pair<biome, double>, 8> weights;
    size_t                                  weight_count = 0;
    for (const auto& corner : corner_regions(seed, position, levels)) {
        const auto picked = pick(seed, corner.chain, levels, climates);
        auto       entry  = std::find_if(weights.begin(), weights.begin() + weight_count, [&](const auto& w) { return w.first == picked; });
        if (entry == weights.begin() + weight_count)
            weights[weight_count++] = {picked, corner.weight};
        else
            entry->second += corner.weight;
    }

    glm::vec3 albedo{};
    for (size_t i = 0; i < weight_count; ++i) {
        const auto& definition = biomes[weights[i].first.value];
        auto        color      = palette_color(definition, seed, position, cell);
        if (lod >= k_tree_far_lod) {
            const auto [canopy, cover] = canopy_of(definition);
            color                      = glm::mix(color, canopy, cover);
        }
        albedo += static_cast<float>(weights[i].second) * color;
    }
    const auto band = [&](double wavelength, uint64_t salt) {
        const double weight = std::clamp(wavelength / (4.0 * cell) - 1.0, 0.0, 1.0);
        return weight > 0.0 ? weight * terrain_system::value_noise(seed, position, wavelength, salt) : 0.0;
    };
    const double shade = 1.0 + 0.18 * band(60.0, 0xc0105ULL) + 0.08 * band(4.0, 0xc0106ULL);
    return glm::clamp(albedo * static_cast<float>(shade), glm::vec3{0.0f}, glm::vec3{1.0f});
}
