#pragma once

#include <cstdint>

// Each client chooses its active mode and keeps its vessel target locally.
enum class player_game_control_mode {
    fixed,
    spectator,
    build,
    pilot,
    walker
};

// The host sends these permissions to each player in the welcome message. Who may control what is
// decided by factions: a player controls its player characters and its faction's vessels.
struct player_game_control_mode_allowed {
    bool spectator{true};
    bool piloting{true};
};
