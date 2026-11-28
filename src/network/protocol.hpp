#pragma once
#include "gameplay/game_commands.hpp"
#include "gameplay/player_game_control_mode.hpp"
#include "gameplay/player_identity.hpp"
#include "network/tcp.hpp"
#include <string>
#include <variant>

namespace net {
inline constexpr uint32_t protocol_version = 5;
struct hello {
    std::string build;
    uint32_t    cells{};
    uint32_t    protocol{protocol_version};
    owner_key   credential{};
};
struct welcome {
    player_id                        player{};
    uint64_t                         seed{};
    player_game_control_mode_allowed allowed_control_modes;
};
struct ready {};
struct rejected {
    std::string reason;
};
struct chunk_request {
    terrain_system::chunk_id id;
};
struct receipt {
    uint64_t        sequence{};
    command_receipt value;
};
struct vessel_layout {
    vessel_id             vessel{};
    structure_rigid_group group;
};
using message = std::variant<hello, welcome, ready, rejected, terrain_system::authoritative_region, chunk_request, terrain_system::authoritative_chunk, command_request, receipt, command_result, vessel_snapshot, vessel_layout>;
auto encode(const message& value) -> packet;
auto decode(std::span<const uint8_t> bytes) -> message;
auto valid_chunk_id(terrain_system::chunk_id id) noexcept -> bool;
auto valid_region(const terrain_system::authoritative_region& region) noexcept -> bool;
}
