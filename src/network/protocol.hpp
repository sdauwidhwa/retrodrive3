#pragma once
#include "gameplay/game_commands.hpp"
#include "network/tcp.hpp"
#include <string>
#include <variant>

namespace net {
inline constexpr uint32_t protocol_version = 2;
struct hello {
    std::string build;
    uint32_t    cells{};
    uint32_t    protocol{protocol_version};
};
struct welcome {
    player_id player{};
    uint64_t  seed{};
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
using message = std::variant<hello, welcome, ready, rejected, terrain_system::authoritative_region, chunk_request, terrain_system::authoritative_chunk, command_request, receipt, command_result, ship_snapshot>;
auto encode(const message& value) -> packet;
auto decode(std::span<const uint8_t> bytes) -> message;
auto valid_chunk_id(terrain_system::chunk_id id) noexcept -> bool;
auto valid_region(const terrain_system::authoritative_region& region) noexcept -> bool;
}
