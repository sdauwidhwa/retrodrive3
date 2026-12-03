#pragma once
#include "gameplay/terrain.hpp"
#include "gameplay/vessel_checkpoint.hpp"
#include <filesystem>
#include <stdexcept>
#include <vector>

// The complete persistent world: terrain seed and edits plus the simulation state.
// A checkpoint loads only in the exact build that wrote it (build_identity::id).
struct world_checkpoint {
    uint64_t                                  seed{};
    std::vector<terrain_system::terrain_edit> edits;
    vessel_checkpoint                         simulation;
};
// An intact checkpoint (valid checksum) written by a different build.
struct checkpoint_build_mismatch : std::runtime_error {
    using std::runtime_error::runtime_error;
};
auto read_world_checkpoint(const std::filesystem::path& path) -> world_checkpoint;
auto write_world_checkpoint(const std::filesystem::path& path, const world_checkpoint& checkpoint) -> void;
