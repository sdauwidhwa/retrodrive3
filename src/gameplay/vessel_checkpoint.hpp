#pragma once

#include "gameplay/player_identity.hpp"
#include "gameplay/vessel.hpp"

struct saved_vessel {
    vessel_id             id{};
    uint64_t              owner{};
    owner_key             credential{};
    glm::dvec3            position{};
    glm::quat             rotation{1, 0, 0, 0};
    glm::vec3             linear_velocity{}, angular_velocity{};
    structure_rigid_group group;
};

struct saved_character_walker {
    character_walker_id             id{};
    uint64_t                        owner{};
    owner_key                       credential{};
    glm::dvec3                      position{};
    glm::vec3                       linear_velocity{};
    glm::quat                       reference{1, 0, 0, 0};
    float                           yaw{}, pitch{};
    std::vector<inventory_instance> inventories;
    uint64_t                        station_vessel{};
    uint32_t                        station_part{};
};

struct saved_cargo_crate {
    cargo_crate_id                  id{};
    glm::dvec3                      position{};
    glm::quat                       rotation{1, 0, 0, 0};
    glm::vec3                       linear_velocity{}, angular_velocity{};
    std::vector<inventory_instance> inventories;
};

struct vessel_checkpoint {
    uint64_t                            tick{}, next_vessel{1}, next_player{1}, next_character_walker{1}, next_cargo_crate{1}, next_item{1};
    glm::dvec3                          physics_origin{}, physics_velocity{};
    std::vector<saved_vessel>           vessels;
    std::vector<saved_character_walker> character_walkers;
    std::vector<saved_cargo_crate>      cargo_crates;
};
inline auto serial_valid(const vessel_checkpoint& value) noexcept -> bool {
    return value.vessels.size() <= k_max_vessels && value.character_walkers.size() <= k_max_character_walkers && value.cargo_crates.size() <= k_max_cargo_crates;
}
