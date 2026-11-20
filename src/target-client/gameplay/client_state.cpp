#include "gameplay/client_state.hpp"
#include "gameplay/game_state.hpp"
#include "graphics/cpu/mesh.hpp"
#include "graphics/graphics_asset_manager.hpp"
#include "graphics/renderer.hpp"
#include "input/input_state.hpp"
#include "log/log.hpp"
#include "network/session.hpp"
#include "perf/zone_marker.hpp"
#include "ui/dom_node.hpp"
#include "ui/dom_render.hpp"

namespace {

constexpr float k_camera_far_z{100000000.0f};
constexpr float k_sprint_multiplier{3.0f};
constexpr float k_look_sensitivity{0.0035f}; // radians per pixel of mouse delta
constexpr float k_pitch_limit{1.5533f};      // ~89 degrees — stays just short of vertical, where
                                             // cross(forward, world_up) would degenerate

// Mouse-wheel move-speed adjustment is multiplicative so it remains useful at different scales.
constexpr float k_scroll_speed_step{1.12f};
constexpr float k_min_move_speed{0.25f};
constexpr float k_max_move_speed{200000.0f};

const glm::vec3 k_world_up{0.0f, 1.0f, 0.0f};

auto forward_from_yaw_pitch(float yaw, float pitch) noexcept -> glm::vec3 {
    return glm::vec3{
        std::cos(pitch) * std::sin(yaw),
        std::sin(pitch),
        std::cos(pitch) * std::cos(yaw),
    };
}

} // namespace

auto initialize_client_state(client_state& client, game_state& state, player_id player) -> void {
    client.player = player;
    state.attach_client_jobs(client.terrain_renderer.background_work());
    constexpr glm::dvec3 look_target{0.0, 0.0, 0.0};
    client.camera.position = {0.0, 2.0, 5.0};
    client.camera.far_z    = k_camera_far_z;

    const glm::vec3 forward = glm::normalize(glm::vec3{look_target - client.camera.position});
    client.camera_pitch     = std::asin(std::clamp(forward.y, -1.0f, 1.0f));
    client.camera_yaw       = std::atan2(forward.x, forward.z);
    client.camera.target    = client.camera.position + glm::dvec3{forward};
    client.camera.up        = k_world_up;
    client.render_origin.update(client.camera.position);

    client.previous_mouse_position = {};
    update_client_terrain_interest(client, state);
}

auto update_client_terrain_interest(client_state& client, game_state& state) -> void {
    if (!client.terrain_interest)
        client.terrain_interest = state.terrain_loading.register_interest();
    constexpr terrain_system::poi_id viewpoint = 0;
    state.terrain_loading.set_poi(client.terrain_interest, viewpoint, client.camera.position);
}

auto release_client_terrain_interest(client_state& client, game_state& state) -> void {
    state.terrain_loading.remove_interest(client.terrain_interest);
    client.terrain_interest = {};
}

#if RETRODRIVE_INCLUDE_TESTS
#include "client_state_self_check.inc"
#endif

