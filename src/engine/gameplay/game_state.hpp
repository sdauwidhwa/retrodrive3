#pragma once

#include "engine/graphics/render_scene.hpp"
#include "engine/scene/game_object.hpp"
#include "engine/world/world_chunk.hpp"
#include "engine/world/world_chunk_stream.hpp"

#include <array>
#include <cstdint>
#include <filesystem>

// Forward-declared rather than included in full: game_state.hpp only needs reference parameters
// to these, never a complete type as a member — keeps this header's compile-time coupling to
// rendering/UI/windowing down, matching this codebase's existing forward-declaration discipline
// (e.g. input_state.hpp's `struct GLFWwindow;`). game_state.cpp, which actually calls methods on
// them, includes the real headers.
class renderer;
class rendered_window;
class dom_tree;
class dom_render;
class thread_pool;
struct client_state;

// What camera behavior game_state currently allows — the policy half of the camera split (see
// docs/main.md's "## Multiplayer" section for the general principle this follows): game_state
// dictates what's allowed, client_state (engine/gameplay/client_state.hpp) holds the actual
// navigated viewpoint. Only free_fly is functional today; fixed exists so future gameplay
// (piloting a ship, a cutscene) has a real lever to take navigation away from the client without
// game_state needing to know anything about how navigation itself works.
enum class camera_mode : std::uint8_t { fixed, free_fly };

struct camera_policy {
    camera_mode mode{camera_mode::free_fly};
};

// A chunk's position within *one LOD level's* grid (see game_state::terrain_slots) — maps to a
// world-space origin via `coord * world_chunk_lod_extent(that_level's_lod)`. Reassigned every
// frame to stay centered on the camera (see render_tick) — a slot's coord is not stable identity,
// just "whichever tile this reusable stream/render-object pair currently shows." Full 3D (x/y/z),
// not just x/z: the world itself is a true 3D density field (docs/main.md's Terrain section — caves,
// overhangs, floating structures), so the resident chunk grid has to extend vertically around the
// camera the same way it does horizontally, not just tile one horizontal plane at the camera's
// altitude.
struct world_chunk_coord {
    std::int32_t x{0};
    std::int32_t y{0};
    std::int32_t z{0};

    friend auto operator==(const world_chunk_coord&, const world_chunk_coord&) -> bool = default;
};

// One tile of one LOD level's grid (game_state::terrain_slots[lod]) — its own independent
// generation stream and the render object currently showing whatever that stream last produced.
// A slot's LOD is fixed for its whole lifetime (it's just "the Nth tile of level lod"'s reusable
// slot) — only its coord (which tile of that level it currently shows) changes frame to frame.
struct terrain_slot {
    world_chunk_coord  coord;
    world_chunk_stream stream;
    handle_game_object object;
};

// Each LOD level gets its own (2*k_terrain_grid_radius + 1)^3 grid, independently centered on
// wherever the camera currently is *in that level's own extent units* (see render_tick) — a full
// cube (same radius on all 3 axes — the world is fully 3D, see world_chunk_coord's own comment, so
// the resident grid has to be a volume around the camera, not a plane at the camera's altitude), at
// each of the 3 levels, all rendered simultaneously (that's the point of having 3
// levels: near = fine detail, far = coarse, visible at once, not one level for the whole visible
// volume). Since coarser levels are physically 8x bigger per step (see world_chunk_lod_extent) but
// use the same tile *count* here, each level's grid covers roughly 8x the volume of the next finer
// one — the levels nest rather than tile a shared volume edge-to-edge, so near the camera you'll
// see all 3 levels' meshes overlapping/nested inside each other (no hole-punching to trim the
// coarse levels down to just their non-overlapping shell yet — see docs/main.md's existing note on
// cross-chunk/cross-LOD seams). Each tile is its own generation stream, submitting to a shared
// thread_pool (see render_tick's `pool` parameter — owned by `application`, not here) rather than
// owning a dedicated thread — 3 * (2r+1)^3 tiles would mean that many OS threads otherwise, almost
// all idle at any moment.
//
// Kept at 1 (27 tiles/level, 81 total) rather than 2 (125/level, 375 total): every tile a slot's
// coord doesn't already hold gets a *real* generation request the instant it's assigned (see
// render_tick), and world_chunk::generate is genuinely expensive (up to 65^3 samples, several
// fractal-noise octaves each) — radius 2's 375-tile first load took several minutes to even start
// rendering anything in a debug build. This is a plain tuning knob, not a hard limit: raise it once
// generation itself is fast enough (a release build, cheaper noise, incremental/prioritized
// loading, ...) to afford a wider volume around the camera.
inline constexpr std::int32_t k_terrain_grid_radius{1};
inline constexpr std::size_t  k_terrain_grid_tile_count{
    (static_cast<std::size_t>(k_terrain_grid_radius) * 2 + 1) * (static_cast<std::size_t>(k_terrain_grid_radius) * 2 + 1) *
    (static_cast<std::size_t>(k_terrain_grid_radius) * 2 + 1)};
