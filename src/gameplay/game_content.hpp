#pragma once
#include "gameplay/biome.hpp"
#include "gameplay/crafting.hpp"
#include "gameplay/inventory.hpp"
#include "gameplay/structure.hpp"
#include <filesystem>
#include <memory>
#include <optional>
#include <span>

struct data_patch;

// The compiled game data of one game (docs/game_data.md): its data patches merged, checked and
// numbered. Loaded when a game is created, loaded or joined, and never changed afterwards.
struct compiled_game_content {
    std::vector<std::string>                         data_patches; // In load order.
    std::vector<connection_kind_definition>          connection_kinds;
    std::vector<structure_part_definition>           parts;
    std::vector<item_definition>                     items;
    std::vector<actor_definition>                    actors;
    std::vector<deposit_resource_definition>         deposit_resources;
    std::vector<biome_definition>                    biomes;
    std::vector<tree_species_definition>             tree_species;
    std::vector<character_action_state_definition>   character_action_states;
    std::vector<seat_kind_definition>                seat_kinds;
    std::vector<crafting_environment_definition>     crafting_environments;
    std::vector<recipe_definition>                   recipes;
    std::vector<mixture_component_definition>        mixture_components;
    std::vector<alloy_definition>                    alloys;
    // Each part without parameters is also an item, the part fully assembled, appended to items
    // with the part's record ID (docs/construction.md#assembled-parts). Derived from parts.
    std::vector<std::optional<item_kind>>            part_items;
    std::vector<std::optional<part_kind>>            item_parts;
    // Derived from character_action_states, outside the hash.
    std::vector<std::vector<character_action_state>> character_action_state_children;
    // Records the code relies on (engine_records).
    catalog_index<actor_definition>                  character_walker;
    catalog_index<structure_part_definition>         loose_items;
    uint64_t                                         hash{}; // Of every catalog; saves and peers must match it.
    // The data patches it was compiled from, outside the hash; a server sends them to joining peers.
    std::shared_ptr<const std::vector<data_patch>>   sources;
};

// The data patches a new game selects. Official updates add patches instead of changing published ones.
inline const std::vector<std::string> k_vanilla_data_patches{"vanilla_000"};

// Records of vanilla_000 that engine code names (docs/game_data.md#engine-references). All but
// main_engine are required.
namespace engine_records {
inline constexpr std::string_view main_engine      = "vanilla_000:2";
inline constexpr std::string_view character_walker = "vanilla_000:36";
inline constexpr std::string_view loose_items      = "vanilla_000:126";
}

// Checks the catalogs, resolves references and computes the hash. Throws std::runtime_error naming
// the record at fault.
auto compile_game_content(compiled_game_content content) -> compiled_game_content;
// Where data patch directories are searched, set once at startup.
auto set_game_data_directories(std::vector<std::filesystem::path> directories) -> void;
// Reads the patches from disk every time: edits to the files show in the next game, never in a
// running one. Throws when a patch is missing or the data does not compile.
auto load_game_content(std::span<const std::string> data_patches) -> std::shared_ptr<const compiled_game_content>;
// Merges and compiles data patches already read, in load order.
auto compile_data_patches(std::vector<data_patch> load_order) -> std::shared_ptr<const compiled_game_content>;
// Makes the content the game data of this process's game. Content activated earlier stays valid,
// so a thread still reading it during the switch is safe.
auto activate_game_content(std::shared_ptr<const compiled_game_content> content) -> void;
auto game_content() -> const compiled_game_content&;
auto wz_game_content_active() -> bool;

template <class Record, class Content>
    requires std::is_same_v<std::remove_const_t<Content>, compiled_game_content>
auto catalog_of(Content& content) -> auto& {
    if constexpr (std::is_same_v<Record, connection_kind_definition>)
        return content.connection_kinds;
    else if constexpr (std::is_same_v<Record, structure_part_definition>)
        return content.parts;
    else if constexpr (std::is_same_v<Record, item_definition>)
        return content.items;
    else if constexpr (std::is_same_v<Record, actor_definition>)
        return content.actors;
    else if constexpr (std::is_same_v<Record, deposit_resource_definition>)
        return content.deposit_resources;
    else if constexpr (std::is_same_v<Record, biome_definition>)
        return content.biomes;
    else if constexpr (std::is_same_v<Record, tree_species_definition>)
        return content.tree_species;
    else if constexpr (std::is_same_v<Record, character_action_state_definition>)
        return content.character_action_states;
    else if constexpr (std::is_same_v<Record, seat_kind_definition>)
        return content.seat_kinds;
    else if constexpr (std::is_same_v<Record, crafting_environment_definition>)
        return content.crafting_environments;
    else if constexpr (std::is_same_v<Record, mixture_component_definition>)
        return content.mixture_components;
    else if constexpr (std::is_same_v<Record, alloy_definition>)
        return content.alloys;
    else
        return content.recipes;
}
// By record ID, for setup and tools; ticks use indices.
template <class Record>
auto find_record(std::string_view id) -> std::optional<catalog_index<Record>> {
    const auto& catalog = catalog_of<Record>(game_content());
    for (size_t i = 0; i < catalog.size(); ++i)
        if (catalog[i].id == id)
            return catalog_index<Record>{static_cast<uint16_t>(i)};
    return std::nullopt;
}
template <class Record>
auto require_record(std::string_view id) -> catalog_index<Record> {
    if (const auto found = find_record<Record>(id))
        return *found;
    throw std::runtime_error("game data has no " + std::string{id});
}
// By the editor name a data patch gives its record, for tools.
template <class Record>
auto find_record_by_editor_name(std::string_view data_patch, std::string_view editor_name) -> std::optional<catalog_index<Record>> {
    const auto& catalog = catalog_of<Record>(game_content());
    for (size_t i = 0; i < catalog.size(); ++i)
        if (catalog[i].editor_name == editor_name && catalog[i].id.starts_with(data_patch) && catalog[i].id.size() > data_patch.size() && catalog[i].id[data_patch.size()] == ':')
            return catalog_index<Record>{static_cast<uint16_t>(i)};
    return std::nullopt;
}
