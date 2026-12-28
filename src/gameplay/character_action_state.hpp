#pragma once
#include "gameplay/catalog_index.hpp"
#include "gameplay/game_data_note.hpp"
#include "pch.hpp"
#include <span>
#include <variant>

// See docs/character_action_state_machine.md.

struct character_action_state_definition;
using character_action_state = catalog_index<character_action_state_definition>;
template <>
auto catalog_size<character_action_state_definition>() noexcept -> size_t;

inline constexpr int k_character_action_state_depth = 16;

struct action_condition_grounded {
    bool wz_grounded{true};
};
struct action_condition_on_station {};
struct action_condition_extraction_requested {};
constexpr auto game_data_notes(const action_condition_grounded*) {
    return std::array{
        game_data_note{"wz_grounded", "", "Off: holds while the character stands on nothing."},
    };
}
constexpr auto serial_tag(const action_condition_grounded*) -> std::string_view { return "grounded"; }
constexpr auto serial_tag(const action_condition_on_station*) -> std::string_view { return "on_station"; }
constexpr auto serial_tag(const action_condition_extraction_requested*) -> std::string_view { return "extraction_requested"; }
using character_action_condition = std::variant<action_condition_grounded, action_condition_on_station, action_condition_extraction_requested>;

struct action_behaviour_walk {};
struct action_behaviour_backpack {};
struct action_behaviour_operate_station {};
struct action_behaviour_extract {};
constexpr auto serial_tag(const action_behaviour_walk*) -> std::string_view { return "walk"; }
constexpr auto serial_tag(const action_behaviour_backpack*) -> std::string_view { return "backpack"; }
constexpr auto serial_tag(const action_behaviour_operate_station*) -> std::string_view { return "operate_station"; }
constexpr auto serial_tag(const action_behaviour_extract*) -> std::string_view { return "extract"; }
using character_action_behaviour = std::variant<action_behaviour_walk, action_behaviour_backpack, action_behaviour_operate_station, action_behaviour_extract>;

struct character_action_state_definition {
    std::string                                                         id;                          // "<data patch>:<number>", permanent (docs/game_data.md#record-ids).
    std::string                                                         editor_name;                 // Renamable; never referenced.
    std::string                                                         engine_hardcoded_referenced; // Empty unless engine code names the record by ID; then says where and why (docs/game_data.md#engine-references).
    std::string                                                         name;
    std::optional<catalog_reference<character_action_state_definition>> parent;
    bool                                                                wz_parallel{};
    int32_t                                                             priority{};
    std::vector<character_action_condition>                             conditions;
    std::vector<character_action_behaviour>                             behaviours;
};
constexpr auto game_data_notes(const character_action_state_definition*) {
    return std::array{
        game_data_note{"parent",      "", "The state this one is part of; none for a root, which an actor's walker names."                  },
        game_data_note{"wz_parallel", "", "Its children are regions, all active at once; otherwise at most one child is active."            },
        game_data_note{"priority",    "", "Replaces an active sibling of lower priority once its conditions hold; ties keep the active one."},
        game_data_note{"conditions",  "", "All must hold while it is active. Children of a parallel state take none."                       },
        game_data_note{"behaviours",  "", "What the engine does while it is active."                                                        },
    };
}

// What conditions test, gathered by the simulation for one character each tick.
struct character_action_context {
    bool wz_grounded{};
    bool wz_on_station{};
    bool wz_extraction_requested{};
};

// A character's active states are kept parents before children.
struct character_action_state_entry {
    character_action_state state;
    uint64_t               tick_entered{};
    auto                   operator==(const character_action_state_entry&) const -> bool = default;
};

using character_action_behaviour_set = uint32_t;
template <class Behaviour, size_t index = 0>
constexpr auto character_action_behaviour_bit() -> character_action_behaviour_set {
    if constexpr (std::is_same_v<Behaviour, std::variant_alternative_t<index, character_action_behaviour>>)
        return 1u << index;
    else
        return character_action_behaviour_bit<Behaviour, index + 1>();
}

// Each state's children in the order the machine tries them: higher priority first, then catalog order.
auto character_action_state_children(std::span<const character_action_state_definition> states) -> std::vector<std::vector<character_action_state>>;
// Refuses loops and conditions on regions; parents must be resolved.
auto check_character_action_state_catalog(std::span<const character_action_state_definition> states) -> void;
auto step_character_action_states(std::vector<character_action_state_entry>& active, character_action_state root, const character_action_context& context, uint64_t tick) -> void;
auto character_action_behaviours(std::span<const character_action_state_entry> active) -> character_action_behaviour_set;
// Active states without an active child, in tree order.
auto character_action_state_leaves(std::span<const character_action_state_entry> active) -> std::vector<character_action_state>;