inline constexpr std::size_t k_terrain_lod_count{3};

// Everything a gameplay_tick reads/mutates: game_object_registry and the day-1 world data.
// render_scene stays a separate top-level object in app.cpp's run() — it's the rendering-side
// bridge, not gameplay state itself.
//
// game_state has zero knowledge of paths/files — create_new_game/load_game below are the only
// place that boundary is crossed, and even they only take a path as a parameter, never store one.
// On-disk save is deliberately not part of game state: loading authoritatively overwrites `world`
// in place (see world_chunk_io.hpp), there's never a separate "loaded save" object mirrored
// alongside it.
struct game_state {
    game_object_registry object_registry;
    world_chunk          world;
    // What camera behavior is currently allowed — not a viewpoint itself, see camera_policy above.
    // The actual navigated camera lives in client_state, never here.
    camera_policy camera;

    // One independent grid per LOD level (indexed by `static_cast<std::size_t>(world_chunk_lod)`),
    // each tiled around wherever the camera currently is at that level's own extent (see
    // k_terrain_grid_radius's comment and render_tick, which reassigns every slot's coord each
    // frame). std::array, not std::vector: world_chunk_stream owns a std::mutex and so can't be
    // moved, which rules out a vector (reallocation moves elements) unless every element were
    // heap-indirected — a fixed array sidesteps that cleanly for a grid whose size never changes.
    std::array<std::array<terrain_slot, k_terrain_grid_tile_count>, k_terrain_lod_count> terrain_slots;

    // Tracks whether the grid's meshes currently reflect client_state::wz_debug_color_by_lod, so
    // render_tick only pays for a recolor() pass on the frame that flag actually changes.
    bool terrain_color_by_lod_applied{false};

    // The one material every terrain chunk at every LOD uses (see world_chunk_stream::
    // completed_upload's own comment — real per-material color is per-vertex, baked into the mesh
    // itself, so this carrier material never needs to differ or change). Uploaded once in
    // initialize_game_state rather than per chunk: re-uploading an identical solid-color material
    // for every one of potentially hundreds of chunks was a real, measured source of per-chunk GPU
    // upload cost (3 separate 1x1 texture uploads, each its own image/memory allocation and
    // blocking command submission) for a texture that's always the same bytes.
    handle_primary_pbr_material terrain_material;
};

// Uploads the one shared terrain_material (see its own comment) — the only thing left to do
// up front now that terrain_slots' coordinates and mesh content are both assigned/generated fresh
// by render_tick rather than seeded here. Does not touch `state.world` at all — populating that is
// an explicit separate step (see create_new_game/load_game below) so callers control whether it's
// a fresh fill or a load.
auto initialize_game_state(game_state& state, renderer& engine) -> void;

// Fixed-rate simulation step: currently just the transform tree tick (no gameplay-tick-rate
// content exists yet — the physics/spawner stress test that used to live here was removed).
// Always called with fixed_dt equal to the caller's fixed gameplay-tick duration.
auto gameplay_tick(game_state& state, float fixed_dt) -> void;

// Runs once per rendered frame (variable rate) rather than once per gameplay tick (fixed rate):
// recenters each of the 3 LOD levels' grids on the camera (see k_terrain_grid_radius's comment —
// all 3 levels render simultaneously, nested, there's no single "current" level to pick), requests
// each slot's terrain from its stream and applies whatever finished generating since last frame
// (submitting generation work to `pool`, owned by `application` — see thread_pool's own lifetime
// note for why it must outlive every terrain_slot that submits to it), blends each object's
// transform toward its current gameplay-tick pose at fraction `alpha` of the tick still left in
// the caller's accumulator, submits the UI tree, then submits the 3D scene. Reads the camera to
// render from `client` (the true, navigated viewpoint), never from `state` — see camera_policy
// above.
auto render_tick(game_state&         state,
                 const client_state& client,
                 render_scene&       scene,
                 renderer&           engine,
                 thread_pool&        pool,
                 rendered_window&    window,
                 float               alpha,
                 const dom_tree&     ui_tree,
                 const dom_render&   ui_renderer) -> void;

// "New Game" round-trips through disk even for the fresh case (create then immediately load),
// rather than filling `state.world` directly in memory — this keeps exactly one code path
// (load_world_chunk) responsible for ever populating `world`, matching the save-boundary rule.
// Doesn't touch terrain_slots/rendering at all — the displayed terrain comes from render_tick's
// own per-slot requests, independent of world/save loading (see game_state's terrain_slots comment
// for why those two are separate for now).
auto create_new_game(const std::filesystem::path& save_dir, game_state& state) -> void;

// The one call site where loading overwrites `state.world` in place.
auto load_game(const std::filesystem::path& save_dir, game_state& state) -> void;
