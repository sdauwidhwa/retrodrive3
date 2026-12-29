#pragma once
#include "gameplay/structure.hpp"

// docs/crafting.md. Where recipes can run: by hand, with building tools, at a crafting table.
struct crafting_environment_definition {
    std::string id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string editor_name;                 // Renamable; never referenced.
    std::string engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string name;
    bool        wz_always_available{};
};
constexpr auto game_data_notes(const crafting_environment_definition*) {
    return std::array{
        game_data_note{"wz_always_available", "", "Every character has it, as by hand; otherwise a held item or a part within reach provides it by its crafting_environment module."},
    };
}
using crafting_environment = catalog_index<crafting_environment_definition>;

struct recipe_stack {
    std::optional<catalog_reference<item_definition>>           item;
    std::optional<catalog_reference<structure_part_definition>> part;
    uint32_t                                                    count{1};
};
constexpr auto game_data_notes(const recipe_stack*) {
    return std::array{
        game_data_note{"item", "", "Exactly one of item and part."                                                     },
        game_data_note{"part", "", "A fully assembled part, held in inventories as an item. Not a parametric part yet."},
    };
}
struct recipe_definition {
    std::string                                        id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string                                        editor_name;                 // Renamable; never referenced.
    std::string                                        engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string                                        name;
    catalog_reference<crafting_environment_definition> environment;
    std::vector<recipe_stack>                          inputs, outputs;
};
constexpr auto game_data_notes(const recipe_definition*) {
    return std::array{
        game_data_note{"inputs",  "", "Taken from the character's inventories, then from storage within reach. Container items cannot be crafted yet."},
        game_data_note{"outputs", "", "Put in the same places, in the same order."                                                                    },
    };
}
using recipe_kind = catalog_index<recipe_definition>;
template <>
auto catalog_size<recipe_definition>() noexcept -> size_t;
auto recipe_definition_of(recipe_kind kind) -> const recipe_definition&;
// The item a recipe stack takes or gives: its item, or the item holding its part assembled.
auto recipe_stack_item(const recipe_stack& stack) -> item_kind;
