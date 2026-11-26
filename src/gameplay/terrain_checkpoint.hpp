#pragma once
#include "gameplay/terrain.hpp"
#include "gameplay/vessel_checkpoint.hpp"
#include <filesystem>

namespace terrain_system {
inline constexpr uint32_t k_checkpoint_format_version = 2;
struct terrain_checkpoint {
    uint64_t                  seed{};
    std::vector<terrain_edit> edits;
    vessel_checkpoint         simulation;
};
// Canonical little-endian records for the exact, platform-independent game build ID.
auto read_terrain_checkpoint(const std::filesystem::path& path) -> terrain_checkpoint;
auto write_terrain_checkpoint(const std::filesystem::path& path, uint64_t seed, std::span<const terrain_edit> edits, const vessel_checkpoint& simulation = {}) -> void;
}
