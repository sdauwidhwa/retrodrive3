#pragma once
#include "gameplay/group_sim.hpp"
#include "gameplay/inventory.hpp"
#include <glm/ext/quaternion_float.hpp>
#include <glm/ext/vector_float3.hpp>

using character_walker_id = uint64_t;

inline constexpr size_t k_max_character_walkers              = 64;
inline constexpr float  k_character_walker_radius            = 0.35f;
inline constexpr float  k_character_walker_cylinder_half     = 0.55f; // Total height 1.8 m.
inline constexpr float  k_character_walker_eye_height        = 0.65f; // Above the capsule centre.
inline constexpr float  k_character_walker_mass              = 80.0f;
inline constexpr float  k_character_walker_walk_speed        = 4.0f;
inline constexpr float  k_character_walker_walk_acceleration = 30.0f;
inline constexpr float  k_character_walker_jump_speed        = 4.5f;
inline constexpr float  k_character_walker_thrust_force      = 400.0f; // EVA backpack, newtons.
inline constexpr float  k_character_walker_station_reach     = 1.6f;   // Capsule centre to station handle.

// Wire view. A carried walker's pose is relative to its carrier's structure frame, so clients
// compose it with the carrier's interpolated pose instead of interpolating two fast objects.
struct character_walker_state {
    character_walker_id                                    id{};
    uint64_t                                               owner{};
    uint64_t                                               carrier{}; // Vessel ID, 0 when free.
    glm::dvec3                                             position{};
    glm::vec3                                              linear_velocity{};
    glm::vec3                                              carrier_position{};
    glm::quat                                              reference{1, 0, 0, 0}; // World rotation of the frame look and stance refer to.
    glm::quat                                              look{1, 0, 0, 0};
    glm::quat                                              stance{1, 0, 0, 0};    // The body; see stance_from_look.
    uint32_t                                               reference_epoch{};     // Changes when look is re-expressed in a new frame.
    bool                                                   grounded{};
    group_sim_tick_id                                      group_sim_tick{};
    group_sim_physics_id                                   group_sim_physics{};
    uint32_t                                               inventory_revision{};
    uint64_t                                               station_vessel{}; // The station the character is on, if any.
    uint32_t                                               station_part{};
    // Resolved from the reliable inventory message before presentation.
    std::shared_ptr<const std::vector<inventory_instance>> inventories;
};
constexpr auto serial_skip(const character_walker_state*) { return std::array<std::string_view, 1>{"inventories"}; }
