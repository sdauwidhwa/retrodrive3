#pragma once
#include "gameplay/cargo_crate.hpp"
#include "gameplay/character_walker.hpp"
#include "gameplay/group_sim.hpp"
#include "gameplay/structure.hpp"

using vessel_id                          = uint64_t;
inline constexpr size_t k_max_vessels    = 64;
// Every actor may stand alone in its own group.
inline constexpr size_t k_max_groups_sim = k_max_vessels + k_max_character_walkers + k_max_cargo_crates;

// Wire/gameplay values, never Jolt IDs or client render handles.
struct vessel_state {
    vessel_id                                    id{};
    uint64_t                                     owner{};
    glm::dvec3                                   position{};
    glm::quat                                    rotation{1, 0, 0, 0};
    glm::vec3                                    linear_velocity{}, angular_velocity{};
    uint32_t                                     layout_revision{};
    std::shared_ptr<const structure_rigid_group> group; // Resolved from the reliable layout before presentation.
    group_sim_tick_id                            group_sim_tick{};
    group_sim_physics_id                         group_sim_physics{};
    vessel_id                                    carrier{};
};
struct vessel_snapshot {
    uint64_t                             tick{};             // Head tick_game.
    std::vector<group_sim_tick_state>    groups_sim_tick;    // Sorted by ID.
    std::vector<group_sim_physics_state> groups_sim_physics; // Sorted by ID.
    std::vector<vessel_state>            vessels;            // Complete membership, sorted by server ID; absence means despawn.
    std::vector<character_walker_state>  character_walkers;  // Same rules as vessels.
    std::vector<cargo_crate_state>       cargo_crates;       // Same rules as vessels.
};
constexpr auto serial_skip(const vessel_state*) { return std::array<std::string_view, 1>{"group"}; }
auto           valid_vessel_snapshot(const vessel_snapshot& value) noexcept -> bool;
inline auto    serial_valid(const vessel_snapshot& value) noexcept -> bool { return valid_vessel_snapshot(value); }
auto           interpolate_vessels(const vessel_snapshot& previous, const vessel_snapshot& next, double time) -> std::vector<vessel_state>;
// Places carried walkers on their carriers as given in vessels, which callers interpolate first.
auto           interpolate_character_walkers(const vessel_snapshot& previous, const vessel_snapshot& next, double time, std::span<const vessel_state> vessels)
    -> std::vector<character_walker_state>;
auto interpolate_cargo_crates(const vessel_snapshot& previous, const vessel_snapshot& next, double time, std::span<const vessel_state> vessels) -> std::vector<cargo_crate_state>;
