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
// Fills position/normal/tangent/texcoord0/color — texcoord0 left at zero (terrain has no
// meaningful UVs yet, the material it's uploaded with has no textures to sample). Color is set per
// vertex from a majority vote of its cell's solid corners' terrain_material (see
// graphics_asset_manager.cpp, which reads this channel instead of assuming white) — unless
// `color_by_lod` is true, in which case every vertex instead gets one flat color for the whole
// chunk keyed by chunk.lod (a debug visualization, see world_chunk_stream.hpp's recolor()). This
// never changes geometry, only which color table build_vertices() consults, so recoloring an
// already-generated chunk never needs to re-run generate(). voxel_size is always chunk.voxel_size()
// — not a separate parameter, so a caller can't pass one inconsistent with chunk.lod. Returns an
// empty mesh (zero vertices) if the chunk has no sign change anywhere (all-solid or all-air).
auto extract_surface_nets_mesh(const world_chunk& chunk, bool color_by_lod = false) -> cpu_mesh;
