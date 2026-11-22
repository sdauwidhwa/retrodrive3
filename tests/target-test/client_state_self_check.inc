#include "ui/dom_layout.hpp"
#include "ui/gameplay_asset_explorer.hpp"

auto run_vessel_presentation_self_check(const std::filesystem::path& assets) -> void {
    const auto  require = [](bool value, const char* message) { if (!value) throw std::runtime_error(message); };
    thread_pool workers{size_t{0}, 0, 15};
    auto        session = net::client_session::local(7);
    for (int i = 0; i < 5 && !session->ready(); ++i)
        session->pump(workers);
    require(session->ready(), "presentation session handshake failed");
    auto&        replica = session->state();
    client_state client;
    initialize_client_state(client, replica, session->player());
    input_state input;
    input.set_key(GLFW_KEY_F9, true);
    update_client_gameplay(client, replica, *session, input, 1.0f / 60, false);
    require(client.build_on_spawn && client.focus == gameplay_focus{player_game_control_mode::spectator} && replica.vessels().vessels.empty(), "spawn bypassed the server");
    for (int i = 0; i < 12; ++i) {
        session->pump(workers);
        session->tick_local(1.0f / 60);
        session->pump(workers);
    }
    input.clear_all();
    update_client_gameplay(client, replica, *session, input, 1.0f / 60, false);
    require(client.displayed_vessels.size() == 1 && !replica.has_physics(), "presentation did not use server vessel state");
    require(client.vessel_render_time <= replica.vessels().time - 0.08, "presentation clock lost its interpolation delay");
    const auto shown = client.displayed_vessels[0];
    require(client.focus == gameplay_focus{player_game_control_mode::build, shown.id} && shown.position == glm::dvec3{0, 2, 5}, "spectator spawn did not enter construction at camera position");
    input.set_mouse_position({400, 300});
    input.set_key(GLFW_KEY_LEFT_SHIFT, true);
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, true);
    update_vessel_builder(client, *session, input, {800, 600}, 1.f / 60, false);
    require(client.preview_valid && client.preview && client.preview->kind == part_kind::main_engine, "cursor did not preview centered engine");
    for (int i = 0; i < 12; ++i) {
        session->pump(workers);
        session->tick_local(1.f / 60);
        session->pump(workers);
    }
    require(replica.vessels().vessels.front().group->parts.size() == 2, "cursor click did not weld engine");
    input.clear_all();
    input.set_key(GLFW_KEY_F10, true);
    update_client_gameplay(client, replica, *session, input, 1.f / 60, false);
    require(client.focus == gameplay_focus{player_game_control_mode::pilot, shown.id}, "build to pilot transition failed");
    require(glm::length(client.camera.position - shown.position - glm::dvec3{
                                                                      shown.rotation * glm::vec3{0, 3, 9}
    }) < 1e-6,
            "chase camera did not follow displayed pose");
    input.clear_all();
    const auto authoritative = net::encode(replica.vessels());
    input.set_key(GLFW_KEY_F10, true);
    input.set_key(GLFW_KEY_W, true);
    const auto camera = client.camera.position;
    update_client_gameplay(client, replica, *session, input, 1.0f / 60, false);
    require(client.focus == gameplay_focus{player_game_control_mode::spectator} && client.camera.position != camera, "spectator transition/navigation failed");
    require(net::encode(replica.vessels()) == authoritative, "client navigation mutated authoritative vessel state");
    client_state observer;
    initialize_client_state(observer, replica, client.player + 1);
    require(!select_gameplay_focus(observer, replica, {player_game_control_mode::pilot, shown.id}), "another player could pilot the vessel");
    require(select_gameplay_focus(observer, replica, {player_game_control_mode::spectator, shown.id}), "observer could not follow a visible vessel");
    require(client.focus == gameplay_focus{player_game_control_mode::spectator}, "view choice leaked between clients");
    release_client_terrain_interest(observer, replica);

    input.clear_all();
    gameplay_asset_explorer explorer;
    dom_interaction_state   interaction;
    const auto              atlas = unifont_atlas::load(assets / "Unifont_Full_Map.png");
    const glm::vec2         extent{800, 600};
    const auto              layout_explorer = [&](std::span<const vessel_state> vessels) {
        explorer.prepare(replica.allowed_control_modes, client.player, vessels, client.focus, extent, interaction);
        layout_tree(explorer.tree, explorer.tree.root(), extent, atlas);
    };
    layout_explorer(replica.vessels().vessels);
    // Place the pointer inside the real laid-out pilot row, then use keyboard focus to select RTS.
    bool found_pilot = false;
    for (float y = 0; y < extent.y; ++y) {
        const glm::vec2 point{40, y};
        const auto*     hit = explorer.tree.get(hit_test(explorer.tree, explorer.tree.root(), point));
        if (hit && hit->text.starts_with(U"Pilot vessel ")) {
            input.set_mouse_position(point);
            found_pilot = true;
            break;
        }
    }
    require(found_pilot, "owned vessel missing from explorer layout");
    const auto actions = make_default_ui_action_map();
    for (int i = 0; i < 2; ++i) {
        input.clear_all();
        input.set_key(GLFW_KEY_TAB, true);
        interaction.update(explorer.tree, explorer.tree.root(), input, actions);
    }
    input.clear_all();
    input.set_key(GLFW_KEY_ENTER, true);
    interaction.update(explorer.tree, explorer.tree.root(), input, actions);
    require(explorer.selection == gameplay_focus{player_game_control_mode::rts} && select_gameplay_focus(client, replica, *explorer.selection), "explorer keyboard selection failed");
    explorer.selection.reset();
    layout_explorer(replica.vessels().vessels);
    input.clear_all();
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, true);
    interaction.update(explorer.tree, explorer.tree.root(), input, actions);
    auto replacement = shown;
    ++replacement.id;
    layout_explorer(std::span{&replacement, 1});
    input.new_frame();
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, false);
    interaction.update(explorer.tree, explorer.tree.root(), input, actions);
    require(!explorer.selection, "despawn during a press selected the replacement vessel");
    input.new_frame();
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, true);
    interaction.update(explorer.tree, explorer.tree.root(), input, actions);
    input.new_frame();
    input.set_mouse_button(GLFW_MOUSE_BUTTON_LEFT, false);
    interaction.update(explorer.tree, explorer.tree.root(), input, actions);
    require(explorer.selection == gameplay_focus{player_game_control_mode::pilot, replacement.id}, "explorer click returned the wrong vessel ID");
    input.clear_all();
    input.set_key(GLFW_KEY_D, true);
    input.add_scroll_delta({0, 1});
    const auto start_target = client.camera.target;
    update_client_gameplay(client, replica, *session, input, 1.0f / 60, false);
    require(client.camera.target.x > start_target.x && client.camera.target.y == start_target.y && client.rts_distance < 60.0 &&
                client.camera.position.y > client.camera.target.y,
            "RTS pan/zoom failed");
    const auto rts_camera = client.camera.position;
    update_client_gameplay(client, replica, *session, input, 1.0f / 60, true);
    require(client.camera.position == rts_camera && net::encode(replica.vessels()) == authoritative, "modal RTS input moved the view or simulation");

    input.clear_all();
    require(select_gameplay_focus(client, replica, {player_game_control_mode::pilot, shown.id}), "owner could not select vessel");
    input.set_key(GLFW_KEY_W, true);
    for (int i = 0; i < 18; ++i) {
        update_client_gameplay(client, replica, *session, input, 1.0f / 60, true);
        session->pump(workers);
        session->tick_local(1.0f / 60);
        session->pump(workers);
    }
    require(glm::length(replica.vessels().vessels[0].linear_velocity) < 1e-6f, "modal input moved the vessel");
    input.clear_all();
    input.set_key(GLFW_KEY_UP, true);
    input.set_key(GLFW_KEY_D, true);
    input.set_key(GLFW_KEY_Q, true);
    const auto fly_frame = [&] {
        update_client_gameplay(client, replica, *session, input, 1.f / 60, false);
        session->pump(workers);
        session->tick_local(1.f / 60);
        session->pump(workers);
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    };
    for (int i = 0; i < 30; ++i)
        fly_frame();
    const auto resting = replica.vessels().vessels.front();
    require(glm::length(resting.angular_velocity) < 1e-5f && glm::length(resting.linear_velocity) < 1e-5f, "steering keys moved vessel");
    input.set_key(GLFW_KEY_W, true);
    for (int i = 0; i < 100 && replica.vessels().vessels.front().linear_velocity.z >= -.02f; ++i)
        fly_frame();
    const auto flying = replica.vessels().vessels.front();
    require(flying.linear_velocity.z < -.02f && glm::length(flying.angular_velocity) < 1e-4f, "main-thrust key failed after welding a centered engine");
    require(select_gameplay_focus(client, replica, {player_game_control_mode::build, shown.id}), "could not resume building");
    for (const auto part_id : {2u, 1u}) {
        input.clear_all();
        update_client_gameplay(client, replica, *session, input, 1.f / 60, false);
        const auto& vessel = client.displayed_vessels.front();
        const auto& part = vessel.group->parts.back();
        require(part.id == part_id, "wrong part remained after dismantling");
        const glm::vec3 target = glm::vec3{vessel.position - client.camera.position} + vessel.rotation * part.position;
        const auto clip = client.camera.render_to_clip(extent.x / extent.y, client.camera.position) * glm::vec4{target, 1};
        input.set_mouse_position({extent.x * (.5f + .5f * clip.x / clip.w), extent.y * (.5f - .5f * clip.y / clip.w)});
        input.set_key(GLFW_KEY_DELETE, true);
        update_vessel_builder(client, *session, input, extent, 1.f / 60, false);
        for (int i = 0; i < 12; ++i) {
            session->pump(workers);
            session->tick_local(1.f / 60);
            session->pump(workers);
        }
    }
    input.clear_all();
    update_client_gameplay(client, replica, *session, input, 1.0f / 60, false);
    require(client.displayed_vessels.empty() && client.focus == gameplay_focus{player_game_control_mode::spectator} &&
                !select_gameplay_focus(client, replica, {player_game_control_mode::pilot, shown.id}) && !replica.has_physics(),
            "despawn left a stale focus or body");
    release_client_terrain_interest(client, replica);
    log_info("vessel presentation check: server-only spawn/motion/despawn, camera, spectator and modal controls passed");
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
    initialize_client_state(first, state, state.register_player());
    initialize_client_state(second, state, state.register_player());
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
