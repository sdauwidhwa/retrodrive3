#pragma once
#include <cstdint>
#include <glm/ext/vector_double3.hpp>

// See docs/simulation.md. tick_game is the only unit of simulation time.
inline constexpr uint64_t k_tick_game_per_second = 60;
inline constexpr float    k_tick_game_seconds    = 1.0f / k_tick_game_per_second;
constexpr auto            tick_game_to_seconds(uint64_t tick) -> double { return static_cast<double>(tick) / k_tick_game_per_second; }

using group_sim_tick_id    = uint32_t;
using group_sim_physics_id = uint32_t;

// Carry: an actor whose reference point is inside a vessel's influence follows that vessel's
// controlled motion and feels its local gravity. Margins are in metres.
inline constexpr float k_influence_margin      = 2.0f;
inline constexpr float k_influence_exit_margin = 1.0f;
inline constexpr float k_local_gravity         = 9.81f; // Along the vessel's local -Y.
inline constexpr float k_origin_velocity_slack = 1.0f;  // m/s before the physics origin follows.
inline constexpr float k_origin_position_slack = 256.0f;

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
