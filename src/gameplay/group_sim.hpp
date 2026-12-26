#pragma once
#include <cstdint>
#include <glm/ext/vector_double3.hpp>

// See docs/simulation.md. tick_game is the only unit of simulation time; its length is a world
// engine setting.

using group_sim_tick_id    = uint32_t;
using group_sim_physics_id = uint32_t;

// Carry: an actor whose reference point is inside a compartment follows the controlled motion of
// the compartment's body and feels its local gravity. Margins are in metres.
inline constexpr float k_vessel_group_margin     = 2.0f;  // Around a vessel's structure radius, for grouping.
inline constexpr float k_compartment_exit_margin = 0.5f;
inline constexpr float k_local_gravity           = 9.81f; // Along the compartment's local -Y.
inline constexpr float k_origin_velocity_slack   = 1.0f;  // m/s before the physics origin follows.
inline constexpr float k_origin_position_slack   = 256.0f;


// Wire views of the server's groups. Membership is recomputed, never saved.
struct group_sim_tick_state {
    group_sim_tick_id id{};
    uint64_t          tick{};
};
struct group_sim_physics_state {
    group_sim_physics_id id{};
    group_sim_tick_id    group_sim_tick{};
    glm::dvec3           origin_velocity{}; // Velocity of the physics origin, m/s.
};
