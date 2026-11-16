#pragma once

#include "gameplay/terrain.hpp"
#include "scene/game_object.hpp"

enum class camera_mode : std::uint8_t { fixed,
                                        spectator };

struct camera_policy {
    camera_mode mode{camera_mode::spectator};
};

struct game_state {
    explicit game_state(std::uint64_t world_seed = 0) noexcept
        : terrain_world(world_seed) {}

    game_object_registry            object_registry;
    camera_policy                   camera;
    terrain_system::world           terrain_world;
    // Simulation and clients register independent interest handles here. Generated terrain is
    // shared game-owned data; no CPU/GPU mesh or visibility state is stored in this loader.
    terrain_system::world_partition terrain_loading;

    auto request_physics() -> physics_world& {
        if (!m_physics) {
            m_physics = std::make_unique<physics_world>();
            m_physics->initialize();
        }
        return *m_physics;
    }

    auto has_physics() const noexcept -> bool { return static_cast<bool>(m_physics); }

private:
    std::unique_ptr<physics_world> m_physics;
};

auto gameplay_tick(game_state& state, float fixed_dt) -> void;

// Services shared terrain demand once per application iteration, independently of fixed ticks.
auto update_terrain_loading(game_state& state, thread_pool& workers) -> void;
