#pragma once
#include "gameplay/carry_model.hpp"
#include "gameplay/player_game_control_mode.hpp"
#include "gameplay/terrain.hpp"
#include "gameplay/vessel_checkpoint.hpp"
#include "gameplay/world_engine_settings.hpp"
#include "gameplay/world_game_rules.hpp"
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

inline constexpr uint64_t k_default_world_seed{0xC0FFEE1234ULL};

// Chosen when a world is created. The seed and carry model stay; the allowed modes, the engine settings other than the tick rate, the
// rules and the name may change whenever the world is loaded.
struct world_options {
    uint64_t                         seed{k_default_world_seed};
    carry_model                      carry{};
    player_game_control_mode_allowed allowed_control_modes;
    std::string                      name; // UTF-8; may be empty.
    world_engine_settings            engine;
    world_game_rules                 rules;
};

// The complete persistent world: its options, terrain edits and the simulation state.
// A checkpoint loads only in the exact build that wrote it (build_identity::id). Baked terrain is
// in a separate file named by its checksum, terrain_volumes_file_name(terrain_volumes); zero when
// nothing is baked.
struct world_checkpoint {
    world_options                             options;
    std::vector<terrain_system::terrain_edit> edits;
    terrain_system::terrain_edit_id           next_edit_id{1};
    uint64_t                                  terrain_volumes{};
    vessel_checkpoint                         simulation;
};
// Written ahead of the checkpoint, so listing saves needs no game data. A game loading the
// checkpoint first loads its data patches.
struct world_checkpoint_header {
    std::vector<std::string> data_patches;
    uint64_t                 game_content{}; // compiled_game_content::hash
    world_options            options;
    uint64_t                 tick{};
    uint64_t                 vessels{}, character_walkers{}, cargo_crates{};
};
// An intact checkpoint (valid checksum) written by a different build or with different game data.
struct checkpoint_build_mismatch : std::runtime_error {
    using std::runtime_error::runtime_error;
};
auto read_world_checkpoint_header(const std::filesystem::path& path) -> world_checkpoint_header;
// The active game data must be the checkpoint's.
auto read_world_checkpoint(const std::filesystem::path& path) -> world_checkpoint;
auto write_world_checkpoint(const std::filesystem::path& path, const world_checkpoint& checkpoint) -> void;
auto terrain_volumes_file_name(uint64_t checksum) -> std::string;
// Writes the volumes beside the checkpoint unless that file exists, and returns its checksum.
auto write_terrain_volumes(const std::filesystem::path& directory, const terrain_system::terrain_volumes& volumes) -> uint64_t;
auto read_terrain_volumes(const std::filesystem::path& directory, uint64_t checksum) -> terrain_system::terrain_volumes;
