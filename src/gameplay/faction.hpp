#pragma once
#include <cstdint>
#include <glm/ext/quaternion_float.hpp>
#include <glm/ext/vector_double3.hpp>
#include <glm/ext/vector_float3.hpp>
#include <string>
#include <utility>
#include <vector>

using player_id  = uint64_t;
using faction_id = uint64_t;

// NPC factions take the IDs from 1 up, in the order generated from the seed; player factions are
// allocated from k_first_player_faction, so the two never meet.
inline constexpr faction_id k_first_player_faction = 64;

// What a faction thinks of another. One-sided: each faction sets its own.
enum class faction_stance : uint8_t { neutral,
                                      allied,
                                      hostile,
                                      count };
struct faction_stance_toward {
    faction_id     faction{};
    faction_stance stance{};
};
struct faction_state {
    faction_id                         id{};
    std::string                        name;
    bool                               wz_npc{};
    std::vector<faction_stance_toward> stances; // Sorted by faction; absent means neutral.
};
struct faction_player {
    player_id   id{};
    std::string profile;
    faction_id  faction{};
    bool        wz_connected{};
};
struct faction_invitation {
    faction_id faction{};
    player_id  player{};
    auto       operator<=>(const faction_invitation&) const = default;
};
// Who is in which faction and how factions regard each other, as the authority last published it.
struct faction_roster {
    uint64_t                        revision{};
    std::vector<faction_state>      factions; // Sorted by ID.
    std::vector<faction_player>     players;  // Sorted by ID.
    std::vector<faction_invitation> invitations;
};
auto serial_valid(const faction_roster& value) noexcept -> bool;

auto stance_toward(const faction_state& from, faction_id to) -> faction_stance;
auto find_faction(const faction_roster& roster, faction_id id) -> const faction_state*;
auto find_faction_player(const faction_roster& roster, player_id id) -> const faction_player*;
auto faction_name(const faction_roster& roster, faction_id id) -> std::string;
auto faction_stance_name(faction_stance stance) -> std::string_view;

// Stand-in for NPC faction buildings until static buildings exist: one slab per NPC faction, on the
// ground nearest the world origin. Not saved; it follows from the seed.
struct faction_monolith {
    faction_id faction{};
    glm::dvec3 center{};
    glm::quat  rotation{1, 0, 0, 0}; // Local +Y up, against gravity.
};
inline constexpr glm::vec3 k_faction_monolith_half_extent{1.5f, 6.0f, 0.5f};

auto                    generate_npc_factions(uint64_t seed) -> std::vector<faction_state>;
// Factions whose site found no surface have no monolith.
auto                    generate_faction_monoliths(uint64_t seed) -> std::vector<faction_monolith>;
// Where characters appear without the debug free camera: standing on the ground the monoliths stand
// on, or at the world origin if there is none.
inline constexpr double k_world_spawn_height = 1.5;
auto                    generate_world_spawn(uint64_t seed) -> glm::dvec3;
