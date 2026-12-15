#pragma once
#include "gameplay/carry_model.hpp"
#include "gameplay/player_game_control_mode.hpp"
#include "gameplay/terrain.hpp"
#include "gameplay/vessel_checkpoint.hpp"
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

inline constexpr uint64_t k_default_world_seed{0xC0FFEE1234ULL};

// Chosen when a world is created. The seed and carry model stay; the allowed modes and the name
// may change whenever the world is loaded.
struct world_options {
    uint64_t                         seed{k_default_world_seed};
    carry_model                      carry{};
    player_game_control_mode_allowed allowed_control_modes;
    std::string                      name; // UTF-8; may be empty.
};

// The complete persistent world: its options, terrain edits and the simulation state.
// A checkpoint loads only in the exact build that wrote it (build_identity::id).
struct world_checkpoint {
    world_options                             options;
    std::vector<terrain_system::terrain_edit> edits;
    vessel_checkpoint                         simulation;
};
// An intact checkpoint (valid checksum) written by a different build.
struct checkpoint_build_mismatch : std::runtime_error {
    using std::runtime_error::runtime_error;
};
auto read_world_checkpoint(const std::filesystem::path& path) -> world_checkpoint;
auto write_world_checkpoint(const std::filesystem::path& path, const world_checkpoint& checkpoint) -> void;
