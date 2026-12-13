#pragma once
#include "gameplay/group_sim.hpp"
#include "gameplay/inventory.hpp"
#include <glm/ext/quaternion_float.hpp>
#include <glm/ext/vector_float3.hpp>

using cargo_crate_id = uint64_t;

// A loose box nobody owns. Carried like a vessel, but never a carrier.
inline constexpr size_t k_max_cargo_crates        = 64;
inline constexpr float  k_cargo_crate_half_extent = 0.4f;
inline constexpr float  k_cargo_crate_mass        = 60.0f;
inline constexpr float  k_cargo_crate_spawn_reach = 2.5f; // Ahead of the camera.

// Wire view. A carried crate's pose is relative to its carrier's structure frame, like a walker's.
struct cargo_crate_state {
    cargo_crate_id                                         id{};
    uint64_t                                               carrier{}; // Vessel ID, 0 when free.
    glm::dvec3                                             position{};
    glm::quat                                              rotation{1, 0, 0, 0};
    glm::vec3                                              linear_velocity{}, angular_velocity{};
    glm::vec3                                              carrier_position{};
    glm::quat                                              carrier_rotation{1, 0, 0, 0};
    group_sim_tick_id                                      group_sim_tick{};
    group_sim_physics_id                                   group_sim_physics{};
    uint32_t                                               inventory_revision{};
    // Resolved from the reliable inventory message before presentation.
    std::shared_ptr<const std::vector<inventory_instance>> inventories;
};
constexpr auto serial_skip(const cargo_crate_state*) { return std::array<std::string_view, 1>{"inventories"}; }
