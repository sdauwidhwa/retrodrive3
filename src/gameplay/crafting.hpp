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

struct recipe_content {
    catalog_reference<mixture_component_definition> component;
    float                                           mass{};
};
constexpr auto game_data_notes(const recipe_content*) {
    return std::array{
        game_data_note{"mass", "kg", ""},
    };
}
struct recipe_stack {
    std::optional<catalog_reference<item_definition>>           item;
    std::optional<catalog_reference<structure_part_definition>> part;
    uint32_t                                                    count{1};
    std::optional<recipe_content>                               contains;
};
constexpr auto game_data_notes(const recipe_stack*) {
    return std::array{
        game_data_note{"item",     "", "Exactly one of item and part."                                                                                                                                          },
        game_data_note{"part",     "", "A fully assembled part, held in inventories as an item. A part with parameters can only be a recipe's single output, built in place, with counts for its smallest form."},
        game_data_note{"contains", "", "Inputs only: takes as many of the item as hold this mass of a component, whole ones, so richer ore takes fewer. The count is then 1."                                   },
    };
}
// What smelting leaves besides its outputs, in whole items, the rest being lost
// (docs/crafting.md#smelting-and-slag).
struct recipe_slag {
    catalog_reference<item_definition> rocky, metal;
};
constexpr auto game_data_notes(const recipe_slag*) {
    return std::array{
        game_data_note{"rocky", "", "An item ID, for the mass of slag components in the inputs."},
        game_data_note{"metal", "", "An item ID, for the metal the outputs do not hold."        },
    };
}
struct recipe_definition {
    std::string                                        id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string                                        editor_name;                 // Renamable; never referenced.
    std::string                                        engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string                                        name;
    catalog_reference<crafting_environment_definition> environment;
    float                                              work{};
    std::vector<recipe_stack>                          inputs, outputs;
    std::optional<recipe_slag>                         slag;
};
constexpr auto game_data_notes(const recipe_definition*) {
    return std::array{
        game_data_note{"work",    "J", "What a crafting machine's shaft does to run it; positive for the recipes of crafting machines, zero for the rest."                            },
        game_data_note{"inputs",  "",  "Taken from the character's inventories, then from storage within reach, or from the machine's staging. Container items cannot be crafted yet."},
        game_data_note{"outputs", "",  "Put in the same places, in the same order, or in the machine's output."                                                                       },
        game_data_note{"slag",    "",  "For smelting."                                                                                                                                },
    };
}
using recipe_kind = catalog_index<recipe_definition>;
template <>
auto catalog_size<recipe_definition>() noexcept -> size_t;
auto recipe_definition_of(recipe_kind kind) -> const recipe_definition&;
// The item a recipe stack takes or gives: its item, or the item holding its part assembled. Not for
// a part with parameters, which no item holds.
auto recipe_stack_item(const recipe_stack& stack) -> item_kind;
auto recipe_stack_name(const recipe_stack& stack) -> std::string_view;
// A recipe making a part with parameters runs only by building it in place.
auto wz_recipe_built_in_place(const recipe_definition& recipe) -> bool;
// Whether building the part in place can run the recipe: one of its outputs is the part's kind.
auto wz_recipe_builds(const recipe_definition& recipe, part_kind kind) -> bool;
// How many times its smallest form's mass a part with parameters weighs; 1 for other parts. Recipe
// inputs for building it in place grow by this, rounded up.
auto construction_scale(const structure_part& part) -> double;
auto construction_count(uint32_t count, double scale) -> uint32_t;
// What is still to take for an input: a count, or a mass of the component it must contain.
struct recipe_need {
    uint32_t count{};
    double   mass{};
    auto     met() const -> bool { return !count && mass <= k_component_mass_tolerance; }
};
auto recipe_need_of(const recipe_stack& input, double scale = 1) -> recipe_need;
// Takes toward the need, adding what it took to taken.
auto take_recipe_input(std::vector<inventory_instance>& inventories, const recipe_stack& input, recipe_need& need, std::vector<item_stack>& taken) -> void;
// The composition and qualities of something made from the items (docs/mixtures.md#qualities).
auto blended_material(std::span<const item_stack> taken, material_use use) -> item_material;
// The outputs that are items, then the slag, made from the items taken. Container items come
// without IDs.
auto recipe_makes(const recipe_definition& recipe, std::span<const item_stack> taken) -> std::vector<item_stack>;

enum class machine_run : uint8_t { done,
                                   missing_inputs,
                                   output_full,
                                   count };
// Runs the recipe once on the inventories of a crafting machine part, which are left changed only
// when it is done. Container items made take their IDs from next_item.
auto run_machine_recipe(const recipe_definition& recipe, part_kind machine, std::vector<inventory_instance>& inventories, item_id& next_item) -> machine_run;
// A crafting machine's chosen recipe and the work done on its next run.
struct crafting_machine_state {
    structure_part_id part{};
    recipe_kind       recipe{};
    float             work{}; // Joules.
    auto              operator==(const crafting_machine_state&) const -> bool = default;
};
inline auto serial_valid(const crafting_machine_state& value) -> bool { return std::isfinite(value.work) && value.work >= 0; }
// Whether the state's part is in the layout and runs its recipe.
auto        valid_crafting_machine(const structure_layout& layout, const crafting_machine_state& state) -> bool;
