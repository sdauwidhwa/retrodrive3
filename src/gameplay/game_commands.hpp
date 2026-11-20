#pragma once

#include "gameplay/ship.hpp"
#include "gameplay/terrain.hpp"
#include <variant>

// Network-visible identities are allocated by the server. Request sequences belong to a client
// connection and prevent duplicate/reordered execution; they are not object or command identities.
using player_id         = uint64_t;
using server_command_id = uint64_t;

struct terraform_command {
    glm::dvec3                          center{0};
    double                              radius{};
    terrain_system::terraform_operation operation{terrain_system::terraform_operation::add_solid};
    uint8_t                             material{};
};
struct extract_terrain_command {
    glm::dvec3 center{0};
    double     radius{};
    uint32_t   samples_per_axis{24};
};
struct spawn_ship_command {
    glm::dvec3 position{};
};
struct despawn_ship_command {
    ship_id ship{};
};
struct control_ship_command {
    ship_id   ship{};
    glm::vec3 thrust{}, torque{}; // Normalized axes in ship-local coordinates; forward is -Z.
};
using game_command = std::variant<terraform_command, extract_terrain_command, spawn_ship_command, despawn_ship_command, control_ship_command>;
struct command_request {
    uint64_t     sequence{};
    game_command payload;
};
enum class command_status { queued,
                            applied,
                            unknown_player,
                            invalid_sequence,
                            invalid_payload,
                            queue_full,
                            session_closed,
                            unknown_ship,
                            not_owner,
                            ship_limit };
struct command_receipt {
    command_status    status;
    server_command_id id{};
};
struct command_result {
    server_command_id                                        id;
    player_id                                                player;
    uint64_t                                                 request_sequence;
    uint64_t                                                 tick;
    command_status                                           status;
    terrain_system::terrain_edit_id                          edit{};
    std::optional<terrain_system::terrain_extraction_result> extraction;
    ship_id                                                  ship{};
};
