#pragma once

#include "engine/graphics/render_scene.hpp"
#include "engine/physics/physics_world.hpp"
#include "engine/scene/game_object.hpp"
#include "engine/world/terrain_types.hpp"
#include "engine/world/terrain_world.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>

#include <glm/ext/vector_double3.hpp>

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
// navigated viewpoint. Only spectator is functional today (an unconstrained fly-around debug/dev
// camera, not tied to any game_object); fixed exists so future gameplay (piloting a ship, a
// cutscene) has a real lever to take navigation away from the client without game_state needing to
// know anything about how navigation itself works.
enum class camera_mode : std::uint8_t { fixed,
                                        spectator };

struct camera_policy {
    camera_mode mode{camera_mode::spectator};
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

    // Real per-material bindless handles, filled once by initialize_game_state.
    terrain_material_bindings terrain_materials;
    terrain_world              terrain;

    // A small bright sphere mesh/material, uploaded once by initialize_game_state — used only by
    // app.cpp's debug collision-test key (spawns one as a physics-driven game_object aimed along
    // the camera, so terrain collision is something you can actually see stop or not).
    handle_mesh_asset           debug_projectile_mesh;
    handle_primary_pbr_material debug_projectile_material;

    // Not part of canonical/replicated game state. physics_world is a locally-owned, best-effort
    // deterministic realization that each running process (a future headless server, each client)
    // constructs and ticks independently from the same canonical inputs (object transforms,
    // terrain edit log) — never something shared or continuously replicated. game_state requests
    // its construction rather than owning it unconditionally, since not every game_state instance
    // needs local physics (e.g. one used only for menu/preview rendering). Deliberately not
    // enumerated alongside object_registry/terrain above for that reason. Cross-instance
    // synchronization (an authority pushing a correction into a dependent instance's physics) is
    // real future work this model must not preclude, but is not implemented now — consistent with
    // docs/main.md's Multiplayer section already treating wire protocol/authority as deferred.
    auto request_physics() -> physics_world& {
        if (!m_physics) {
            m_physics = std::make_unique<physics_world>();
            m_physics->initialize();
        }
        return *m_physics;
    }

    auto has_physics() const noexcept -> bool {
        return static_cast<bool>(m_physics);
    }

private:
    std::unique_ptr<physics_world> m_physics;
};

// One-time setup after a game_state is constructed: uploads one real photo-textured material
// (base color + a procedurally-derived normal map, see graphics_asset_manager::upload_photo_material)
// per non-air terrain_material and fills state.terrain_materials. textures_dir is the resolved
// assets/flat-textures directory — a plain path, matching create_new_game/load_game's own "only a
// path parameter, never a stored one" boundary discipline; the caller (app.cpp) owns resolving it
// from path_config, exactly as it already does for the UI font atlas.
auto initialize_game_state(game_state& state, renderer& engine, const std::filesystem::path& textures_dir) -> void;

// Fixed-rate simulation step: the transform tree tick, plus terrain_world::update_streaming
// (renderer-free, so this stays valid for a future headless server — see docs/main.md's
// Multiplayer section). `pool` is the application-wide background pool (owned by `application`,
// see thread_pool's own lifetime note for why it must outlive `state`); `streaming_focus` is the
// world position streaming radii are centered on — the caller's camera position, not
// client_state's coarser render_origin, so terrain reacts at chunk granularity rather than only
// at 1024-unit render-origin jumps. Always called with fixed_dt equal to the caller's fixed
// gameplay-tick duration.
auto gameplay_tick(game_state& state, float fixed_dt, thread_pool& pool, glm::dvec3 streaming_focus) -> void;

// Runs once per rendered frame (variable rate) rather than once per gameplay tick (fixed rate):
// blends each object's transform toward its current gameplay-tick pose at fraction `alpha` of the
// tick still left in the caller's accumulator, submits the UI tree, drives
// terrain_world::pump_ready_chunks (needs engine/scene, hence render-rate not gameplay-tick-rate),
// then submits the 3D scene. Reads the camera to render from `client` (the true, navigated
// viewpoint), never from `state` — see camera_policy above.
auto render_tick(game_state&         state,
                 const client_state& client,
                 render_scene&       scene,
                 renderer&           engine,
                 thread_pool&        pool,
                 rendered_window&    window,
                 float               alpha,
                 const dom_tree&     ui_tree,
                 const dom_render&   ui_renderer) -> void;

// Persists/restores only terrain (seed + edit log — see terrain_persistence.hpp); no other part of
// game_state has anything to save yet. create_new_game picks a fresh random seed and writes
// world.meta; load_game reads it and throws (engine_exception, saved_game_version_unsupported) if
// the save is missing or was written by an incompatible build — see docs/main.md's "Terrain save
// compatibility" for the no-migration policy. Called from app.cpp's New Game/Load Game flow and
// the --create-saved-game/--load-game CLI paths.
auto create_new_game(const std::filesystem::path& save_dir, game_state& state) -> void;
auto load_game(const std::filesystem::path& save_dir, game_state& state) -> void;
