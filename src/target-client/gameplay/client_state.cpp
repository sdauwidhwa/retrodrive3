#include "gameplay/client_state.hpp"
#include "gameplay/game_content.hpp"
#include "gameplay/game_state.hpp"
#include "gameplay/orientation.hpp"
#include "input/controls.hpp"
#include "log/log.hpp"
#include "network/session.hpp"
#include "perf/zone_marker.hpp"
#include "ui/build_window.hpp"
#include <numbers>

namespace {

constexpr float k_camera_far_z{100000000.0f};
constexpr float k_sprint_multiplier{3.0f};
constexpr float k_sprint_end_threshold{0.1f};
constexpr float k_look_sensitivity{0.0035f}; // radians per pixel of mouse delta
constexpr float k_pitch_limit{1.5533f};      // ~89 degrees — stays just short of vertical, where
                                             // cross(forward, world_up) would degenerate
constexpr float k_roll_speed{1.5f};          // Radians per second.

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
    client.player            = player;
    client.focus             = default_gameplay_focus(state.allowed_control_modes);
    client.faction_monoliths = state.faction_monoliths();
    constexpr glm::dvec3 look_target{0.0, 0.0, 0.0};
    client.camera.position = {0.0, 2.0, 5.0};
    client.camera.far_z    = k_camera_far_z;

    const glm::vec3 forward = glm::normalize(glm::vec3{look_target - client.camera.position});
    client.camera_view      = view_toward(forward, k_world_up);
    client.camera.target    = client.camera.position + glm::dvec3{forward};
    client.camera.up        = k_world_up;
    client.render_origin.update(client.camera.position);

