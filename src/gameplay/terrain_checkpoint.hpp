#pragma once
#include "gameplay/terrain.hpp"
#include <filesystem>

namespace terrain_system {
inline constexpr uint32_t k_checkpoint_format_version = 1;
struct terrain_checkpoint {
    uint64_t                  seed{};
    std::vector<terrain_edit> edits;
    bool                      legacy{};
};
// Independent on-disk codec. Reads legacy protocol-1/2 CSG saves without requiring their build ID.
auto read_terrain_checkpoint(const std::filesystem::path& path) -> terrain_checkpoint;
auto write_terrain_checkpoint(const std::filesystem::path& path, uint64_t seed, std::span<const terrain_edit> edits) -> void;
}
