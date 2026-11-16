#include "gameplay/client_state.hpp"
#include "gameplay/game_state.hpp"
#include "graphics/renderer.hpp"
#include "input/input_state.hpp"
#include "log/log.hpp"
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

auto initialize_client_state(client_state& client, game_state& state) -> void {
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

auto run_client_state_self_check(std::uint64_t seed) -> void {
    game_state   state(seed);
    client_state first;
    client_state second;
    // No workers run here: request selection must be testable without graphics or generation.
    // Destroy the pool before the state that queued callbacks reference, including on failure.
    thread_pool  workers{std::size_t{0}, 0, 15};
    const auto   require = [](bool condition, const char* message) {
        if (!condition)
            throw std::runtime_error(message);
    };
    initialize_client_state(first, state);
    initialize_client_state(second, state);
    const auto first_id  = first.terrain_interest;
    const auto second_id = second.terrain_interest;
    require(first_id != second_id, "clients shared a terrain interest handle");
    for (int tick = 0; tick < 3; ++tick)
        gameplay_tick(state, 1.0f / 60.0f);
    require(state.terrain_loading.requested_chunks().empty(), "fixed ticks serviced visual terrain loading");

    update_terrain_loading(state, workers);
    const auto&    first_view      = *state.terrain_loading.find_interest(first_id);
    const auto     first_desired   = first_view.desired_chunks();
    const auto     first_requests  = state.terrain_loading.requested_chunks();
    const uint64_t first_selection = first_view.selection_revision();
    require(!first_requests.empty(), "terrain loading requires a fixed tick to service requests");
    require(first_desired == state.terrain_loading.find_interest(second_id)->desired_chunks(),
            "identical client interests selected different terrain");

    release_client_terrain_interest(second, state);
    update_terrain_loading(state, workers);
    require(state.terrain_loading.requested_chunks() == first_requests,
            "removing one client discarded shared terrain demand");
    require(!state.terrain_loading.find_interest(second_id), "removed client interest remained registered");

    second.camera.position = {4000000.0, 2.0, 5.0};
    update_client_terrain_interest(second, state);
    require(second.terrain_interest != second_id, "terrain interest ids were reused");
    update_terrain_loading(state, workers);
    const auto* p_second = state.terrain_loading.find_interest(second.terrain_interest);
    require(p_second->desired_chunks() != first_desired, "distant clients shared one visual cover");
    require(first_view.desired_chunks() == first_desired && first_view.selection_revision() == first_selection,
            "moving another client rebuilt or changed the first client's terrain selection");
    for (const auto& [id, distance] : p_second->desired_chunks())
        require(state.terrain_loading.requested_chunks().contains(id), "client demand missing from shared generation");
    for (const auto& [id, distance] : first_desired)
        require(state.terrain_loading.requested_chunks().contains(id), "shared generation lost the first client's demand");

    const auto simulation = state.terrain_loading.register_interest();
    state.terrain_loading.set_poi(simulation, 0, first.camera.position);
    release_client_terrain_interest(first, state);
    release_client_terrain_interest(second, state);
    update_terrain_loading(state, workers);
    require(state.terrain_loading.requested_chunks() == first_requests,
            "client release discarded simulation terrain demand");
    state.terrain_loading.remove_poi(simulation, 0);
    update_terrain_loading(state, workers);
    require(state.terrain_loading.requested_chunks().empty(), "removing the final POI retained generation demand");
    state.terrain_loading.remove_interest(simulation);
    update_terrain_loading(state, workers);
    require(!state.terrain_loading.find_interest(simulation), "simulation terrain interest was not released");
    log_info("client terrain self-check: independent views, shared generation demand, release, and fixed-tick separation passed");
}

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
    state.object_registry.sync_render_transforms(scene, alpha);
    if (const auto* p_interest = state.terrain_loading.find_interest(client.terrain_interest))
        client.terrain_renderer.update(engine, scene, workers, state.terrain_world, *p_interest);

    const VkExtent2D extent = window.extent();
    ui_renderer.submit(ui_tree, ui_tree.root(), engine.begin_frame_uploads(), scene, p_canvas);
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
