#pragma once

#include "gameplay/deposit.hpp"
#include "gameplay/faction.hpp"
#include "gameplay/player_identity.hpp"
#include "gameplay/tree.hpp"
#include "gameplay/vessel.hpp"

// A group_sim_tick with its group_sim_physics frame, so a reload continues exactly.
struct saved_group_sim {
    group_sim_tick_id id{};
    glm::dvec3        origin{}, origin_velocity{};
};

struct saved_vessel {
    vessel_id                           id{};
    group_sim_tick_id                   group_sim{};
    faction_id                          faction{};
    glm::dvec3                          position{};
    glm::quat                           rotation{1, 0, 0, 0};
    glm::vec3                           linear_velocity{}, angular_velocity{};
    structure_layout                    layout;
    std::vector<vessel_body_state>      bodies;
    std::vector<vessel_hinge_state>     hinges;
    vessel_contents_list                inventories;
    vessel_commands                     commands;
    float                               gas_temperature{};
    vessel_shafts                       shafts;
    std::vector<crafting_machine_state> crafting_machines;
    std::vector<excavator_state>        excavators;
};

struct saved_character_walker {
    character_walker_id                       id{};
    group_sim_tick_id                         group_sim{};
    faction_id                                faction{};
    player_id                                 player{};
    glm::dvec3                                position{};
    glm::vec3                                 linear_velocity{};
    glm::quat                                 look{1, 0, 0, 0}; // World rotation.
    std::vector<inventory_instance>           inventories;
    uint64_t                                  seat_vessel{};
    uint32_t                                  seat_part{};
    uint16_t                                  seat_index{};
    std::vector<character_action_state_entry> action_states;
    std::optional<held_item>                  held_main_hand, held_off_hand;
    std::optional<extract_target>             extract;
};

struct saved_player {
    player_id       id{};
    player_identity identity;
    faction_id      faction{};
};
// Player factions only; NPC factions follow from the seed.
struct saved_faction {
    faction_id                         id{};
    std::string                        name;
    std::vector<faction_stance_toward> stances;
};

struct vessel_checkpoint {
    uint64_t                            tick{}, next_vessel{1}, next_player{1}, next_character_walker{1}, next_item{1};
    faction_id                          next_faction{k_first_player_faction};
    std::vector<saved_player>           players;
    std::vector<saved_faction>          factions;
    std::vector<faction_invitation>     faction_invitations;
    group_sim_tick_id                   next_group_sim{1};
    std::vector<saved_group_sim>        groups_sim;
    std::vector<saved_vessel>           vessels;
    std::vector<saved_character_walker> character_walkers;
    std::vector<deposit_state>          deposits; // Finite deposits something was taken from.
    std::vector<tree_state>             trees;    // Trees something was snapped off.
};
