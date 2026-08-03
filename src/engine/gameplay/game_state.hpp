#pragma once

#include "engine/graphics/render_scene.hpp"
#include "engine/scene/game_object.hpp"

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
enum class camera_mode : std::uint8_t { fixed,
                                        free_fly };

struct camera_policy {
    camera_mode mode{camera_mode::free_fly};
};

// Everything a gameplay_tick reads/mutates. render_scene stays a separate top-level object in
// app.cpp's run() — it's the rendering-side bridge, not gameplay state itself.
//
// game_state has zero knowledge of paths/files — create_new_game/load_game below are the only
// place that boundary is crossed, and even they only take a path as a parameter, never store one.
struct game_state {
    game_object_registry object_registry;

    // What camera behavior is currently allowed — not a viewpoint itself, see camera_policy above.
    // The actual navigated camera lives in client_state, never here.
    camera_policy camera;
};

// One-time setup after a game_state is constructed. Currently a no-op stub — the terrain system
// that used to populate this (a shared PBR material for terrain chunks) has been removed; kept as
// a call site for whatever future gameplay content needs one-time asset setup.
auto initialize_game_state(game_state& state, renderer& engine) -> void;

// Fixed-rate simulation step: currently just the transform tree tick (no gameplay-tick-rate
// content exists yet — the physics/spawner stress test that used to live here was removed).
// Always called with fixed_dt equal to the caller's fixed gameplay-tick duration.
auto gameplay_tick(game_state& state, float fixed_dt) -> void;

// Runs once per rendered frame (variable rate) rather than once per gameplay tick (fixed rate):
// blends each object's transform toward its current gameplay-tick pose at fraction `alpha` of the
// tick still left in the caller's accumulator, submits the UI tree, then submits the 3D scene.
// Reads the camera to render from `client` (the true, navigated viewpoint), never from `state` —
// see camera_policy above. `pool` is threaded through for whatever future gameplay content needs
// background work (owned by `application` — see thread_pool's own lifetime note for why it must
// outlive `state`); nothing in this build currently submits to it.
auto render_tick(game_state&         state,
                 const client_state& client,
                 render_scene&       scene,
                 renderer&           engine,
                 thread_pool&        pool,
                 rendered_window&    window,
                 float               alpha,
                 const dom_tree&     ui_tree,
                 const dom_render&   ui_renderer) -> void;

// Both currently no-op stubs — the day-1 terrain save/load system these used to drive has been
// removed. Kept as call sites (see app.cpp's New Game/Load Game flow) for whatever future
// persistence system replaces it, so that flow doesn't need restructuring to wire one back in.
auto create_new_game(const std::filesystem::path& save_dir, game_state& state) -> void;
auto load_game(const std::filesystem::path& save_dir, game_state& state) -> void;
