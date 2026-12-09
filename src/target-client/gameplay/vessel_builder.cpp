#include "gameplay/client_state.hpp"
#include "input/input_state.hpp"
#include "network/session.hpp"

auto vessel_status_text(command_status status) -> std::string_view {
    switch (status) {
    case command_status::vessel_limit:
        return "You already have a vessel, or the session is full.";
    case command_status::occupied_space:
        return "Another vessel occupies that space.";
    case command_status::outside_physics_area:
        return "This location is too far from the active physics area.";
    case command_status::not_owner:
        return "This vessel belongs to another player.";
    case command_status::building_disabled:
        return "Spectator construction is disabled in this session.";
    case command_status::piloting_disabled:
        return "Piloting is disabled in this session.";
    case command_status::stale_layout:
        return "The vessel changed. Aim and try again.";
    case command_status::invalid_weld:
        return "Weld needs contact, clearance and an available part slot.";
    case command_status::part_required:
        return "Remove attached parts first.";
    case command_status::unknown_vessel:
        return "This vessel no longer exists.";
    case command_status::unknown_character:
        return "This character no longer exists.";
    case command_status::character_limit:
        return "You already have a character, or the session is full.";
    case command_status::queue_full:
        return "The server is busy. Try again.";
    case command_status::invalid_payload:
        return "Position, orientation or throttle is outside the supported range.";
    default:
        return "Vessel command rejected by the server.";
    }
}

auto update_vessel_builder(client_state& client, net::client_session& session, const input_state& input, glm::vec2 viewport, float dt, bool blocked) -> void {
    client.preview.reset();
    if (blocked || client.focus.mode != player_game_control_mode::build || viewport.x <= 0 || viewport.y <= 0)
        return;
    if (input.wz_key_pressed(GLFW_KEY_1))
        client.build_part = part_kind::frame;
    if (input.wz_key_pressed(GLFW_KEY_2))
        client.build_part = part_kind::main_engine;
    const auto      axis = [&](int positive, int negative) { return float(input.wz_key_down(positive)) - float(input.wz_key_down(negative)); };
    const glm::vec3 spin{axis(GLFW_KEY_R, GLFW_KEY_F), axis(GLFW_KEY_Z, GLFW_KEY_X), axis(GLFW_KEY_Q, GLFW_KEY_E)};
    if (glm::dot(spin, spin) > 0)
        client.build_rotation = glm::normalize(glm::angleAxis(dt * 1.6f, glm::normalize(spin)) * client.build_rotation);
    if (input.wz_key_pressed(GLFW_KEY_0))
        client.build_rotation = {1, 0, 0, 0};
    const auto uv = input.mouse_position() / viewport;
    if (uv.x < 0 || uv.x >= 1 || uv.y < 0 || uv.y >= 1)
        return;
    // Unproject the near plane of the same reverse-Z lens, relative to the camera for precision.
    const auto                   inverse    = glm::inverse(client.camera.render_to_clip(viewport.x / viewport.y, client.camera.position));
    const auto                   near_point = inverse * glm::vec4{uv.x * 2 - 1, 1 - uv.y * 2, 1, 1};
    const auto                   ray        = glm::normalize(glm::vec3{near_point} / near_point.w);
    const vessel_state*          nearest    = nullptr;
    std::optional<structure_hit> hit;
    constexpr float              reach = 100.f;
    for (const auto& v : client.displayed_vessels) {
        const auto delta = client.camera.position - v.position;
        if (!v.group || glm::length(delta) > reach + structure_radius(*v.group))
            continue;
        const auto inv = glm::conjugate(v.rotation);
        auto       h   = pick_structure(*v.group, inv * glm::vec3{delta}, inv * ray, hit ? hit->distance : reach);
        if (h && (!hit || h->distance < hit->distance)) {
            nearest = &v;
            hit     = h;
        }
    }
    if (!nearest || nearest->id != client.focus.vessel)
        return;
    client.preview       = place_on_surface(*hit, client.build_part, client.build_rotation, input.wz_shift_down());
    client.preview_valid = can_weld(*nearest->group, *client.preview) && std::ranges::none_of(client.displayed_vessels, [&](const auto& v) {
                               return v.id != nearest->id && overlaps_structure(*client.preview, nearest->position, nearest->rotation, *v.group, v.position, v.rotation);
                           });
    if (input.wz_key_pressed(GLFW_KEY_DELETE)) {
        session.submit(remove_part_command{nearest->id, nearest->layout_revision, hit->part});
        client.build_status.clear();
    } else if (input.wz_mouse_button_pressed(GLFW_MOUSE_BUTTON_LEFT)) {
        if (client.preview_valid) {
            session.submit(weld_part_command{nearest->id, nearest->layout_revision, *client.preview});
            client.build_status.clear();
        } else
            client.build_status = vessel_status_text(command_status::invalid_weld);
    }
}