    client.wz_sprint_latched = false;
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
// Mouse right and down turn right and down; positive yaw and pitch turn left and up.
auto look_turn(glm::vec2 mouse_delta, float roll) -> glm::vec3 {
    return {-mouse_delta.x * k_look_sensitivity, -mouse_delta.y * k_look_sensitivity, roll};
}

// Rising follows gravity's up where it holds, and the view's own up in free space.
auto update_spectator_camera(client_state& client, const input::controls& input, glm::vec2 mouse_delta, glm::vec3 gravity, float dt) -> void {
    using input::act;
    if (const float scroll_y = input.axis(act::camera_speed).delta; scroll_y != 0.0f) {
        client.spectator_move_speed =
            std::clamp(client.spectator_move_speed * std::pow(k_scroll_speed_step, scroll_y), k_min_move_speed, k_max_move_speed);
    }
    client.camera_view = level_view(turn_view(client.camera_view, gravity, look_turn(mouse_delta, input.axis(act::camera_roll).value * k_roll_speed * dt)), gravity, dt);

    const glm::vec3 forward = client.camera_view * glm::vec3{0, 0, 1};
    const glm::vec3 right   = client.camera_view * glm::vec3{-1, 0, 0};
    auto            rise    = client.camera_view * k_world_up;
    if (const float alignment = gravity_alignment(gravity); alignment > 0)
        rise = glm::normalize(glm::mix(rise, -glm::normalize(gravity), alignment));

    const glm::vec3 move = forward * input.axis(act::camera_move_z).value + right * input.axis(act::camera_move_x).value + rise * input.axis(act::camera_move_y).value;
    if (input.fired(act::camera_sprint))
        client.wz_sprint_latched = true;
    if (glm::length(move) < k_sprint_end_threshold)
        client.wz_sprint_latched = false;

    if (glm::length(move) > 0.0f) {
        const bool  sprinting   = client.wz_sprint_latched || input.active(act::camera_sprint_hold);
        const float speed       = client.spectator_move_speed * (sprinting ? k_sprint_multiplier : 1.0f);
        client.camera.position += glm::dvec3{move / std::max(1.0f, glm::length(move)) * speed * dt};
    }

    client.camera.target = client.camera.position + glm::dvec3{forward};
    client.camera.up     = client.camera_view * k_world_up;
}

constexpr double k_orbit_zoom_step{1.12};

auto follows_asset(const gameplay_focus& focus) -> bool { return focus.vessel || focus.mode == player_game_control_mode::walker; }

// A new focus starts attached, with its orbit placed on first sight.
auto follow_focus(client_state& client) -> void {
    if (client.camera_focus == client.focus)
        return;
    client.camera_focus       = client.focus;
    client.wz_camera_detached = false;
    client.orbit_distance     = 0;
    client.follow_anchor.reset();
}

auto follow_limit(float radius) -> double { return std::max(50.0, 20.0 * radius); }

auto look_at(client_state& client, glm::dvec3 target) -> void {
    client.camera_view = view_toward(glm::vec3{target - client.camera.position}, client.camera.up);
}

// The fraction of the way from the frame's up to up.
auto turn_up(glm::quat frame, glm::vec3 up, float fraction) -> glm::quat {
    const auto  current = frame * k_world_up;
    auto        axis    = glm::cross(current, up);
    const float angle   = std::atan2(glm::length(axis), glm::dot(current, up));
    if (glm::length(axis) < 1e-6f)
        axis = frame * glm::vec3{1, 0, 0};
    return glm::normalize(glm::angleAxis(angle * fraction, glm::normalize(axis)) * frame);
}

// Places the orbit on the camera's current direction from the asset, in a frame standing on the
// camera's up.
auto orbit_from_camera(client_state& client, glm::dvec3 asset, float radius) -> void {
    const double distance = glm::length(client.camera.position - asset);
    if (distance <= 0)
        return;
    client.orbit_frame    = turn_up({1, 0, 0, 0}, client.camera.up, 1);
    const auto offset     = glm::conjugate(client.orbit_frame) * glm::vec3{client.camera.position - asset};
    client.orbit_yaw      = std::atan2(offset.x, offset.z);
    client.orbit_pitch    = std::clamp(std::asin(std::clamp(offset.y / static_cast<float>(distance), -1.0f, 1.0f)), -k_pitch_limit, k_pitch_limit);
    client.orbit_distance = std::clamp(distance, std::max(1.5, 1.2 * radius), follow_limit(radius));
}

auto update_orbit_camera(client_state& client, const input::controls& input, glm::vec2 mouse_delta, glm::dvec3 asset, float radius, glm::vec3 gravity, float dt) -> void {
    if (const float alignment = gravity_alignment(gravity); alignment > 0)
        client.orbit_frame = turn_up(client.orbit_frame, -glm::normalize(gravity), 1 - std::exp(-dt * alignment * k_view_level_rate));
    client.orbit_yaw       -= mouse_delta.x * k_look_sensitivity;
    client.orbit_pitch      = std::clamp(client.orbit_pitch + mouse_delta.y * k_look_sensitivity, -k_pitch_limit, k_pitch_limit);
    client.orbit_distance   = std::clamp(client.orbit_distance * std::pow(k_orbit_zoom_step, -input.axis(input::act::camera_zoom).delta), std::max(1.5, 1.2 * radius), follow_limit(radius));
    client.camera.position  = asset + glm::dvec3{client.orbit_frame * forward_from_yaw_pitch(client.orbit_yaw, client.orbit_pitch)} * client.orbit_distance;
    client.camera.target    = asset;
    client.camera.up        = client.orbit_frame * k_world_up;
    look_at(client, asset);
}

// Past the limit, the camera keeps last frame's offset from the asset, so it travels along.
auto follow_asset(client_state& client, glm::dvec3 asset, float radius) -> void {
    const double limit = follow_limit(radius);
    if (glm::length(client.camera.position - asset) > limit) {
        auto         offset  = client.camera.position - client.follow_anchor.value_or(asset);
        const double length  = glm::length(offset);
        const auto   forward = client.camera.target - client.camera.position;
        if (length > limit)
            offset *= limit / length;
        client.camera.position = asset + offset;
        client.camera.target   = client.camera.position + forward;
    }
}

} // namespace

auto select_gameplay_focus(client_state& client, const game_state& state, gameplay_focus choice) -> bool {
    if (!allows_focus(state.allowed_control_modes, client.player, client.faction, state.vessels(), choice))
        return false;
    client.build_on_spawn.reset();
    client.focus = choice;
    follow_focus(client);
    client.preview.reset();
    client.build_status.clear();
    client.connection_start.reset();
    if (choice.mode == player_game_control_mode::build)
        client.build_rotation = {1, 0, 0, 0};
    return true;
}

