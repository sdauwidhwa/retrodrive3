#pragma once
#include "gameplay/deposit.hpp"

// See docs/resources.md#biomes. Which biome holds a point follows from the seed, the unedited
// terrain and the biome records alone, so digging never changes it.

struct biome_definition;
using biome = catalog_index<biome_definition>;
template <>
auto catalog_size<biome_definition>() noexcept -> size_t;

// Every region has one biome per layer; the depth of the biome climate picks the layer.
enum class biome_layer : uint8_t { sky,
                                   surface,
                                   underground,
                                   deep_underground,
                                   count };
inline constexpr double k_biome_sky_altitude           = 60.0; // Metres above the generated surface where the sky begins.
inline constexpr double k_biome_underground_depth      = 40.0;
inline constexpr double k_biome_deep_underground_depth = 200.0;

// What a biome's ranges and layer are tested against (docs/resources.md#biome-climate): temperature
// and humidity of the region, 0 to 1, and depth of the point.
struct biome_climate {
    double temperature, humidity, depth;
};

// Both bounds inclusive; an absent bound is open.
struct biome_range {
    std::optional<double> minimum, maximum;
};
struct biome_deposit {
    catalog_reference<deposit_resource_definition> resource;
    double                                         weight{};
};
struct biome_definition {
    std::string                id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string                editor_name;                 // Renamable; never referenced.
    std::string                engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string                name;
    biome_layer                layer{biome_layer::surface};
    double                     weight{};
    biome_range                temperature, humidity;
    std::vector<glm::vec3>     palette;
    std::vector<biome_deposit> deposits;
};
constexpr auto game_data_notes(const biome_definition*) {
    return std::array{
        game_data_note{"layer",       "", "Sky from 60 m above the generated surface, surface down to 40 m, underground to 200 m, deep underground below."},
        game_data_note{"weight",      "", "Relative chance of winning a region where other biomes of the layer fit as well."                              },
        game_data_note{"temperature", "", "Range of the region's temperature, 0 to 1."                                                                    },
        game_data_note{"humidity",    "", "Range of the region's humidity, 0 to 1."                                                                       },
        game_data_note{"palette",     "", "Rock colours, red, green and blue 0 to 1, blended across the biome by noise."                                  },
        game_data_note{"deposits",    "", "Deposit resources found in the biome, by relative weight; empty for none."                                     },
    };
}
constexpr auto game_data_notes(const biome_deposit*) {
    return std::array{
        game_data_note{"resource", "", "A deposit resource ID."                               },
        game_data_note{"weight",   "", "Relative chance that a deposit in the biome holds it."},
    };
}

// Regions start as cubes of this size; zooming in with random neighbour picks roughens their edges
// down to 64 m cells.
inline constexpr double k_biome_region_cell = 4096.0;
inline constexpr int    k_biome_zoom_levels = 6;

auto                 compile_biome_definition(const biome_definition& definition) -> void;
// Throws unless every layer has a biome for every temperature and humidity.
auto                 check_biome_coverage(std::span<const biome_definition> biomes) -> void;
// Below the generated surface; negative above it.
[[nodiscard]] auto   biome_depth(uint64_t seed, glm::dvec3 position) -> double;
// Meshes coarser than this show the surface layer everywhere: their vertices can lie further off the
// generated surface than the layers are deep.
inline constexpr int k_biome_layered_mesh_lod = 3;
[[nodiscard]] auto   biome_mesh_depth(uint64_t seed, glm::dvec3 position, int lod) -> double;
[[nodiscard]] auto   biome_layer_at(double depth) -> biome_layer;
[[nodiscard]] auto   biome_climate_at(uint64_t seed, glm::dvec3 position, double depth) -> biome_climate;
[[nodiscard]] auto   biome_at(uint64_t seed, glm::dvec3 position, double depth) -> biome;
[[nodiscard]] auto   biome_of(biome value) -> const biome_definition&;
// Rock albedo: the palettes of the biomes around the position, blended across 64 m cells, with
// finer variation. Region edges and bands finer than a few cells of lod are left out, so distant
// meshes do not alias.
[[nodiscard]] auto   terrain_color(uint64_t seed, glm::dvec3 position, int lod) -> glm::vec3;
