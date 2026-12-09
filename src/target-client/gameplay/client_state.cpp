#include "gameplay/client_state.hpp"
#include "gameplay/game_state.hpp"
#include "graphics/asset_manager.hpp"
#include "graphics/cpu/mesh.hpp"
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
    client.focus  = default_gameplay_focus(state.allowed_control_modes);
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


namespace {
auto update_spectator_camera(client_state& client, const input_state& input, glm::vec2 mouse_delta, float dt) -> void {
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
}

auto update_rts_camera(client_state& client, const input_state& input, float dt, bool blocked) -> void {
    if (!blocked) {
        client.rts_distance = std::clamp(client.rts_distance * std::pow(1.12, -input.scroll_delta().y), 5.0, 5000.0);
        const glm::dvec3 pan{int(input.wz_key_down(GLFW_KEY_D)) - int(input.wz_key_down(GLFW_KEY_A)), 0, int(input.wz_key_down(GLFW_KEY_S)) - int(input.wz_key_down(GLFW_KEY_W))};
        if (glm::dot(pan, pan) > 0)
            client.camera.target += glm::normalize(pan) * client.rts_distance * static_cast<double>(dt);
    }
    client.camera.position = client.camera.target + glm::dvec3{0, 0.8, 0.6} * client.rts_distance;
    client.camera.up       = k_world_up;
}
} // namespace

auto select_gameplay_focus(client_state& client, const game_state& state, gameplay_focus choice) -> bool {
    if (!allows_focus(state.allowed_control_modes, client.player, state.vessels(), choice))
        return false;
    client.build_on_spawn = false;
    client.focus          = choice;
    client.preview.reset();
    client.build_status.clear();
    if (choice.mode == player_game_control_mode::build) {
        const auto  snapshot   = state.vessels();
        const auto& v          = *std::ranges::find(snapshot.vessels, choice.vessel, &vessel_state::id);
        const auto  offset     = v.rotation * glm::vec3{0, 1.5f, 7} * std::max(1.f, structure_radius(*v.group) * .25f);
        client.camera.position = v.position + glm::dvec3{offset};
        client.camera.up       = k_world_up;
        const auto direction   = glm::normalize(-offset);
        client.camera_yaw      = std::atan2(direction.x, direction.z);
        client.camera_pitch    = std::clamp(std::asin(std::clamp(direction.y, -1.f, 1.f)), -k_pitch_limit, k_pitch_limit);
        client.camera.target   = client.camera.position + glm::dvec3{forward_from_yaw_pitch(client.camera_yaw, client.camera_pitch)};
        client.build_rotation  = {1, 0, 0, 0};
    }
    return true;
}