auto extract_gameplay_world_frame(client_state& client, const game_state& state, glm::vec2 viewport) -> gameplay_world_frame {
    perf_zone_cpu        zone("extract_gameplay_world_frame");
    const float          aspect = viewport.y <= 0 ? 1.0f : viewport.x / viewport.y;
    gameplay_world_frame frame{
        .render_origin_world     = client.render_origin.position,
        .render_to_clip          = client.camera.render_to_clip(aspect, client.render_origin.position),
        .camera_render_position  = client.camera.position_relative_to(client.render_origin.position),
        .camera_near_z           = client.camera.near_z,
        .camera_far_z            = client.camera.far_z,
        .vessels                 = client.displayed_vessels,
        .character_walkers       = client.displayed_character_walkers,
        .deposits                = client.displayed_deposits,
        .faction_monoliths       = client.faction_monoliths,
        .focus                   = client.focus,
        .wz_camera_detached      = client.wz_camera_detached,
        .preview                 = client.preview,
        .preview_anchor          = client.preview_anchor,
        .wz_preview_valid        = client.preview_valid,
        .shown_socket_kind       = client.focus.mode == player_game_control_mode::build && std::holds_alternative<connection_kind>(client.build_choice) ? std::optional{std::get<connection_kind>(client.build_choice)} : std::nullopt,
        .connection_start        = client.connection_start,
        .aimed_socket            = client.aimed_socket,
        .preview_connection      = client.preview_connection,
        .p_terrain_world         = &state.terrain_world(),
        .wz_terrain_lod_coloring = client.wz_terrain_lod_coloring,
        .terrain_mesh_algorithm  = client.terrain_mesh_algorithm,
    };
    if (const auto* p_interest = state.terrain_loading.find_interest(client.terrain_interest)) {
        if (!client.terrain_cover || client.terrain_cover_revision != p_interest->revision()) {
            client.terrain_cover          = std::make_shared<const terrain_system::chunk_distance_map>(p_interest->data_ready_chunks());
            client.terrain_cover_revision = p_interest->revision();
        }
        frame.terrain_cover              = client.terrain_cover;
        frame.terrain_interest_key       = p_interest;
        frame.terrain_interest_revision  = p_interest->revision();
        frame.terrain_selection_revision = p_interest->selection_revision();
    }
    return frame;
}