auto update_client_camera(client_state& client, const game_state& state, const input_state& input, float dt) -> void {
    const glm::vec2 mouse_position = input.mouse_position();
    const glm::vec2 mouse_delta    = mouse_position - client.previous_mouse_position;
    client.previous_mouse_position = mouse_position;
    // A fixed/cutscene camera may still be moved by another presentation system, so origin
    // maintenance belongs outside the spectator input-policy early-out.
    client.render_origin.update(client.camera.position);

    // game_state's policy gate: spectator navigation is only actually applied when currently
    // allowed. Still tracks previous_mouse_position above even when gated off, so a future frame
    // where spectator becomes allowed again doesn't see a stale, possibly huge accumulated delta.
    if (state.camera.mode != camera_mode::spectator)
        return;

    if (const float scroll_y = input.scroll_delta().y; scroll_y != 0.0f) {
        client.spectator_move_speed =
            std::clamp(client.spectator_move_speed * std::pow(k_scroll_speed_step, scroll_y), k_min_move_speed, k_max_move_speed);
    }

    if (input.wz_mouse_button_down(GLFW_MOUSE_BUTTON_RIGHT)) {
        // Subtracting here (not adding) is deliberate: with forward_from_yaw_pitch's convention,
        // increasing yaw actually rotates the view toward its own left (d(forward)/d(yaw) points
        // opposite cross(forward, world_up), this class's own "right") — so dragging the mouse
        // right must *decrease* yaw for the view to turn right, matching everyday drag-to-look
        // expectations.
        client.camera_yaw   -= mouse_delta.x * k_look_sensitivity;
        client.camera_pitch  = std::clamp(client.camera_pitch - mouse_delta.y * k_look_sensitivity, -k_pitch_limit, k_pitch_limit);
    }

    const glm::vec3 forward = forward_from_yaw_pitch(client.camera_yaw, client.camera_pitch);
    const glm::vec3 right   = glm::normalize(glm::cross(forward, k_world_up));

    glm::vec3 move{0.0f};
    if (input.wz_key_down(GLFW_KEY_W))
        move += forward;
    if (input.wz_key_down(GLFW_KEY_S))
        move -= forward;
    if (input.wz_key_down(GLFW_KEY_D))
        move += right;
    if (input.wz_key_down(GLFW_KEY_A))
        move -= right;
    if (input.wz_key_down(GLFW_KEY_SPACE))
        move += k_world_up;
    if (input.wz_key_down(GLFW_KEY_LEFT_CONTROL))
        move -= k_world_up;

    if (glm::length(move) > 0.0f) {
        const float speed       = client.spectator_move_speed * (input.wz_key_down(GLFW_KEY_LEFT_SHIFT) ? k_sprint_multiplier : 1.0f);
        client.camera.position += glm::dvec3{glm::normalize(move) * speed * dt};
    }

    client.camera.target = client.camera.position + glm::dvec3{forward};
    client.render_origin.update(client.camera.position);
}

auto render_tick(const game_state& state,
                 client_state&     client,
                 render_scene&     scene,
                 renderer&         engine,
                 rendered_window&  window,
                 thread_pool&      workers,
                 float             alpha,
                 const dom_tree&   ui_tree,
                 const dom_render& ui_renderer,
                 const ui_canvas*  p_canvas) -> void {
    perf_zone_cpu zone("render_tick");
    // Ship poses are already interpolated between server snapshots. Do not interpolate them
    // a second time using the local fixed-tick accumulator.
    if (!client.displayed_ships.empty() && !client.ship_mesh) {
        graphics_asset_manager assets(engine);
        client.ship_mesh     = assets.upload_mesh(cpu_mesh::make_cube(2, 1, 4, 1));
        client.ship_material = assets.upload_solid_material({0.15f, 0.55f, 0.9f, 1}, 0.3f, 0.6f);
    }
    std::erase_if(client.ship_objects, [&](const auto& item) {
        if (std::ranges::any_of(client.displayed_ships, [&](const auto& ship) { return ship.id == item.first; }))
            return false;
        client.object_registry.destroy(item.second, scene);
        return true;
    });
    for (const auto& ship : client.displayed_ships) {
        auto& handle = client.ship_objects[ship.id];
        if (!handle) {
            handle = client.object_registry.create();
            rendered_object_primary object;
            object.simple_mesh                                 = {.mesh = client.ship_mesh, .mesh_state = render_asset_state::ready};
            object.simple_pbr.material                         = {.handle = client.ship_material, .state = render_asset_state::ready};
            client.object_registry.get(handle)->render_primary = scene.create_primary(object);
        }
        client.object_registry.set_world_anchor(handle, ship.position, transform_change_kind::teleport);
        client.object_registry.set_local_transform(handle, {.rotation = ship.rotation}, transform_change_kind::teleport);
    }
    client.object_registry.tick();
    client.object_registry.sync_render_transforms(scene, alpha);
    if (const auto* p_interest = state.terrain_loading.find_interest(client.terrain_interest))
        client.terrain_renderer.update(engine, scene, workers, state.terrain_world(), *p_interest);

    const VkExtent2D extent = window.extent();
    ui_renderer.submit(ui_tree, ui_tree.root(), engine, scene, p_canvas);
    const float              aspect = extent.height == 0 ? 1.0f : static_cast<float>(extent.width) / static_cast<float>(extent.height);
    const render_submit_desc submit{
        .p_scene                = &scene,
        .lighting               = {.ambient_radiance            = {0.06f, 0.07f, 0.08f, 1.0f},
                                   .directional_light_direction = {-0.35f, -0.8f, -0.45f, 0.0f},
                                   .directional_light_radiance  = {1.15f, 1.08f, 0.96f, 0.0f}},
        .fog                    = {.color             = {0.015f, 0.02f, 0.04f, 1.0f},
                                   .density           = 1.0f / 100000.0f,
                                   .power             = 1.35f,
                                   .min_transmittance = 0.15f},
        .render_origin_world    = client.render_origin.position,
        .render_to_clip         = client.camera.render_to_clip(aspect, client.render_origin.position),
        .camera_render_position = client.camera.position_relative_to(client.render_origin.position),
        .camera_near_z          = client.camera.near_z,
        .camera_far_z           = client.camera.far_z,
    };
    engine.render_submit(submit);
}