auto render_tick(const game_state&          state,
                 client_state&              client,
                 graphics::render_scene&    scene,
                 graphics::renderer&        engine,
                 graphics::rendered_window& window,
                 thread_pool&               workers,
                 float                      alpha,
                 const dom_tree&            ui_tree,
                 const dom_render&          ui_renderer,
                 const ui_canvas*           p_canvas,
                 const dom_tree*            p_overlay) -> void {
    perf_zone_cpu zone("render_tick");
    sync_vessel_visuals(client, engine, scene);
    client.object_registry.tick();
    client.object_registry.sync_render_transforms(scene, alpha);
    if (const auto* p_interest = state.terrain_loading.find_interest(client.terrain_interest))
        client.terrain_renderer.update(engine, scene, workers, state.terrain_world(), *p_interest);

    const VkExtent2D extent = window.extent();
    ui_renderer.submit(ui_tree, ui_tree.root(), engine, scene, p_canvas, p_overlay);
    const float                        aspect = extent.height == 0 ? 1.0f : static_cast<float>(extent.width) / static_cast<float>(extent.height);
    const graphics::render_submit_desc submit{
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

auto update_client_gameplay(client_state& client, const game_state& state, net::client_session& session, const input_state& input, float dt, bool blocked) -> void {
    const auto latest = state.vessels();
    // Run the presentation clock behind the server. Catch up after stalls, but never extrapolate.
    if (!client.vessel_clock_started) {
        client.vessel_render_time   = tick_game_to_seconds(latest.tick) - 0.1;
        client.vessel_clock_started = true;
    } else {
        client.vessel_render_time = std::clamp(client.vessel_render_time + dt, tick_game_to_seconds(latest.tick) - 0.1, tick_game_to_seconds(latest.tick));
    }
    client.displayed_vessels           = state.sample_vessels(client.vessel_render_time);
    client.displayed_character_walkers = state.sample_character_walkers(client.vessel_render_time, client.displayed_vessels);
    const auto owned                   = std::ranges::find_if(latest.vessels, [&](const auto& vessel) { return vessel.owner == client.player; });
    const auto owned_walker            = std::ranges::find(latest.character_walkers, client.player, &character_walker_state::owner);
    if (!allows_focus(state.allowed_control_modes, client.player, latest, client.focus))
        client.focus = default_gameplay_focus(state.allowed_control_modes);
    if (client.build_on_spawn && owned != latest.vessels.end())
        select_gameplay_focus(client, state, {player_game_control_mode::build, owned->id});
    if (client.walk_on_spawn && owned_walker != latest.character_walkers.end()) {
        client.walk_on_spawn = false;
        select_gameplay_focus(client, state, {.mode = player_game_control_mode::walker, .character = owned_walker->id});
    }
    if (!blocked && input.wz_key_pressed(GLFW_KEY_F9) && owned == latest.vessels.end())
        request_vessel_creation(client, session);
    if (!blocked && input.wz_key_pressed(GLFW_KEY_F10) && owned != latest.vessels.end()) {
        const auto choice = client.focus.mode == player_game_control_mode::pilot ? default_gameplay_focus(state.allowed_control_modes) : gameplay_focus{player_game_control_mode::pilot, owned->id};
        select_gameplay_focus(client, state, choice);
    }
    if (!blocked && input.wz_key_pressed(GLFW_KEY_F8)) {
        if (owned_walker == latest.character_walkers.end())
            request_character_walker_creation(client, session);
        else
            select_gameplay_focus(client, state, client.focus.mode == player_game_control_mode::walker ? default_gameplay_focus(state.allowed_control_modes) : gameplay_focus{.mode = player_game_control_mode::walker, .character = owned_walker->id});
    }
    const vessel_id           controlled = !blocked && client.focus.mode == player_game_control_mode::pilot ? client.focus.vessel : 0;
    const character_walker_id walking    = !blocked && client.focus.mode == player_game_control_mode::walker ? client.focus.character : 0;
    // A stop is ordered before the next coalesced control, or replaces unsent control when entering a view or modal.
    const auto                stop       = [&](game_command command) {
        if (controlled || walking)
            session.submit(std::move(command));
        else
            session.set_control(std::move(command));
    };
    if (client.last_controlled_vessel && client.last_controlled_vessel != controlled &&
        allows_focus(state.allowed_control_modes, client.player, latest, {player_game_control_mode::pilot, client.last_controlled_vessel}))
        stop(control_vessel_command{.vessel = client.last_controlled_vessel});
    if (client.last_controlled_character && client.last_controlled_character != walking &&
        allows_focus(state.allowed_control_modes, client.player, latest, {.mode = player_game_control_mode::walker, .character = client.last_controlled_character}))
        stop(control_character_walker_command{.character = client.last_controlled_character, .yaw = client.walker_yaw, .pitch = client.walker_pitch, .reference_epoch = client.walker_reference_epoch});
    client.last_controlled_vessel    = controlled;
    client.last_controlled_character = walking;
    if (controlled) {
        session.set_control(control_vessel_command{controlled, input.wz_key_down(GLFW_KEY_W) ? 1.f : 0.f});
    }
    const auto mouse_delta         = input.mouse_position() - client.previous_mouse_position;
    client.previous_mouse_position = input.mouse_position();
    const auto shown               = std::ranges::find(client.displayed_vessels, client.focus.vessel, &vessel_state::id);
    const auto walker              = std::ranges::find(latest.character_walkers, client.focus.character, &character_walker_state::id);
    const auto walker_shown        = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id);
    if (client.focus.mode == player_game_control_mode::walker && walker != latest.character_walkers.end() && walker_shown != client.displayed_character_walkers.end()) {
        if (client.walker_look_character != walker->id || client.walker_reference_epoch != walker->reference_epoch) {
            client.walker_look_character  = walker->id;
            client.walker_reference_epoch = walker->reference_epoch;
            client.walker_yaw             = walker->yaw;
            client.walker_pitch           = walker->pitch;
        }
        glm::vec3 move{};
        if (!blocked) {
            if (input.wz_mouse_button_down(GLFW_MOUSE_BUTTON_RIGHT)) {
                client.walker_yaw   = std::remainder(client.walker_yaw - mouse_delta.x * k_look_sensitivity, 2 * std::numbers::pi_v<float>);
                client.walker_pitch = std::clamp(client.walker_pitch - mouse_delta.y * k_look_sensitivity, -1.5f, 1.5f);
            }
            const auto axis = [&](int positive, int negative) { return float(input.wz_key_down(positive)) - float(input.wz_key_down(negative)); };
            move            = {axis(GLFW_KEY_D, GLFW_KEY_A), axis(GLFW_KEY_SPACE, GLFW_KEY_LEFT_CONTROL), axis(GLFW_KEY_W, GLFW_KEY_S)};
        }
        if (walking)
            session.set_control(control_character_walker_command{.character = walking, .move = move, .yaw = client.walker_yaw, .pitch = client.walker_pitch, .reference_epoch = client.walker_reference_epoch});
        const auto reference   = walker_shown->reference;
        const auto eye         = walker_shown->position + glm::dvec3{
                                                              reference * glm::vec3{0, k_character_walker_eye_height, 0}
        };
        client.camera.position = eye;
        client.camera.target   = eye + glm::dvec3{reference * forward_from_yaw_pitch(client.walker_yaw, client.walker_pitch)};
        client.camera.up       = reference * k_world_up;
    } else if (shown != client.displayed_vessels.end() && client.focus.mode != player_game_control_mode::build) {
        const glm::quat basis       = client.focus.mode == player_game_control_mode::pilot ? shown->rotation : glm::quat{1, 0, 0, 0};
        const auto      chase_scale = std::max(1.f, structure_radius(*shown->group) * .25f);
        client.camera.position      = shown->position + glm::dvec3{basis * (glm::vec3{0, 3, 9} * chase_scale)};
        client.camera.target        = shown->position + glm::dvec3{
                                                            basis * glm::vec3{0, 0, -2}
        };
        client.camera.up            = basis * k_world_up;
    } else if (client.focus.mode == player_game_control_mode::rts) {
        update_rts_camera(client, input, dt, blocked);
    } else if ((client.focus.mode == player_game_control_mode::spectator || client.focus.mode == player_game_control_mode::build) && !blocked) {
        client.camera.up = k_world_up;
        update_spectator_camera(client, input, mouse_delta, dt);
    }
    if (client.focus.vessel || client.focus.mode == player_game_control_mode::rts || client.focus.mode == player_game_control_mode::walker) {
        const auto forward  = glm::normalize(glm::vec3{client.camera.target - client.camera.position});
        client.camera_pitch = std::clamp(std::asin(std::clamp(forward.y, -1.0f, 1.0f)), -k_pitch_limit, k_pitch_limit);
        client.camera_yaw   = std::atan2(forward.x, forward.z);
    }
    client.render_origin.update(client.camera.position);
}

auto request_vessel_creation(client_state& client, net::client_session& session) -> void {
    if (client.build_on_spawn || client.focus != gameplay_focus{player_game_control_mode::spectator})
        return;
    session.submit(spawn_vessel_command{client.camera.position});
    client.build_on_spawn = true;
    client.build_status   = "Creating vessel here...";
}

auto request_character_walker_creation(client_state& client, net::client_session& session) -> void {
    if (client.walk_on_spawn || client.focus != gameplay_focus{player_game_control_mode::spectator})
        return;
    session.submit(spawn_character_walker_command{client.camera.position});
    client.walk_on_spawn = true;
    client.build_status  = "Creating character here...";
}