auto update_client_gameplay(client_state& client, const game_state& state, net::client_session& session, const input::controls& input, float dt) -> void {
    using input::act;
    const bool blocked = !input.scope_active(input::scope_id::game_view);
    const auto latest  = state.vessels();
    client.factions    = state.factions();
    const auto* p_me   = find_faction_player(client.factions, client.player);
    client.faction     = p_me ? p_me->faction : 0;
    // Run the presentation clock behind the server. Catch up after stalls, but never extrapolate.
    if (!client.vessel_clock_started) {
        client.vessel_render_time   = state.engine.ticks_to_seconds(latest.tick) - 0.1;
        client.vessel_clock_started = true;
    } else {
        client.vessel_render_time = std::clamp(client.vessel_render_time + dt, state.engine.ticks_to_seconds(latest.tick) - 0.1, state.engine.ticks_to_seconds(latest.tick));
    }
    client.displayed_vessels           = state.sample_vessels(client.vessel_render_time);
    client.displayed_character_walkers = state.sample_character_walkers(client.vessel_render_time, client.displayed_vessels);
    update_client_deposits(client, state);
    if (!allows_focus(state.allowed_control_modes, client.player, client.faction, latest, client.focus))
        client.focus = default_gameplay_focus(state.allowed_control_modes);
    // IDs only grow, so the first owned asset above the baseline is the one just created.
    if (client.build_on_spawn)
        if (const auto created = std::ranges::find_if(latest.vessels, [&](const auto& vessel) { return vessel.faction == client.faction && vessel.id > *client.build_on_spawn; }); created != latest.vessels.end())
            select_gameplay_focus(client, state, {player_game_control_mode::build, created->id});
    if (client.walk_on_spawn)
        if (const auto created = std::ranges::find_if(latest.character_walkers, [&](const auto& walker) { return walker.player == client.player && walker.id > *client.walk_on_spawn; }); created != latest.character_walkers.end()) {
            client.walk_on_spawn.reset();
            select_gameplay_focus(client, state, {.mode = player_game_control_mode::walker, .character = created->id});
        }
    follow_focus(client);
    if (follows_asset(client.focus) && input.fired(act::camera_detach))
        client.wz_camera_detached = !client.wz_camera_detached;
    const bool                detached = follows_asset(client.focus) && client.wz_camera_detached;
    const character_walker_id walking  = !blocked && !detached && client.focus.mode == player_game_control_mode::walker ? client.focus.character : 0;
    // A stop is ordered before the next coalesced control, or replaces unsent control when entering a view or modal.
    const auto                stop     = [&](game_command command) {
        if (walking)
            session.submit(std::move(command));
        else
            session.set_control(std::move(command));
    };
    if (client.last_controlled_character && client.last_controlled_character != walking &&
        allows_focus(state.allowed_control_modes, client.player, client.faction, latest, {.mode = player_game_control_mode::walker, .character = client.last_controlled_character}))
        stop(control_character_walker_command{.character = client.last_controlled_character, .look = client.walker_look, .reference_epoch = client.walker_reference_epoch});
    client.last_controlled_character = walking;
    const glm::vec2 mouse_delta{input.axis(act::look_yaw).delta, input.axis(act::look_pitch).delta};
    const auto      shown        = std::ranges::find(client.displayed_vessels, client.focus.vessel, &vessel_state::id);
    const auto      walker       = std::ranges::find(latest.character_walkers, client.focus.character, &character_walker_state::id);
    const auto      walker_shown = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id);
    const bool      wz_walker    = client.focus.mode == player_game_control_mode::walker && walker != latest.character_walkers.end() && walker_shown != client.displayed_character_walkers.end();
    if (!wz_walker)
        client.walker_look_character = 0;
    else if (client.walker_look_character != walker->id) {
        client.walker_look_character  = walker->id;
        client.walker_reference_epoch = walker_shown->reference_epoch;
        client.walker_reference       = walker_shown->reference;
        client.walker_look            = walker_shown->look;
    } else if (client.walker_reference_epoch != walker_shown->reference_epoch) {
        client.walker_look            = glm::normalize(glm::conjugate(walker_shown->reference) * client.walker_reference * client.walker_look);
        client.walker_reference_epoch = walker_shown->reference_epoch;
    }
    std::optional<glm::dvec3> followed;
    float                     radius = 1;
    if (wz_walker)
        followed = walker_shown->position;
    else if (shown != client.displayed_vessels.end()) {
        followed = shown->position;
        radius   = structure_radius(*shown->posed);
    }
    const bool toggled = follows_asset(client.focus) && input.fired(act::camera_detach);
    if (followed && !detached && !wz_walker && (client.orbit_distance <= 0 || toggled)) {
        // A new orbit starts behind and above the vessel; reattaching keeps the camera's direction.
        if (client.orbit_distance <= 0)
            client.camera.position = *followed + glm::dvec3{
                                                     shown->rotation * glm::vec3{0, 3, 9}
            } *
                                                     static_cast<double>(std::max(1.f, radius * .25f));
        orbit_from_camera(client, *followed, radius);
    }

    const auto terrain_gravity = [&](glm::dvec3 position) { return glm::vec3{terrain_system::environment_at(state.terrain_world().seed(), position).gravity}; };
    if (followed && detached) {
        update_spectator_camera(client, input, mouse_delta, terrain_gravity(client.camera.position), dt);
        follow_asset(client, *followed, radius);
    } else if (wz_walker) {
        const auto reference    = walker_shown->reference;
        const auto gravity      = walker_shown->carrier ? reference * walker_shown->gravity : terrain_gravity(walker_shown->position);
        const auto view         = level_view(turn_view(reference * client.walker_look, gravity, look_turn(mouse_delta, input.axis(act::walker_roll).value * k_roll_speed * dt)), gravity, dt);
        client.walker_look      = glm::normalize(glm::conjugate(reference) * view);
        client.walker_reference = reference;
        const glm::vec3 move{input.axis(act::walker_move_x).value, input.axis(act::walker_move_y).value, input.axis(act::walker_move_z).value};
        if (walking) {
            // The server takes the look in its newest frame, which the displayed one trails.
            const auto                    look  = walker->reference_epoch == client.walker_reference_epoch ? client.walker_look : glm::normalize(glm::conjugate(walker->reference) * view);
            const auto                    aimed = input.active(act::walker_extract) ? aimed_extract_target(client, state) : std::nullopt;
            std::optional<extract_target> extract;
            if (const auto* p_deposit = aimed ? std::get_if<const displayed_deposit*>(&*aimed) : nullptr)
                extract = (*p_deposit)->value.id;
            else if (aimed)
                extract = std::get<tree>(*aimed).id;
            seat_input_values seat_inputs;
            for (size_t i = 0; i < k_seat_axes; ++i)
                seat_inputs.axes[i] = input.axis(static_cast<act>(std::to_underlying(act::seat_axis_1) + i)).value;
            for (size_t i = 0; i < k_seat_buttons; ++i)
                if (input.active(static_cast<act>(std::to_underlying(act::seat_button_1) + i)))
                    seat_inputs.buttons |= static_cast<uint8_t>(1u << i);
            session.set_control(control_character_walker_command{.character = walking, .move = move, .look = look, .reference_epoch = walker->reference_epoch, .extract = extract, .seat_inputs = seat_inputs});
        }
        const auto eye         = walker_shown->position + glm::dvec3{
                                                              stance_from_look(view, gravity) * glm::vec3{0, k_character_walker_eye_height, 0}
        };
        client.camera.position = eye;
        client.camera.target   = eye + glm::dvec3{
                                           view * glm::vec3{0, 0, 1}
        };
        client.camera.up       = view * k_world_up;
        client.camera_view     = view;
    } else if (followed) {
        update_orbit_camera(client, input, mouse_delta, *followed, radius, terrain_gravity(*followed), dt);
    } else if (client.focus.mode == player_game_control_mode::spectator || (client.focus.mode == player_game_control_mode::build && !client.focus.vessel)) {
        update_spectator_camera(client, input, mouse_delta, terrain_gravity(client.camera.position), dt);
    }
    if (followed)
        client.follow_anchor = followed;
    client.render_origin.update(client.camera.position);
}

