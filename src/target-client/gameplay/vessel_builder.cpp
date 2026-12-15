#include "gameplay/client_state.hpp"
#include "input/controls.hpp"
#include "network/session.hpp"
#include "ui/build_palette.hpp"

auto vessel_status_text(command_status status) -> std::string_view {
    switch (status) {
    case command_status::vessel_limit:
        return "The session has reached its vessel limit.";
    case command_status::occupied_space:
        return "Something already occupies that space.";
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
        return "The session has reached its character limit.";
    case command_status::unknown_crate:
        return "This crate no longer exists.";
    case command_status::crate_limit:
        return "The session has reached its crate limit.";
    case command_status::unknown_container:
        return "That container is gone.";
    case command_status::out_of_reach:
        return "That container is out of reach.";
    case command_status::item_refused:
        return "That item does not go there.";
    case command_status::container_full:
        return "There is no room for that.";
    case command_status::container_packed:
        return "It is folded. Take it out of its container to fill it.";
    case command_status::stale_inventory:
        return "The inventory changed. Try again.";
    case command_status::no_station:
        return "That part has no station.";
    case command_status::station_taken:
        return "Someone is already on that station.";
    case command_status::queue_full:
        return "The server is busy. Try again.";
    case command_status::invalid_payload:
        return "Position, orientation or throttle is outside the supported range.";
    default:
        return "Vessel command rejected by the server.";
    }
}

auto update_vessel_builder(client_state& client, net::client_session& session, const input::controls& input, glm::vec2 viewport, float dt) -> void {
    using input::act;
    client.preview.reset();
    if (!input.scope_active(input::scope_id::mode_build) || client.focus.mode != player_game_control_mode::build || viewport.x <= 0 || viewport.y <= 0)
        return;
    for (size_t slot = 0; slot < k_build_palette.size(); ++slot)
        if (input.fired(static_cast<act>(std::to_underlying(act::build_slot_1) + slot)))
            client.build_part = k_build_palette[slot];
    const glm::vec3 spin{input.axis(act::build_spin_x).value, input.axis(act::build_spin_y).value, input.axis(act::build_spin_z).value};
    if (glm::dot(spin, spin) > 0)
        client.build_rotation = glm::normalize(glm::angleAxis(dt * 1.6f, glm::normalize(spin)) * client.build_rotation);
    if (input.fired(act::build_reset))
        client.build_rotation = {1, 0, 0, 0};
    if (input.active(act::view_look))
        return;
    const auto uv = input.mouse_position() / viewport;
    if (uv.x < 0 || uv.x >= 1 || uv.y < 0 || uv.y >= 1)
        return;
    // Unproject the near plane of the same reverse-Z lens, relative to the camera for precision.
    const auto                   inverse    = glm::inverse(client.camera.render_to_clip(viewport.x / viewport.y, client.camera.position));
    const auto                   near_point = inverse * glm::vec4{uv.x * 2 - 1, 1 - uv.y * 2, 1, 1};
    const auto                   ray        = glm::normalize(glm::vec3{near_point} / near_point.w);
    const vessel_state*          nearest    = nullptr;
    std::optional<structure_hit> hit;
    glm::vec3                    local_origin{}, local_ray{};
    constexpr float              reach = 100.f;
    for (const auto& v : client.displayed_vessels) {
        const auto delta = client.camera.position - v.position;
        if (!v.group || glm::length(delta) > reach + structure_radius(*v.group))
            continue;
        const auto inv = glm::conjugate(v.rotation);
        auto       h   = pick_structure(*v.group, inv * glm::vec3{delta}, inv * ray, hit ? hit->distance : reach);
        if (h && (!hit || h->distance < hit->distance)) {
            nearest      = &v;
            hit          = h;
            local_origin = inv * glm::vec3{delta};
            local_ray    = inv * ray;
        }
    }
    if (!nearest || nearest->id != client.focus.vessel)
        return;
    const auto snapped   = snap_to_mount(*nearest->group, local_origin, local_ray, reach, client.build_part, client.build_rotation);
    client.preview       = snapped ? *snapped : place_on_surface(*hit, client.build_part, client.build_rotation, input.active(act::build_center));
    client.preview_valid = (snapped || !wz_requires_mount(client.build_part)) && can_weld(*nearest->group, *client.preview) && std::ranges::none_of(client.displayed_vessels, [&](const auto& v) {
                               return v.id != nearest->id && overlaps_structure(*client.preview, nearest->position, nearest->rotation, *v.group, v.position, v.rotation);
                           });
    if (input.fired(act::build_remove)) {
        session.submit(remove_part_command{nearest->id, nearest->layout_revision, hit->part});
        client.build_status.clear();
    } else if (input.fired(act::build_weld)) {
        if (client.preview_valid) {
            session.submit(weld_part_command{nearest->id, nearest->layout_revision, *client.preview});
            client.build_status.clear();
        } else
            client.build_status = !snapped && wz_requires_mount(client.build_part) ? "Aim at a hull port." : vessel_status_text(command_status::invalid_weld);
    }
}
