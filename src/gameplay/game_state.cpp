#include "gameplay/game_state.hpp"
#include "perf/zone_marker.hpp"

auto gameplay_tick(game_state& state, float fixed_dt) -> void {
    perf_execution_scope execution(perf_execution_kind::tick);
    perf_zone_cpu        zone("gameplay_tick");
    state.object_registry.snapshot_previous_transforms();
    if (state.has_physics()) {
        state.request_physics().step(fixed_dt);
        state.object_registry.sync_physics_transforms(state.request_physics());
    }
    state.object_registry.tick();
}

auto update_terrain_loading(game_state& state, thread_pool& workers) -> void {
    perf_zone_cpu zone("terrain_loading");
    state.terrain_loading.update(state.terrain_world, workers);
}