namespace {
auto highest_id(const auto& assets) -> uint64_t {
    uint64_t id{};
    for (const auto& asset : assets)
        id = std::max(id, asset.id);
    return id;
}

// Creation happens at the camera; other views fall back to free spectator from there.
auto leave_for_creation(client_state& client) -> void {
    client.focus = {player_game_control_mode::spectator};
    client.preview.reset();
}
}

auto request_vessel_creation(client_state& client, const game_state& state) -> void {
    if (!client.build_on_spawn)
        select_gameplay_focus(client, state, {player_game_control_mode::build});
}

auto submit_first_part(client_state& client, net::client_session& session, const vessel_snapshot& latest, glm::dvec3 position, glm::quat rotation, const structure_part& part) -> void {
    session.submit(spawn_vessel_command{.position = position, .rotation = rotation, .part = part});
    client.build_on_spawn = highest_id(latest.vessels);
    client.build_status   = "Placing the first part...";
}

auto request_character_walker_creation(client_state& client, net::client_session& session, const vessel_snapshot& latest) -> void {
    if (client.walk_on_spawn)
        return;
    leave_for_creation(client);
    session.submit(spawn_character_walker_command{client.camera.position});
    client.walk_on_spawn = highest_id(latest.character_walkers);
    client.build_status  = "Creating character here...";
}

