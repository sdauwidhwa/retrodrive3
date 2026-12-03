#pragma once
#include "gameplay/structure.hpp"

using vessel_id                       = uint64_t;
inline constexpr size_t k_max_vessels = 64;

// Wire/gameplay values, never Jolt IDs or client render handles.
struct vessel_state {
    vessel_id                                    id{};
    uint64_t                                     owner{};
    glm::dvec3                                   position{};
    glm::quat                                    rotation{1, 0, 0, 0};
    glm::vec3                                    linear_velocity{}, angular_velocity{};
    uint32_t                                     layout_revision{};
    std::shared_ptr<const structure_rigid_group> group; // Resolved from the reliable layout before presentation.
};
struct vessel_snapshot {
    uint64_t                  tick{};
    double                    time{};
    std::vector<vessel_state> vessels; // Complete membership, sorted by server ID; absence means despawn.
};
constexpr auto serial_skip(const vessel_state*) { return std::array<std::string_view, 1>{"group"}; }
auto           valid_vessel_snapshot(const vessel_snapshot& value) noexcept -> bool;
inline auto    serial_valid(const vessel_snapshot& value) noexcept -> bool { return valid_vessel_snapshot(value); }
auto interpolate_vessels(const vessel_snapshot& previous, const vessel_snapshot& next, double time) -> std::vector<vessel_state>;
