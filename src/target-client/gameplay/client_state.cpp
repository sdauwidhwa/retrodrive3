#include "gameplay/client_state.hpp"
#include "gameplay/game_state.hpp"
#include "graphics/asset_manager.hpp"
#include "graphics/cpu/mesh.hpp"
#include "graphics/renderer.hpp"
#include "input/controls.hpp"
#include "log/log.hpp"
#include "network/session.hpp"
#include "perf/zone_marker.hpp"
#include "ui/dom_node.hpp"
#include "ui/dom_render.hpp"

namespace {

constexpr float k_camera_far_z{100000000.0f};
constexpr float k_sprint_multiplier{3.0f};
constexpr float k_sprint_end_threshold{0.1f};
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
auto update_spectator_camera(client_state& client, const input::controls& input, glm::vec2 mouse_delta, float dt) -> void {
    using input::act;
    if (const float scroll_y = input.axis(act::camera_speed).delta; scroll_y != 0.0f) {
        client.spectator_move_speed =
            std::clamp(client.spectator_move_speed * std::pow(k_scroll_speed_step, scroll_y), k_min_move_speed, k_max_move_speed);
    }

    {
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

    const glm::vec3 move = forward * input.axis(act::camera_move_z).value + right * input.axis(act::camera_move_x).value + k_world_up * input.axis(act::camera_move_y).value;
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
    const auto forward  = glm::normalize(glm::vec3{target - client.camera.position});
    client.camera_yaw   = std::atan2(forward.x, forward.z);
    client.camera_pitch = std::clamp(std::asin(std::clamp(forward.y, -1.0f, 1.0f)), -k_pitch_limit, k_pitch_limit);
}

// Places the orbit on the camera's current direction from the asset.
auto orbit_from_camera(client_state& client, glm::dvec3 asset, float radius) -> void {
    const auto   offset   = glm::vec3{client.camera.position - asset};
    const double distance = glm::length(offset);
    if (distance <= 0)
        return;
    client.orbit_yaw      = std::atan2(offset.x, offset.z);
    client.orbit_pitch    = std::clamp(std::asin(std::clamp(offset.y / static_cast<float>(distance), -1.0f, 1.0f)), -k_pitch_limit, k_pitch_limit);
    client.orbit_distance = std::clamp(distance, std::max(1.5, 1.2 * radius), follow_limit(radius));
}

auto update_orbit_camera(client_state& client, const input::controls& input, glm::vec2 mouse_delta, glm::dvec3 asset, float radius) -> void {
    client.orbit_yaw       -= mouse_delta.x * k_look_sensitivity;
    client.orbit_pitch      = std::clamp(client.orbit_pitch + mouse_delta.y * k_look_sensitivity, -k_pitch_limit, k_pitch_limit);
    client.orbit_distance   = std::clamp(client.orbit_distance * std::pow(k_orbit_zoom_step, -input.axis(input::act::camera_zoom).delta), std::max(1.5, 1.2 * radius), follow_limit(radius));
    client.camera.position  = asset + glm::dvec3{forward_from_yaw_pitch(client.orbit_yaw, client.orbit_pitch)} * client.orbit_distance;
    client.camera.target    = asset;
    client.camera.up        = k_world_up;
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
    if (!allows_focus(state.allowed_control_modes, client.player, state.vessels(), choice))
        return false;
    client.build_on_spawn.reset();
    client.focus = choice;
    follow_focus(client);
    client.preview.reset();
    client.build_status.clear();
    if (choice.mode == player_game_control_mode::build)
        client.build_rotation = {1, 0, 0, 0};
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

auto update_client_gameplay(client_state& client, const game_state& state, net::client_session& session, const input::controls& input, float dt) -> void {
    using input::act;
    const bool blocked = !input.scope_active(input::scope_id::game_view);
    const auto latest  = state.vessels();
    // Run the presentation clock behind the server. Catch up after stalls, but never extrapolate.
    if (!client.vessel_clock_started) {
        client.vessel_render_time   = tick_game_to_seconds(latest.tick) - 0.1;
        client.vessel_clock_started = true;
    } else {
        client.vessel_render_time = std::clamp(client.vessel_render_time + dt, tick_game_to_seconds(latest.tick) - 0.1, tick_game_to_seconds(latest.tick));
    }
    client.displayed_vessels           = state.sample_vessels(client.vessel_render_time);
    client.displayed_character_walkers = state.sample_character_walkers(client.vessel_render_time, client.displayed_vessels);
    client.displayed_cargo_crates      = state.sample_cargo_crates(client.vessel_render_time, client.displayed_vessels);
    const auto owned                   = std::ranges::find(latest.vessels, client.player, &vessel_state::owner);
    const auto owned_walker            = std::ranges::find(latest.character_walkers, client.player, &character_walker_state::owner);
    if (!allows_focus(state.allowed_control_modes, client.player, latest, client.focus))
        client.focus = default_gameplay_focus(state.allowed_control_modes);
    // IDs only grow, so the first owned asset above the baseline is the one just created.
    const auto spawned = [&](const auto& assets, auto baseline) {
        return std::ranges::find_if(assets, [&](const auto& asset) { return asset.owner == client.player && asset.id > baseline; });
    };
    if (client.build_on_spawn)
        if (const auto created = spawned(latest.vessels, *client.build_on_spawn); created != latest.vessels.end())
            select_gameplay_focus(client, state, {player_game_control_mode::build, created->id});
    if (client.walk_on_spawn)
        if (const auto created = spawned(latest.character_walkers, *client.walk_on_spawn); created != latest.character_walkers.end()) {
            client.walk_on_spawn.reset();
            select_gameplay_focus(client, state, {.mode = player_game_control_mode::walker, .character = created->id});
        }
    if (input.fired(act::game_create_vessel))
        request_vessel_creation(client, session, latest);
    if (input.fired(act::game_create_crate))
        request_cargo_crate_creation(client, session);
    if (input.fired(act::game_pilot) && owned != latest.vessels.end()) {
        const bool focused_owned = allows_focus(state.allowed_control_modes, client.player, latest, {player_game_control_mode::pilot, client.focus.vessel});
        const auto choice        = client.focus.mode == player_game_control_mode::pilot ? default_gameplay_focus(state.allowed_control_modes)
                                                                                        : gameplay_focus{player_game_control_mode::pilot, focused_owned ? client.focus.vessel : owned->id};
        select_gameplay_focus(client, state, choice);
    }
    if (input.fired(act::game_walker)) {
        if (owned_walker == latest.character_walkers.end())
            request_character_walker_creation(client, session, latest);
        else
            select_gameplay_focus(client, state, client.focus.mode == player_game_control_mode::walker ? default_gameplay_focus(state.allowed_control_modes) : gameplay_focus{.mode = player_game_control_mode::walker, .character = owned_walker->id});
    }
    follow_focus(client);
    if (follows_asset(client.focus) && input.fired(act::camera_detach))
        client.wz_camera_detached = !client.wz_camera_detached;
    const bool                detached   = follows_asset(client.focus) && client.wz_camera_detached;
    const vessel_id           controlled = !blocked && !detached && client.focus.mode == player_game_control_mode::pilot ? client.focus.vessel : 0;
    const character_walker_id walking    = !blocked && !detached && client.focus.mode == player_game_control_mode::walker ? client.focus.character : 0;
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
        session.set_control(control_vessel_command{controlled, std::max(0.f, input.axis(act::pilot_throttle).value)});
    }
    const glm::vec2 mouse_delta{input.axis(act::look_yaw).delta, input.axis(act::look_pitch).delta};
    const auto      shown        = std::ranges::find(client.displayed_vessels, client.focus.vessel, &vessel_state::id);
    const auto      walker       = std::ranges::find(latest.character_walkers, client.focus.character, &character_walker_state::id);
    const auto      walker_shown = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id);
    const bool      wz_walker    = client.focus.mode == player_game_control_mode::walker && walker != latest.character_walkers.end() && walker_shown != client.displayed_character_walkers.end();
    if (wz_walker && (client.walker_look_character != walker->id || client.walker_reference_epoch != walker->reference_epoch)) {
        client.walker_look_character  = walker->id;
        client.walker_reference_epoch = walker->reference_epoch;
        client.walker_yaw             = walker->yaw;
        client.walker_pitch           = walker->pitch;
    }
    std::optional<glm::dvec3> followed;
    float                     radius = 1;
    if (wz_walker)
        followed = walker_shown->position;
    else if (shown != client.displayed_vessels.end()) {
        followed = shown->position;
        radius   = structure_radius(*shown->group);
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

    if (followed && detached) {
        client.camera.up = k_world_up;
        update_spectator_camera(client, input, mouse_delta, dt);
        follow_asset(client, *followed, radius);
    } else if (wz_walker) {
        client.walker_yaw   = std::remainder(client.walker_yaw - mouse_delta.x * k_look_sensitivity, 2 * std::numbers::pi_v<float>);
        client.walker_pitch = std::clamp(client.walker_pitch - mouse_delta.y * k_look_sensitivity, -1.5f, 1.5f);
        const glm::vec3 move{input.axis(act::walker_move_x).value, input.axis(act::walker_move_y).value, input.axis(act::walker_move_z).value};
        if (walking)
            session.set_control(control_character_walker_command{.character = walking, .move = move, .yaw = client.walker_yaw, .pitch = client.walker_pitch, .reference_epoch = client.walker_reference_epoch});
        const auto reference   = walker_shown->reference;
        const auto eye         = walker_shown->position + glm::dvec3{
                                                              reference * glm::vec3{0, k_character_walker_eye_height, 0}
        };
        client.camera.position = eye;
        client.camera.target   = eye + glm::dvec3{reference * forward_from_yaw_pitch(client.walker_yaw, client.walker_pitch)};
        client.camera.up       = reference * k_world_up;
        look_at(client, client.camera.target);
    } else if (followed) {
        update_orbit_camera(client, input, mouse_delta, *followed, radius);
    } else if (client.focus.mode == player_game_control_mode::spectator) {
        client.camera.up = k_world_up;
        update_spectator_camera(client, input, mouse_delta, dt);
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

auto request_vessel_creation(client_state& client, net::client_session& session, const vessel_snapshot& latest) -> void {
    if (client.build_on_spawn)
        return;
    leave_for_creation(client);
    session.submit(spawn_vessel_command{client.camera.position});
    client.build_on_spawn = highest_id(latest.vessels);
    client.build_status   = "Creating vessel here...";
}

auto request_character_walker_creation(client_state& client, net::client_session& session, const vessel_snapshot& latest) -> void {
    if (client.walk_on_spawn)
        return;
    leave_for_creation(client);
    session.submit(spawn_character_walker_command{client.camera.position});
    client.walk_on_spawn = highest_id(latest.character_walkers);
    client.build_status  = "Creating character here...";
}

auto request_cargo_crate_creation(client_state& client, net::client_session& session) -> void {
    const auto ahead = client.camera.target - client.camera.position;
    const auto reach = glm::length(ahead) > 0 ? glm::normalize(ahead) * double{k_cargo_crate_spawn_reach} : glm::dvec3{};
    session.submit(spawn_cargo_crate_command{client.camera.position + reach});
}

auto request_cargo_crate_removal(client_state& client, net::client_session& session, const vessel_snapshot& latest) -> void {
    if (latest.cargo_crates.empty())
        return;
    session.submit(despawn_cargo_crate_command{latest.cargo_crates.back().id});
    client.build_status = "Removing the newest crate...";
}

auto request_sample_items(client_state& client, net::client_session& session, const vessel_snapshot& latest) -> void {
    if (latest.cargo_crates.empty())
        return;
    const inventory_address hold{
        {container_kind::cargo_crate, latest.cargo_crates.back().id},
        0
    };
    for (const auto& [kind, count] : {
             std::pair{item_kind::backpack,      1u},
             {item_kind::tactical_vest, 1u},
             {item_kind::ration_pack,   6u},
             {item_kind::tool_kit,      1u},
             {item_kind::flour_sack,    1u}
    })
        session.submit(spawn_item_command{.destination = hold, .kind = kind, .count = count});
    client.build_status = "Filling the newest crate...";
}

auto aimed_cargo_crate(const client_state& client, const vessel_snapshot& latest) -> cargo_crate_id {
    const auto walker = std::ranges::find(latest.character_walkers, client.player, &character_walker_state::owner);
    const auto ahead  = client.camera.target - client.camera.position;
    if (walker == latest.character_walkers.end() || glm::length(ahead) <= 0)
        return 0;
    const auto     direction = glm::normalize(ahead);
    cargo_crate_id aimed{};
    double         nearest = std::numeric_limits<double>::infinity();
    for (const auto& shown : client.displayed_cargo_crates) {
        const auto crate = std::ranges::find(latest.cargo_crates, shown.id, &cargo_crate_state::id);
        if (crate == latest.cargo_crates.end() || glm::length(crate->position - walker->position) > k_inventory_reach)
            continue;
        const auto offset = shown.position - client.camera.position;
        const auto along  = glm::dot(offset, direction);
        if (along > 0 && along < nearest && glm::length(offset - direction * along) <= 1.5 * k_cargo_crate_half_extent) {
            nearest = along;
            aimed   = shown.id;
        }
    }
    return aimed;
}

auto aimed_station(const client_state& client) -> std::optional<std::pair<vessel_id, structure_part_id>> {
    const auto walker = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id);
    const auto ahead  = client.camera.target - client.camera.position;
    if (client.focus.mode != player_game_control_mode::walker || walker == client.displayed_character_walkers.end() || glm::length(ahead) <= 0)
        return std::nullopt;
    constexpr float                                        k_reach   = 3.0f;
    const auto                                             direction = glm::vec3{glm::normalize(ahead)};
    std::optional<std::pair<vessel_id, structure_part_id>> aimed;
    float                                                  nearest = k_reach;
    for (const auto& v : client.displayed_vessels) {
        const auto delta = client.camera.position - v.position;
        if (!v.group || glm::length(delta) > k_reach + structure_radius(*v.group))
            continue;
        const auto inverse = glm::conjugate(v.rotation);
        const auto hit     = pick_structure(*v.group, inverse * glm::vec3{delta}, inverse * direction, nearest);
        if (!hit)
            continue;
        const auto part   = std::ranges::find(v.group->parts, hit->part, &structure_part::id);
        const auto handle = part != v.group->parts.end() ? station_position(*part) : std::nullopt;
        if (!handle || glm::distance(walker->position, v.position + glm::dvec3{v.rotation * *handle}) > k_character_walker_station_reach + 0.2f)
            continue;
        nearest = hit->distance;
        aimed   = std::pair{v.id, hit->part};
    }
    return aimed;
}

auto displayed_station(const client_state& client, const character_walker_state& walker) -> std::optional<std::pair<const vessel_state*, const structure_part*>> {
    const auto vessel = std::ranges::find(client.displayed_vessels, walker.station_vessel, &vessel_state::id);
    if (!walker.station_vessel || vessel == client.displayed_vessels.end() || !vessel->group)
        return std::nullopt;
    const auto part = std::ranges::find(vessel->group->parts, walker.station_part, &structure_part::id);
    if (part == vessel->group->parts.end())
        return std::nullopt;
    return std::pair{&*vessel, &*part};
}