auto cursor_ray(const client_state& client, glm::vec2 viewport, glm::vec2 point) -> std::optional<glm::vec3> {
    if (viewport.x <= 0 || viewport.y <= 0)
        return std::nullopt;
    const auto uv = point / viewport;
    if (uv.x < 0 || uv.x >= 1 || uv.y < 0 || uv.y >= 1)
        return std::nullopt;
    // Unproject the near plane of the same reverse-Z lens, relative to the camera for precision.
    const auto inverse    = glm::inverse(client.camera.render_to_clip(viewport.x / viewport.y, client.camera.position));
    const auto near_point = inverse * glm::vec4{uv.x * 2 - 1, 1 - uv.y * 2, 1, 1};
    return glm::normalize(glm::vec3{near_point} / near_point.w);
}

auto hovered_world_object_at(const client_state& client, glm::vec2 viewport, glm::vec2 point) -> std::optional<hovered_world_object> {
    const auto ray = cursor_ray(client, viewport, point);
    if (!ray)
        return std::nullopt;
    constexpr float                     k_reach = 500.0f;
    float                               nearest = k_reach;
    std::optional<hovered_world_object> hovered;
    for (const auto& v : client.displayed_vessels) {
        const auto delta = glm::vec3{client.camera.position - v.position};
        if (!v.posed || glm::length(delta) > nearest + structure_radius(*v.posed))
            continue;
        const auto inverse = glm::conjugate(v.rotation);
        if (const auto hit = pick_structure(*v.posed, inverse * delta, inverse * *ray, nearest)) {
            nearest = hit->distance;
            hovered = hovered_vessel_part{v.id, hit->part};
        }
    }
    // Characters by bounding spheres; the camera sits inside the focused character.
    const auto sphere_distance = [&](glm::dvec3 center, float radius) -> std::optional<float> {
        const auto offset = glm::vec3{center - client.camera.position};
        const auto along  = glm::dot(offset, *ray);
        if (along <= 0 || glm::length(offset - *ray * along) > radius)
            return std::nullopt;
        return along;
    };
    for (const auto& walker : client.displayed_character_walkers)
        if (const auto distance = walker.id == client.focus.character ? std::nullopt : sphere_distance(walker.position, k_character_walker_cylinder_half + k_character_walker_radius); distance && *distance < nearest) {
            nearest = *distance;
            hovered = hovered_character_walker{walker.id};
        }
    // Monoliths by their box, entered with the slab method in the box's frame.
    for (const auto& monolith : client.faction_monoliths) {
        const auto inverse = glm::conjugate(monolith.rotation);
        const auto origin  = inverse * glm::vec3{client.camera.position - monolith.center};
        const auto toward  = inverse * *ray;
        float      enter = 0, leave = nearest;
        for (int axis = 0; axis < 3 && enter <= leave; ++axis) {
            const float half = k_faction_monolith_half_extent[axis];
            if (std::abs(toward[axis]) < 1e-6f) {
                if (std::abs(origin[axis]) > half)
                    leave = -1;
                continue;
            }
            const float lower = (-half - origin[axis]) / toward[axis];
            const float upper = (half - origin[axis]) / toward[axis];
            enter             = std::max(enter, std::min(lower, upper));
            leave             = std::min(leave, std::max(lower, upper));
        }
        if (enter <= leave && enter < nearest) {
            nearest = enter;
            hovered = hovered_faction_monolith{monolith.faction};
        }
    }
    return hovered;
}

