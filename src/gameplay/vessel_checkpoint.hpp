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

struct vessel_checkpoint {
    uint64_t                  tick{}, next_vessel{1}, next_player{1};
    double                    time{};
    glm::dvec3                physics_origin{};
    std::vector<saved_vessel> vessels;
};
inline auto serial_valid(const vessel_checkpoint& value) noexcept -> bool { return value.vessels.size() <= k_max_vessels; }
