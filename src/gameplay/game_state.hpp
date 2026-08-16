#pragma once

#include "graphics/render_scene.hpp"
#include "physics/physics_world.hpp"
#include "scene/game_object.hpp"

#include <cstdint>
#include <memory>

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

// What camera behavior game_state currently allows — the policy half of the camera split (see
// docs/main.md's "## Multiplayer" section for the general principle this follows): game_state
// dictates what's allowed, client_state (gameplay/client_state.hpp) holds the actual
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
struct game_state {
    game_object_registry object_registry;

    // What camera behavior is currently allowed — not a viewpoint itself, see camera_policy above.
    // The actual navigated camera lives in client_state, never here.
    camera_policy camera;

    // Not part of canonical/replicated game state. physics_world is a locally-owned, best-effort
    // deterministic realization that each running process (a future headless server, each client)
    // constructs and ticks independently from the same canonical inputs. game_state requests
    // its construction rather than owning it unconditionally, since not every game_state instance
    // needs local physics (e.g. one used only for menu/preview rendering). Cross-instance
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

// Fixed-rate simulation step.
auto gameplay_tick(game_state& state, float fixed_dt) -> void;

// Runs once per rendered frame (variable rate) rather than once per gameplay tick (fixed rate):
// blends each object's transform toward its current gameplay-tick pose at fraction `alpha` of the
// tick still left in the caller's accumulator, submits the UI tree, then submits the 3D scene.
// Reads the camera from `client`, never from `state`.
auto render_tick(game_state&         state,
                 const client_state& client,
                 render_scene&       scene,
                 renderer&           engine,
                 rendered_window&    window,
                 float               alpha,
                 const dom_tree&     ui_tree,
                 const dom_render&   ui_renderer) -> void;
