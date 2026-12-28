#pragma once
#include "gameplay/group_sim.hpp"
#include "gameplay/inventory.hpp"
#include <glm/ext/quaternion_float.hpp>
#include <glm/ext/vector_float3.hpp>

using character_walker_id = uint64_t;

inline constexpr float k_character_walker_radius        = 0.35f;
inline constexpr float k_character_walker_cylinder_half = 0.55f; // Total height 1.8 m.
inline constexpr float k_character_walker_eye_height    = 0.65f; // Above the capsule centre.

// Wire view. A carried walker's pose is relative to its carrier body's frame, so clients compose it
// with the body's interpolated pose instead of interpolating two fast objects.
struct character_walker_state {
    character_walker_id                                    id{};
    uint64_t                                               faction{};
    uint64_t                                               player{};       // The player playing it; 0 for a faction character.
    uint64_t                                               carrier{};      // Vessel ID, 0 when free.
    uint32_t                                               carrier_body{}; // Of the carrier vessel's bodies.
    glm::dvec3                                             position{};
    glm::vec3                                              linear_velocity{};
    glm::vec3                                              carrier_position{};
    glm::quat                                              reference{1, 0, 0, 0}; // World rotation of the frame look and stance refer to.
    glm::quat                                              look{1, 0, 0, 0};
    glm::quat                                              stance{1, 0, 0, 0};    // The body; see stance_from_look.
    glm::vec3                                              gravity{};             // Felt, in the reference frame.
    uint32_t                                               reference_epoch{};     // Changes when look is re-expressed in a new frame.
    bool                                                   grounded{};
    group_sim_tick_id                                      group_sim_tick{};
    group_sim_physics_id                                   group_sim_physics{};
    uint32_t                                               inventory_revision{};
    uint64_t                                               seat_vessel{}; // The seat the character is on, if any.
    uint32_t                                               seat_part{};
    uint16_t                                               seat_index{};
    std::vector<character_action_state_entry>              action_states;
    // Resolved from the reliable inventory message before presentation.
    std::shared_ptr<const std::vector<inventory_instance>> inventories;
};
constexpr auto serial_skip(const character_walker_state*) { return std::array<std::string_view, 1>{"inventories"}; }
