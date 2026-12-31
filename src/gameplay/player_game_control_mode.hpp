#pragma once

#include <cstdint>

// Each client chooses its active mode locally: a fixed view, the debug free camera, or one of its
// characters.
enum class player_game_control_mode {
    fixed,
    spectator,
    walker
};

// The host sends these permissions to each player in the welcome message. Who may control what is
// decided by factions: a player controls its player characters and its faction's vessels.
// The debug free camera, for testing, also builds without a character in reach, creates vessels,
// characters and items where the camera is, and digs and fills terrain.
struct player_game_control_mode_allowed {
    bool wz_debug_free_camera{};
    bool piloting{true};
};
