#include "engine/gameplay/game_state.hpp"
#include "engine/gameplay/client_state.hpp"
#include "engine/graphics/renderer.hpp"
#include "engine/perf/zone_marker.hpp"
#include "engine/ui/dom_node.hpp"
#include "engine/ui/dom_render.hpp"

auto initialize_game_state(game_state& state, renderer& engine) -> void {
    (void)state;
    (void)engine;
}

auto gameplay_tick(game_state& state, float) -> void {
    perf_zone_cpu zone("gameplay_tick");

    // Must run before anything below mutates local_transform for this tick — see
    // snapshot_previous_transforms's own comment. Nothing in this build currently mutates any
    // transform at gameplay-tick rate (the physics/spawner stress test that used to live here was
    // removed) — tick() below still matters, it's what actually (re)computes object_to_anchor for
    // any resident game_objects.
    state.object_registry.snapshot_previous_transforms();
    state.object_registry.tick();
}

auto render_tick(game_state&         state,
                 const client_state& client,
                 render_scene&       scene,
                 renderer&           engine,
                 thread_pool&        pool,
                 rendered_window&    window,
                 float               alpha,
                 const dom_tree&     ui_tree,
                 const dom_render&   ui_renderer) -> void {
    perf_zone_cpu zone("render_tick");
    (void)pool;

    state.object_registry.sync_render_transforms(scene, alpha);

    // UI/DOM content is rebuilt fresh into the per-frame upload ring every frame (never a
    // pool-backed static mesh, since the tree's layout can change every frame) — must happen
    // before render_submit() below, which is why begin_frame_uploads() is a separate call the
    // caller controls the timing of rather than something render_submit() does itself.
    ui_renderer.submit(ui_tree, ui_tree.root(), engine.begin_frame_uploads(), scene);

    // Submit the scene with fixed directional lighting.
    const VkExtent2D extent = window.extent();
    const float      aspect = extent.height == 0 ? 1.0f : static_cast<float>(extent.width) / static_cast<float>(extent.height);

    // Camera comes from client (the true, navigated viewpoint), never from state — see
    // camera_policy in game_state.hpp.
    const render_submit_desc submit{
        .p_scene                = &scene,
        .lighting               = {.ambient_radiance            = {0.06f, 0.07f, 0.08f, 1.0f},
                                   .directional_light_direction = {-0.35f, -0.8f, -0.45f, 0.0f},
                                   .directional_light_radiance  = {1.15f, 1.08f, 0.96f, 0.0f}},
        .render_origin_world    = client.render_origin.position,
        .render_to_clip         = client.camera.render_to_clip(aspect, client.render_origin.position),
        .camera_render_position = client.camera.position_relative_to(client.render_origin.position),
    };
    engine.render_submit(submit);
}

auto create_new_game(const std::filesystem::path& save_dir, game_state& state) -> void {
    (void)save_dir;
    (void)state;
}

auto load_game(const std::filesystem::path& save_dir, game_state& state) -> void {
    (void)save_dir;
    (void)state;
}