auto aimed_seat(const client_state& client) -> std::optional<aimed_seat_place> {
    const auto walker = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id);
    const auto ahead  = client.camera.target - client.camera.position;
    if (client.focus.mode != player_game_control_mode::walker || walker == client.displayed_character_walkers.end() || glm::length(ahead) <= 0)
        return std::nullopt;
    constexpr float                 k_reach   = 3.0f;
    const auto                      direction = glm::vec3{glm::normalize(ahead)};
    std::optional<aimed_seat_place> aimed;
    float                           nearest = k_reach;
    for (const auto& v : client.displayed_vessels) {
        const auto delta = client.camera.position - v.position;
        if (!v.posed || glm::length(delta) > k_reach + structure_radius(*v.posed))
            continue;
        const auto inverse = glm::conjugate(v.rotation);
        const auto hit     = pick_structure(*v.posed, inverse * glm::vec3{delta}, inverse * direction, nearest);
        if (!hit)
            continue;
        const auto part = std::ranges::find(v.posed->parts, hit->part, &structure_part::id);
        if (part == v.posed->parts.end())
            continue;
        std::optional<uint16_t> chosen;
        std::pair<bool, double> chosen_rank{};
        for (uint16_t seat = 0;; ++seat) {
            const auto handle = seat_position(*part, seat);
            if (!handle)
                break;
            const auto distance = glm::distance(walker->position, v.position + glm::dvec3{v.rotation * *handle});
            if (distance > character_walker_capabilities_of().seat_reach + 0.2f)
                continue;
            const bool wz_taken = std::ranges::any_of(client.displayed_character_walkers, [&](const character_walker_state& other) { return other.id != walker->id && other.seat_vessel == v.id && other.seat_part == hit->part && other.seat_index == seat; });
            if (const std::pair rank{wz_taken, distance}; !chosen || rank < chosen_rank) {
                chosen      = seat;
                chosen_rank = rank;
            }
        }
        if (!chosen)
            continue;
        nearest = hit->distance;
        aimed   = aimed_seat_place{v.id, hit->part, *chosen};
    }
    return aimed;
}

auto aimed_storage(const client_state& client) -> std::optional<container_ref> {
    const auto walker = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id);
    const auto ahead  = client.camera.target - client.camera.position;
    if (client.focus.mode != player_game_control_mode::walker || walker == client.displayed_character_walkers.end() || glm::length(ahead) <= 0)
        return std::nullopt;
    const auto                   reach     = character_walker_capabilities_of().inventory_reach + 2;
    const auto                   direction = glm::vec3{glm::normalize(ahead)};
    std::optional<container_ref> aimed;
    float                        nearest = reach;
    for (const auto& v : client.displayed_vessels) {
        const auto delta = client.camera.position - v.position;
        if (!v.posed || glm::length(delta) > reach + structure_radius(*v.posed))
            continue;
        const auto inverse = glm::conjugate(v.rotation);
        const auto hit     = pick_structure(*v.posed, inverse * glm::vec3{delta}, inverse * direction, nearest);
        if (!hit)
            continue;
        const auto part = std::ranges::find(v.posed->parts, hit->part, &structure_part::id);
        if (part == v.posed->parts.end() || part_inventory_definitions(part->kind).empty() ||
            glm::distance(walker->position, v.position + glm::dvec3{v.rotation * part->position}) > character_walker_capabilities_of().inventory_reach)
            continue;
        nearest = hit->distance;
        aimed   = container_ref{container_kind::vessel_part, v.id, hit->part};
    }
    return aimed;
}

auto aimed_loose(const client_state& client) -> std::optional<vessel_id> {
    const auto walker = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id);
    const auto ahead  = client.camera.target - client.camera.position;
    if (client.focus.mode != player_game_control_mode::walker || walker == client.displayed_character_walkers.end() || glm::length(ahead) <= 0)
        return std::nullopt;
    const auto               reach     = character_walker_capabilities_of().inventory_reach + 2;
    const auto               direction = glm::vec3{glm::normalize(ahead)};
    std::optional<vessel_id> aimed;
    float                    nearest = reach;
    for (const auto& v : client.displayed_vessels) {
        const auto delta = client.camera.position - v.position;
        if (!v.posed || v.posed->parts.size() != 1 || glm::length(delta) > reach + structure_radius(*v.posed))
            continue;
        const auto& part = v.posed->parts.front();
        if (part.kind != game_content().loose_items && !game_content().part_items[part.kind.value])
            continue;
        const auto inverse = glm::conjugate(v.rotation);
        const auto hit     = pick_structure(*v.posed, inverse * glm::vec3{delta}, inverse * direction, nearest);
        if (!hit || glm::distance(walker->position, v.position + glm::dvec3{v.rotation * part.position}) > character_walker_capabilities_of().inventory_reach)
            continue;
        nearest = hit->distance;
        aimed   = v.id;
    }
    return aimed;
}

auto displayed_seat(const client_state& client, const character_walker_state& walker) -> std::optional<std::pair<const vessel_state*, const structure_part*>> {
    return displayed_seat(client.displayed_vessels, walker);
}
