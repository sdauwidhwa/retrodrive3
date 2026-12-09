#pragma once

#include <cstdint>

// Each client chooses its active mode and keeps its vessel target locally.
enum class player_game_control_mode {
    fixed,
    spectator,
    build,
    pilot,
    rts,
    walker
};

// The host sends these permissions to each player in the welcome message.
struct player_game_control_mode_allowed {
    bool spectator{true};
    bool piloting{true};
    bool rts{true};

    auto may_pilot(std::uint64_t player, std::uint64_t owner) const -> bool {
        return piloting && player != 0 && player == owner;
    }
};