auto client_fixed_tick(client_state& client, const game_state&) -> void {
    client.object_registry.tick();
}

auto update_client_ship_controls(client_state& client, const game_state& state, net::client_session& session, const input_state& input, float dt, bool blocked) -> void {
    const auto latest = state.ships();
    // Run the presentation clock behind the server. Catch up after stalls, but never extrapolate.
    if (!client.ship_clock_started) {
        client.ship_render_time   = latest.time - 0.1;
        client.ship_clock_started = true;
    } else {
        client.ship_render_time = std::clamp(client.ship_render_time + dt, latest.time - 0.1, latest.time);
    }
    client.displayed_ships = state.sample_ships(client.ship_render_time);
    const auto owned       = std::ranges::find_if(latest.ships, [&](const auto& ship) { return ship.owner == client.player; });
    if (!blocked && input.wz_key_pressed(GLFW_KEY_F9) && owned == latest.ships.end()) {
        const auto direction = glm::normalize(client.camera.target - client.camera.position);
        session.submit(spawn_ship_command{client.camera.position + direction * 10.0});
        client.piloting = true;
    }
    if (!blocked && input.wz_key_pressed(GLFW_KEY_F10))
        client.piloting = !client.piloting;
    if (owned != latest.ships.end()) {
        if (!blocked && input.wz_key_pressed(GLFW_KEY_DELETE))
            session.submit(despawn_ship_command{owned->id});
        control_ship_command control{.ship = owned->id};
        if (client.piloting && !blocked) {
            const auto axis = [&](int positive, int negative) { return float(input.wz_key_down(positive)) - float(input.wz_key_down(negative)); };
            control.thrust  = {axis(GLFW_KEY_D, GLFW_KEY_A), axis(GLFW_KEY_SPACE, GLFW_KEY_LEFT_CONTROL), axis(GLFW_KEY_S, GLFW_KEY_W)};
            control.torque  = {axis(GLFW_KEY_UP, GLFW_KEY_DOWN), axis(GLFW_KEY_LEFT, GLFW_KEY_RIGHT), axis(GLFW_KEY_Q, GLFW_KEY_E)};
        }
        session.set_ship_control(control);
    }
    const auto shown = std::ranges::find_if(client.displayed_ships, [&](const auto& ship) { return ship.owner == client.player; });
    if (client.piloting && shown != client.displayed_ships.end()) {
        client.camera.position         = shown->position + glm::dvec3{
                                                               shown->rotation * glm::vec3{0, 3, 9}
        };
        client.camera.target           = shown->position + glm::dvec3{
                                                               shown->rotation * glm::vec3{0, 0, -2}
        };
        client.camera.up               = shown->rotation * glm::vec3{0, 1, 0};
        const auto forward             = glm::normalize(glm::vec3{client.camera.target - client.camera.position});
        client.camera_pitch            = std::asin(std::clamp(forward.y, -1.0f, 1.0f));
        client.camera_yaw              = std::atan2(forward.x, forward.z);
        client.previous_mouse_position = input.mouse_position();
        client.render_origin.update(client.camera.position);
    } else if (!blocked) {
        client.camera.up = k_world_up;
        update_client_camera(client, state, input, dt);
    } else {
        client.previous_mouse_position = input.mouse_position();
    }
}

auto close_client_ships(client_state& client, renderer& engine, render_scene& scene) -> void {
    for (const auto& [id, object] : client.ship_objects)
        client.object_registry.destroy(object, scene);
    client.ship_objects.clear();
    if (client.ship_mesh)
        engine.destroy_primary_mesh(client.ship_mesh);
    client.ship_mesh = {};
}
