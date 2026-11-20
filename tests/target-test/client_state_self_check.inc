auto run_ship_presentation_self_check() -> void {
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
    update_client_ship_controls(client, replica, *session, input, 1.0f / 60, false);
    require(client.piloting && replica.ships().ships.empty(), "spawn bypassed the server");
    for (int i = 0; i < 12; ++i) {
        session->pump(workers);
        session->tick_local(1.0f / 60);
        session->pump(workers);
    }
    input.clear_all();
    update_client_ship_controls(client, replica, *session, input, 1.0f / 60, false);
    require(client.displayed_ships.size() == 1 && !replica.has_physics(), "presentation did not use server ship state");
    require(client.ship_render_time <= replica.ships().time - 0.08, "presentation clock lost its interpolation delay");
    const auto& shown = client.displayed_ships[0];
    require(glm::length(client.camera.position - shown.position - glm::dvec3{
                                                                      shown.rotation * glm::vec3{0, 3, 9}
    }) < 1e-6,
            "chase camera did not follow displayed pose");
    const auto authoritative = net::encode(replica.ships());
    input.set_key(GLFW_KEY_F10, true);
    input.set_key(GLFW_KEY_W, true);
    const auto camera = client.camera.position;
    update_client_ship_controls(client, replica, *session, input, 1.0f / 60, false);
    require(!client.piloting && client.camera.position != camera, "spectator transition/navigation failed");
    require(net::encode(replica.ships()) == authoritative, "client navigation mutated authoritative ship state");
    input.clear_all();
    client.piloting = true;
    input.set_key(GLFW_KEY_W, true);
    for (int i = 0; i < 18; ++i) {
        update_client_ship_controls(client, replica, *session, input, 1.0f / 60, true);
        session->pump(workers);
        session->tick_local(1.0f / 60);
        session->pump(workers);
    }
    require(glm::length(replica.ships().ships[0].linear_velocity) < 1e-6f, "modal input moved the ship");
    input.clear_all();
    input.set_key(GLFW_KEY_DELETE, true);
    update_client_ship_controls(client, replica, *session, input, 1.0f / 60, false);
    for (int i = 0; i < 12; ++i) {
        session->pump(workers);
        session->tick_local(1.0f / 60);
        session->pump(workers);
    }
    input.clear_all();
    update_client_ship_controls(client, replica, *session, input, 1.0f / 60, false);
    require(client.displayed_ships.empty() && !replica.has_physics(), "despawn left a client ship/body");
    release_client_terrain_interest(client, replica);
    log_info("ship presentation check: server-only spawn/motion/despawn, camera, spectator and modal controls passed");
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
