#pragma once

#include "engine/graphics/render_scene.hpp"
#include "engine/physics/physics_world.hpp"
#include "engine/scene/game_object.hpp"
#include "engine/world/world_chunk.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <random>
#include <vector>

// Forward-declared rather than included in full: game_state.hpp only needs reference parameters
// to these, never a complete type as a member — keeps this header's compile-time coupling to
// rendering/UI/windowing down, matching this codebase's existing forward-declaration discipline
// (e.g. input_state.hpp's `struct GLFWwindow;`). game_state.cpp, which actually calls methods on
// them, includes the real headers.
class renderer;
class rendered_window;
class dom_tree;
class dom_render;
struct client_state;

struct spawned_entry {
    handle_game_object object;
    float              expire_time;
};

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

// Everything a gameplay_tick reads/mutates: game_object_registry, physics, the cylinder-rain
// stress test's own spawner bookkeeping, and the day-1 world data. render_scene stays a separate
// top-level object in app.cpp's run() (the same way physics_world/game_object_registry already
// are with each other) — it's the rendering-side bridge, not gameplay state itself.
//
// game_state has zero knowledge of paths/files — create_new_game/load_game below are the only
// place that boundary is crossed, and even they only take a path as a parameter, never store one.
// On-disk save is deliberately not part of game state: loading authoritatively overwrites `world`
// in place (see world_chunk_io.hpp), there's never a separate "loaded save" object mirrored
// alongside it.
struct game_state {
    // Declared before physics so C++'s reverse member-destruction order tears physics down first
    // — the opposite order would leave rigid bodies referencing an already-freed shape during
    // physics_world's own teardown.
    std::unique_ptr<btCollisionShape> cylinder_shape;
    std::unique_ptr<btCollisionShape> ground_shape;

    game_object_registry object_registry;
    physics_world        physics;
    world_chunk          world;
    // What camera behavior is currently allowed — not a viewpoint itself, see camera_policy above.
    // The actual navigated camera lives in client_state, never here.
    camera_policy camera;

    handle_mesh_asset           cylinder_mesh_handle;
    handle_primary_pbr_material cylinder_material;

    // Set once by build_terrain (game_state.cpp), the first time state.world is meshed. Not read
    // anywhere yet, but without keeping it the render object would be immediately unreachable —
    // a future terraforming edit will need this handle to re-mesh and replace it in place.
    handle_game_object terrain_object;

    std::vector<spawned_entry> spawned;
    std::mt19937               rng{std::random_device{}()};
    // Real ranges are set by initialize_game_state — kept default-constructed here rather than
    // reaching for stress-test-specific constants at struct-definition time, so those constants
    // can stay entirely local to game_state.cpp instead of leaking into this header.
    std::uniform_real_distribution<float> lifespan_dist;
    std::uniform_real_distribution<float> spawn_offset_dist;

    // Advanced by a fixed dt once per gameplay tick (not real frame time) — spawn interval and
    // lifespans are gameplay concepts, so they stay deterministic/frame-rate-independent.
    float elapsed{0.0f};
    float spawn_timer{0.0f};
};

// Uploads the shared cylinder mesh/material, builds the shared physics shapes, and seeds the
// static ground body — everything gameplay_tick's spawner needs but only has to be set up once.
// Does not touch `state.world` at all — populating that is an explicit separate step (see
// create_new_game/load_game below) so callers control whether it's a fresh fill or a load.
auto initialize_game_state(game_state& state, renderer& engine) -> void;

// Fixed-rate simulation step: physics, the stress test's spawn/despawn churn, and the transform
// tree tick. Always called with fixed_dt equal to the caller's fixed gameplay-tick duration, never
// a variable, possibly-larger dt.
auto gameplay_tick(game_state& state, render_scene& scene, float fixed_dt) -> void;

// Runs once per rendered frame (variable rate) rather than once per gameplay tick (fixed rate):
// blends each object's transform toward its current gameplay-tick pose at fraction `alpha` of the
// tick still left in the caller's accumulator, submits the UI tree, then submits the 3D scene.
// Reads the camera to render from `client` (the true, navigated viewpoint), never from `state` —
// see camera_policy above.
auto render_tick(game_state&         state,
                 const client_state& client,
                 render_scene&       scene,
                 renderer&           engine,
                 rendered_window&    window,
                 float               alpha,
                 const dom_tree&     ui_tree,
                 const dom_render&   ui_renderer) -> void;

// "New Game" round-trips through disk even for the fresh case (create then immediately load),
// rather than filling `state.world` directly in memory — this keeps exactly one code path
// (load_world_chunk) responsible for ever populating `world`, matching the save-boundary rule.
// engine/scene are needed to mesh+upload+register state.world's terrain right after it's
// populated (see build_terrain in game_state.cpp) — the same call site load_world_chunk already
// owns, rather than a separate step callers could forget.
auto create_new_game(const std::filesystem::path& save_dir, game_state& state, renderer& engine, render_scene& scene) -> void;

// The one call site where loading overwrites `state.world` in place.
auto load_game(const std::filesystem::path& save_dir, game_state& state, renderer& engine, render_scene& scene) -> void;
