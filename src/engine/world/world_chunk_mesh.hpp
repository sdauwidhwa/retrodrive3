#pragma once

#include "engine/graphics/cpu/mesh.hpp"

struct world_chunk;

// Surface Nets mesh extraction from a world_chunk's density field — see docs/main.md's Terrain
// section for why Surface Nets rather than full Dual Contouring (no per-cell QEF solve; the
// design doc's own accepted simpler fallback). Pure CPU, no Vulkan/renderer dependency, matching
// world_chunk.hpp itself — depends on cpu_mesh (engine/graphics/cpu) only for its generic,
// pipeline-agnostic vertex channels, the same cross-folder dependency gameplay/game_state.cpp
// already has on it.
//
// Fills position/normal/tangent/texcoord0 only (texcoord0 left at zero — terrain has no
// meaningful UVs yet, the material it's uploaded with has no textures to sample). Returns an
// empty mesh (zero vertices) if the chunk has no sign change anywhere (all-solid or all-air).
auto extract_surface_nets_mesh(const world_chunk& chunk, float voxel_size) -> cpu_mesh;
