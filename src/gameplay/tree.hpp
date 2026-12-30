#pragma once
#include "gameplay/catalog_index.hpp"
#include "gameplay/game_data_note.hpp"
#include "gameplay/inventory.hpp"
#include "pch.hpp"
#include "utils/seeded_random.hpp"
#include <compare>
#include <glm/ext/vector_double3.hpp>

// See docs/natural_resources.md#trees. Where trees stand follows from the seed, the biome and the unedited
// surface, so digging never moves one.

struct tree_species_definition;
struct structure_part_definition;
using tree_species = catalog_index<tree_species_definition>;
template <>
auto catalog_size<tree_species_definition>() noexcept -> size_t;

enum class tree_canopy_shape : uint8_t { cone,
                                         round,
                                         count };

// A tree's size is uniform between the minimums and maximums, height and trunk together. Bare hands
// snap snap_per_metre units off a tree per metre of its height, taking snap_items in turn. Felled,
// it becomes a structure of its root, trunk and crown parts
// (docs/natural_resources.md#felling-and-cutting-up).
struct tree_species_definition {
    std::string                                     id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string                                     editor_name;                 // Renamable; never referenced.
    std::string                                     engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string                                     name;
    tree_canopy_shape                               canopy{tree_canopy_shape::round};
    double                                          height_minimum{}, height_maximum{};
    double                                          trunk_radius_minimum{}, trunk_radius_maximum{};
    double                                          canopy_radius{}, canopy_base{};
    glm::vec3                                       trunk_color{}, canopy_color{};
    std::vector<catalog_reference<item_definition>> snap_items;
    double                                          snap_per_metre{};
    catalog_reference<structure_part_definition>    root_part, trunk_part, crown_part;
};
constexpr auto game_data_notes(const tree_species_definition*) {
    return std::array{
        game_data_note{"canopy",               "",  "Cone or round crown."                                                           },
        game_data_note{"height_minimum",       "m", "Height of the smallest tree, at most 60."                                       },
        game_data_note{"height_maximum",       "m", "Height of the largest tree, at most 60."                                        },
        game_data_note{"trunk_radius_minimum", "m", "Trunk radius of the smallest tree; the collision cylinder's radius."            },
        game_data_note{"trunk_radius_maximum", "m", "Trunk radius of the largest tree, at most 4."                                   },
        game_data_note{"canopy_radius",        "",  "Crown radius as a fraction of the height."                                      },
        game_data_note{"canopy_base",          "",  "Height where the crown starts, as a fraction of the height."                    },
        game_data_note{"trunk_color",          "",  "Red, green and blue 0 to 1."                                                    },
        game_data_note{"canopy_color",         "",  "Red, green and blue 0 to 1. Distant terrain takes it where trees grow."         },
        game_data_note{"snap_items",           "",  "Item IDs snapped off by hand, in turn."                                         },
        game_data_note{"snap_per_metre",       "",  "Units snapped off by hand per metre of height."                                 },
        game_data_note{"root_part",            "",  "A part ID: a choppable cylinder with a foundation, from the base to the ground."},
        game_data_note{"trunk_part",           "",  "A part ID: a choppable cylinder from the ground to the crown."                  },
        game_data_note{"crown_part",           "",  "A part ID: a choppable crown of the species' canopy shape."                     },
    };
}

inline constexpr double k_tree_cell          = 32.0;
inline constexpr int    k_tree_candidates    = 48;                                                        // Per cell; each is kept with the biome's density over the maximum.
inline constexpr double k_tree_density_limit = k_tree_candidates / (k_tree_cell * k_tree_cell) * 10000.0; // Trees per hectare.
inline constexpr double k_tree_height_limit  = 60.0;
inline constexpr double k_tree_trunk_limit   = 4.0;                                                       // Metres of trunk radius.
// Terrain meshes of this LOD and coarser (beyond 256 m) take the canopy colour where trees grow;
// clients draw trees within twice that distance, so the two overlap.
inline constexpr int    k_tree_far_lod       = 5;

struct tree_cell_id {
    int64_t x{}, y{}, z{};
    auto    operator<=>(const tree_cell_id&) const = default;
    struct hasher {
        auto operator()(const tree_cell_id& id) const noexcept -> size_t {
            return static_cast<size_t>(hash_values(0, id.x, id.y, id.z));
        }
    };
};
// A tree's candidate index in its cell names it.
struct tree_id {
    tree_cell_id cell;
    uint16_t     index{};
    auto         operator<=>(const tree_id&) const = default;
};
// The trunk runs from base along up for height; base is sunk below the surface so a slope never
// shows under the trunk.
struct tree {
    tree_id      id;
    tree_species species{};
    glm::dvec3   base{};
    glm::vec3    up{0, 1, 0};
    float        height{}, trunk_radius{};
};

auto               compile_tree_species_definition(const tree_species_definition& definition) -> void;
[[nodiscard]] auto tree_species_of(tree_species species) -> const tree_species_definition&;
[[nodiscard]] auto tree_cell_of(glm::dvec3 position) -> tree_cell_id;
[[nodiscard]] auto tree_cell_origin(tree_cell_id cell) -> glm::dvec3;
// Sorted by index; each stands on the surface within the cell.
[[nodiscard]] auto trees_in_cell(uint64_t seed, tree_cell_id cell) -> std::vector<tree>;
[[nodiscard]] auto tree_canopy_radius(const tree& value) -> float;
// From the trunk's surface; negative inside it.
[[nodiscard]] auto tree_trunk_distance(const tree& value, glm::dvec3 point) -> double;
[[nodiscard]] auto tree_snap_count(const tree& value) -> uint32_t;
[[nodiscard]] auto tree_snapped_item(const tree& value, uint32_t snapped) -> item_kind;

// Units snapped off a tree, and whether it was felled, by the authority. A felled tree is a
// structure and never stands again. revision orders changes for replicas.
struct tree_state {
    tree_id  id;
    uint32_t snapped{};
    uint64_t revision{};
    bool     wz_felled{};
};
inline auto serial_valid(const tree_state& state) noexcept -> bool { return (state.snapped || state.wz_felled) && state.revision; }
