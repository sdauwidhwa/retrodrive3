#include "gameplay/client_state.hpp"
#include "gameplay/orientation.hpp"
#include "gameplay/wind.hpp"
#include "input/controls.hpp"
#include "network/session.hpp"
#include "ui/build_window.hpp"

auto vessel_status_text(command_status status) -> std::string_view {
    switch (status) {
    case command_status::vessel_limit:
        return "The session has reached its vessel limit.";
    case command_status::occupied_space:
        return "Something already occupies that space.";
    case command_status::not_owner:
        return "This vessel belongs to another player.";
    case command_status::debug_free_camera_required:
        return "That needs the debug free camera, which this session does not allow.";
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
    case command_status::no_seat:
        return "That part has no such seat.";
    case command_status::seat_taken:
        return "Someone is already on that seat.";
    case command_status::invalid_connection:
        return "That connection breaks the building rules.";
    case command_status::unknown_connection:
        return "That connection is gone.";
    case command_status::foundation_off_ground:
        return "A foundation must touch the ground.";
    case command_status::storage_not_empty:
        return "Empty it first: it holds items.";
    case command_status::not_loose:
        return "Only a loose single part can be attached.";
    case command_status::already_loose:
        return "It is already loose.";
    case command_status::missing_materials:
        return "Not enough materials in reach.";
    case command_status::no_crafting_environment:
        return "That recipe needs a tool or a station in reach.";
    case command_status::no_builder_in_reach:
        return "None of your characters is close enough to build there.";
    case command_status::no_construction_recipe:
        return "No recipe builds that part.";
    case command_status::built_in_place_only:
        return "That recipe makes a part with parameters: build it in place.";
    case command_status::not_storable:
        return "That part has no stored form: it has parameters.";
    case command_status::not_buildable:
        return "Loose items can't be built, built onto or attached; pick them up instead.";
    case command_status::hands_busy:
        return "Both hands are busy carrying something bulky; put it down first.";
    case command_status::wrong_hand:
        return "That item can't be held in that hand.";
    case command_status::not_holdable:
        return "Only held items in quick inventories (pockets, holsters, pouches) can be taken in hand.";
    case command_status::hinge_turned:
        return "Straighten the hinge first: the part would join bodies that have turned apart.";
    case command_status::queue_full:
        return "The server is busy. Try again.";
    case command_status::invalid_payload:
        return "Position, orientation or throttle is outside the supported range.";
    default:
        return "Vessel command rejected by the server.";
    }
}

namespace {
// What placing the part at the site will take, as the authority decides it
// (docs/construction.md#building-from-materials); empty while construction is free.
auto construction_readout(const client_state& client, const game_state& state, const structure_part& part, glm::dvec3 site) -> std::string {
    if (state.rules.wz_free_construction)
        return {};
    const auto&                   walking   = character_walker_capabilities_of();
    const character_walker_state* p_builder = nullptr;
    double                        best      = walking.build_reach;
    for (const auto& walker : client.displayed_character_walkers)
        if (const auto distance = glm::length(walker.position - site); walker.player == client.player && walker.inventories && distance <= best) {
            best      = distance;
            p_builder = &walker;
        }
    if (!p_builder)
        return fmt::format("Materials: none of your characters is within {:.0f} m to build it.", walking.build_reach);
    std::vector<const std::vector<inventory_instance>*> sources{p_builder->inventories.get()};
    for (const auto& vessel : client.displayed_vessels)
        if (vessel.posed && vessel.inventories)
            for (const auto& entry : *vessel.inventories)
                if (const auto stored = std::ranges::find(vessel.posed->parts, entry.part, &structure_part::id); stored != vessel.posed->parts.end() && wz_shared_storage(stored->kind) && glm::length(vessel.position + glm::dvec3{vessel.rotation * stored->position} - p_builder->position) <= walking.inventory_reach)
                    sources.push_back(&entry.inventories);
    const auto have = [&](item_kind kind) {
        uint64_t total{};
        for (const auto* p_source : sources)
            total += inventory_loose_count(*p_source, kind);
        return total;
    };
    if (const auto item = game_content().part_items[part.kind.value]; item && std::ranges::any_of(sources, [&](const auto* p_source) { return inventory_holds_kind(*p_source, *item); }))
        return fmt::format("Materials: a stored {} near character {}.", part_definition(part.kind).name, p_builder->id);
    const auto  scale = construction_scale(part);
    std::string lacking;
    for (const auto& recipe : game_content().recipes) {
        if (!wz_recipe_builds(recipe, part.kind))
            continue;
        std::string needs, missing;
        for (const auto& input : recipe.inputs) {
            const auto kind   = recipe_stack_item(input);
            const auto count  = construction_count(input.count, scale);
            const auto held   = have(kind);
            needs            += fmt::format("{}{} × {}", needs.empty() ? "" : ", ", count, item_definition_of(kind).name);
            if (held < count)
                missing += fmt::format("{}{} more {}", missing.empty() ? "" : ", ", count - held, item_definition_of(kind).name);
        }
        if (missing.empty())
            return fmt::format("Materials: {} near character {} ({}).", needs, p_builder->id, recipe.name);
        if (lacking.empty())
            lacking = fmt::format("Materials: {} ({}); character {} lacks {}.", needs, recipe.name, p_builder->id, missing);
    }
    return lacking.empty() ? std::string{"Materials: no recipe builds this part."} : lacking;
}
// How well a rotor placed there would catch the wind; empty for other parts.
auto wind_readout(const game_state& state, const structure_part& part, glm::dvec3 site, glm::quat rotation) -> std::string {
    const auto* p_propeller = find_module<shaft_propeller_module>(part_definition(part.kind));
    if (!p_propeller)
        return {};
    const auto seed  = state.terrain_world().seed();
    const auto point = site + glm::dvec3{rotation * p_propeller->application_point};
    const auto wind  = wind_at(seed, point, terrain_system::environment_at(seed, point));
    const auto speed = glm::length(wind);
    if (p_propeller->head_axis != glm::vec3{})
        return fmt::format("Wind: {:.1f} m/s at the rotor, whose head turns to face it.", speed);
    return fmt::format("Wind: {:.1f} m/s at the rotor, {:.0f}% of it through the rotor.", speed, speed > 0 ? 100 * std::abs(glm::dot(wind, rotation * p_propeller->thrust_direction)) / speed : 0.0f);
}
auto append_line(std::string& text, std::string_view line) -> void {
    if (!line.empty())
        text += text.empty() ? std::string{line} : fmt::format("\n{}", line);
}

auto update_connection_builder(client_state& client, net::client_session& session, const input::controls& input, const vessel_state& vessel, connection_kind kind, glm::vec3 origin, glm::vec3 ray) -> void {
    using input::act;
    constexpr float reach  = 100.f;
    const auto&     layout = *vessel.posed;
    if (client.connection_start) {
        const auto pose = find_socket(layout, *client.connection_start);
        if (!pose || pose->kind != kind || socket_taken(layout, *client.connection_start))
            client.connection_start.reset();
    }
    client.aimed_socket                 = pick_socket(layout, kind, origin, ray, reach);
    const auto         aimed_connection = pick_connection(layout, kind, origin, ray, reach);
    connection_problem problem          = connection_problem::none;
    if (client.connection_start && client.aimed_socket && *client.aimed_socket != *client.connection_start) {
        client.preview_connection = structure_connection{
            {*client.connection_start, *client.aimed_socket}
        };
        problem              = check_connection(layout, *client.preview_connection, session.state().engine.connections_per_vessel);
        client.preview_valid = problem == connection_problem::none;
    }
    client.build_hint = client.connection_start ? "Click a matching socket, or the first again to cancel." : "Click a free socket.";
    if (problem != connection_problem::none)
        client.build_hint += fmt::format("\n{}", connection_problem_text(problem));
    if (input.fired(act::build_remove)) {
        if (aimed_connection)
            session.submit(disconnect_socket_command{vessel.id, vessel.layout_revision, layout.connections[aimed_connection->first].ends[0]});
        client.build_status.clear();
    } else if (input.fired(act::build_weld)) {
        client.build_status.clear();
        if (!client.connection_start)
            client.connection_start = client.aimed_socket;
        else if (!client.aimed_socket || *client.aimed_socket == *client.connection_start)
            client.connection_start.reset();
        else if (client.preview_valid) {
            session.submit(connect_sockets_command{vessel.id, vessel.layout_revision, *client.preview_connection});
            client.connection_start.reset();
        }
    }
}

// Sphere-traced, so a field that overstates distance could step past thin terrain.
auto trace_terrain(const terrain_system::world& terrain, glm::dvec3 origin, glm::vec3 ray, double reach) -> std::optional<glm::dvec3> {
    double travelled{};
    for (int step = 0; step < 256 && travelled < reach; ++step) {
        const auto   point    = origin + glm::dvec3{ray} * travelled;
        const double distance = terrain.sample_signed_distance(point);
        if (distance <= 0.02)
            return point;
        travelled += std::clamp(distance * 0.9, 0.02, 8.0);
    }
    return std::nullopt;
}

// A new vessel's first part stands on gravity, faces away from the camera and turns by the build
// rotation. Aimed at nearby terrain, it rests on it; otherwise it floats ahead of the camera.
auto update_first_part_placement(client_state& client, net::client_session& session, const input::controls& input, glm::vec3 ray, structure_part candidate, const std::optional<glm::dvec3>& builder) -> void {
    using input::act;
    const auto                reach          = character_walker_capabilities_of().build_reach;
    const double              ground_reach   = builder ? glm::distance(client.camera.position, *builder) + reach : 60.0;
    const double              float_distance = builder ? std::min(12.0, ground_reach - reach * 0.5) : 12.0;
    const auto&               state          = session.state();
    const auto&               terrain        = state.terrain_world();
    const auto                gravity        = glm::vec3{terrain_system::environment_at(terrain.seed(), client.camera.position).gravity};
    const auto                up             = glm::length(gravity) > 1e-6f ? -glm::normalize(gravity) : glm::vec3{0, 1, 0};
    const auto                rotation       = glm::normalize(view_toward(glm::vec3{client.camera.target - client.camera.position}, up) * client.build_rotation);
    std::optional<glm::dvec3> ground;
    bool                      wz_terrain_known = true;
    try {
        ground = trace_terrain(terrain, client.camera.position, ray, ground_reach);
    } catch (const terrain_system::authoritative_chunk_pending&) {
        wz_terrain_known = false;
    }
    glm::dvec3 anchor = client.camera.position + glm::dvec3{ray} * float_distance;
    if (ground) {
        float lowest = std::numeric_limits<float>::max();
        for (const auto& piece : part_geometry_of(candidate)->pieces)
            for (const auto& vertex : piece.vertices)
                lowest = std::min(lowest, glm::dot(rotation * vertex, up));
        anchor = *ground - glm::dvec3{up * lowest};
    }
    const bool foundation = find_module<foundation_module>(part_definition(candidate.kind)) != nullptr;
    bool       touches    = false;
    if (foundation && wz_terrain_known)
        try {
            touches = foundation_touches_terrain(terrain, candidate, anchor, rotation);
        } catch (const terrain_system::authoritative_chunk_pending&) {
        }
    client.preview           = candidate;
    client.preview->rotation = rotation;
    client.preview_anchor    = anchor;
    const bool wz_in_reach   = !builder || glm::distance(anchor, *builder) <= reach;
    client.preview_valid     = wz_in_reach && (!foundation || touches) && std::ranges::none_of(client.displayed_vessels, [&](const auto& v) { return v.posed && overlaps_structure(candidate, anchor, rotation, *v.posed, v.position, v.rotation); });
    client.build_hint        = !wz_in_reach ? fmt::format("Out of reach: the character builds within {:.0f} m.", reach) : foundation ? "Click to lay the foundation where it touches the ground."
                                                                                                                                     : "Click to place the first part.";
    append_line(client.build_hint, construction_readout(client, state, candidate, anchor));
    append_line(client.build_hint, wind_readout(state, candidate, anchor, rotation));
    if (input.fired(act::build_weld)) {
        if (client.preview_valid)
            submit_first_part(client, session, state.vessels(), anchor, rotation, candidate);
        else
            client.build_status = !wz_in_reach ? vessel_status_text(command_status::no_builder_in_reach) : foundation && !touches ? vessel_status_text(command_status::foundation_off_ground)
                                                                                                                                  : vessel_status_text(command_status::occupied_space);
    }
}
}

// Where an aimed loose one-part vessel attaches: squared up against the first of the faction's other
// vessels it rests against.
auto find_attachment(const client_state& client, const vessel_state& loose) -> std::optional<std::pair<const vessel_state*, structure_part>> {
    if (!loose.posed || loose.posed->parts.size() != 1)
        return std::nullopt;
    for (const auto& vessel : client.displayed_vessels) {
        if (vessel.id == loose.id || !vessel.posed || vessel.faction != loose.faction)
            continue;
        const auto inverse = glm::conjugate(vessel.rotation);
        auto       part    = loose.posed->parts.front();
        part.position      = inverse * glm::vec3{loose.position + glm::dvec3{loose.rotation * part.position} - vessel.position};
        part.rotation      = glm::normalize(inverse * loose.rotation * part.rotation);
        part.id            = 0;
        if (const auto flush = flush_against(*vessel.posed, part, 0.3f))
            return std::pair{&vessel, *flush};
    }
    return std::nullopt;
}

auto chosen_part_parameters(const client_state& client, part_kind kind) -> std::vector<float> {
    const auto found = client.build_parameters.find(kind);
    return found != client.build_parameters.end() ? found->second : minimum_part_parameters(kind);
}

auto update_vessel_builder(client_state& client, net::client_session& session, const input::controls& input, glm::vec2 viewport, float dt) -> void {
    using input::act;
    client.preview.reset();
    client.preview_anchor.reset();
    client.preview_connection.reset();
    client.aimed_socket.reset();
    client.build_hint.clear();
    if (!client.connection_start)
        client.build_vessel = 0;
    if (!input.scope_active(input::scope_id::mode_build) || !client.wz_building || viewport.x <= 0 || viewport.y <= 0)
        return;
    const auto& palette = build_palette_entries();
    for (size_t slot = 0; slot < k_build_slot_keys && slot < palette.size(); ++slot)
        if (input.fired(static_cast<act>(std::to_underlying(act::build_slot_1) + slot)))
            client.build_choice = palette[slot];
    const auto* p_laid_kind = std::get_if<connection_kind>(&client.build_choice);
    if (!p_laid_kind)
        client.connection_start.reset();
    else
        client.fit_start.reset();
    const glm::vec3 spin{input.axis(act::build_spin_x).value, input.axis(act::build_spin_y).value, input.axis(act::build_spin_z).value};
    if (glm::dot(spin, spin) > 0)
        client.build_rotation = glm::normalize(glm::angleAxis(dt * 1.6f, glm::normalize(spin)) * client.build_rotation);
    if (input.fired(act::build_reset))
        client.build_rotation = {1, 0, 0, 0};
    // While looking, the crosshair aims.
    const bool wz_looking = input.active(act::view_look);
    if (!wz_looking && !input.scope_hovered(input::scope_id::mode_build))
        return;
    const auto pointer_ray = cursor_ray(client, viewport, wz_looking ? viewport * 0.5f : input.mouse_position());
    if (!pointer_ray)
        return;
    const auto                ray = *pointer_ray;
    // A character builds within its reach; the debug free camera anywhere it aims.
    std::optional<glm::dvec3> builder;
    if (client.focus.mode == player_game_control_mode::walker)
        if (const auto walker = std::ranges::find(client.displayed_character_walkers, client.focus.character, &character_walker_state::id); walker != client.displayed_character_walkers.end())
            builder = walker->position;
    const float                  build_reach = character_walker_capabilities_of().build_reach;
    const float                  reach       = builder ? static_cast<float>(glm::distance(client.camera.position, *builder)) + build_reach : 100.f;
    const auto                   in_reach    = [&](glm::dvec3 site) { return !builder || glm::distance(site, *builder) <= build_reach; };
    const vessel_state*          nearest     = nullptr;
    std::optional<structure_hit> hit;
    glm::vec3                    local_origin{}, local_ray{};
    for (const auto& v : client.displayed_vessels) {
        const auto delta = client.camera.position - v.position;
        if (!v.posed || glm::length(delta) > reach + structure_radius(*v.posed))
            continue;
        const auto inv = glm::conjugate(v.rotation);
        auto       h   = pick_structure(*v.posed, inv * glm::vec3{delta}, inv * ray, hit ? hit->distance : reach);
        if (h && (!hit || h->distance < hit->distance)) {
            nearest      = &v;
            hit          = h;
            local_origin = inv * glm::vec3{delta};
            local_ray    = inv * ray;
        }
    }
    if (nearest && nearest->faction != client.faction) {
        client.build_hint = vessel_status_text(command_status::not_owner);
        return;
    }
    if (p_laid_kind) {
        const auto target = std::ranges::find(client.displayed_vessels, client.connection_start ? client.build_vessel : nearest ? nearest->id
                                                                                                                                : vessel_id{},
                                              &vessel_state::id);
        if (target == client.displayed_vessels.end() || !target->posed) {
            client.connection_start.reset();
            client.build_hint = "Aim at a vessel's free socket.";
            return;
        }
        client.build_vessel = target->id;
        const auto inverse  = glm::conjugate(target->rotation);
        update_connection_builder(client, session, input, *target, *p_laid_kind, inverse * glm::vec3{client.camera.position - target->position}, inverse * ray);
        return;
    }
    const auto build_part = std::get<part_kind>(client.build_choice);
    if (!nearest) {
        if (!client.build_on_spawn)
            update_first_part_placement(client, session, input, ray, {.kind = build_part, .parameters = chosen_part_parameters(client, build_part), .wz_rigid = client.build_rigid.contains(build_part)}, builder);
        return;
    }
    client.build_vessel         = nearest->id;
    const auto&          layout = *nearest->posed;
    const structure_part candidate{.kind = build_part, .rotation = client.build_rotation, .parameters = chosen_part_parameters(client, build_part), .wz_rigid = client.build_rigid.contains(build_part)};
    const auto           aimed_end = pick_free_end(layout, local_origin, local_ray, reach);
    if (input.fired(act::build_fit)) {
        client.fit_start    = client.fit_start ? std::nullopt : aimed_end;
        client.fit_vessel   = nearest->id;
        client.build_status = client.fit_start || aimed_end ? "" : "Aim at a free hull end to fit a corridor from it.";
    }
    const bool wz_picking_start = client.wz_build_fit && !client.fit_start && wz_fits_between_mounts(build_part);
    const auto start_pose       = client.fit_start && client.fit_vessel == nearest->id ? find_mount(layout, *client.fit_start) : std::nullopt;
    if (!start_pose)
        client.fit_start.reset();
    std::optional<structure_part> snapped;
    bool                          wz_fitted{};
    if (client.fit_start) {
        client.build_hint   = "Aim at a second free hull end; G again cancels.";
        const auto end_pose = aimed_end && *aimed_end != *client.fit_start ? find_mount(layout, *aimed_end) : std::nullopt;
        snapped             = end_pose ? fit_between_mounts(candidate, *start_pose, *end_pose) : std::nullopt;
        wz_fitted           = snapped && std::ranges::any_of(weld_contacts(layout, *snapped), [&](const auto& weld) { return weld.ends[1].part == aimed_end->part; });
    } else
        snapped = snap_to_mount(layout, local_origin, local_ray, reach, candidate);
    if (wz_picking_start)
        client.build_hint = aimed_end ? "Click to fit the corridor from this end." : "Aim at a free hull end to fit the corridor from.";
    else if (snapped || !client.fit_start)
        client.preview = snapped ? *snapped : place_on_surface(*hit, candidate, client.wz_build_centered || input.active(act::build_center));
    const bool wz_in_reach = !client.preview || in_reach(nearest->position + glm::dvec3{nearest->rotation * client.preview->position});
    client.preview_valid   = client.preview && wz_in_reach && (client.fit_start ? wz_fitted : snapped || !wz_requires_mount(build_part)) && layout.parts.size() < session.state().engine.parts_per_vessel && can_weld(layout, *client.preview) && std::ranges::none_of(client.displayed_vessels, [&](const auto& v) { return v.id != nearest->id && overlaps_structure(*client.preview, nearest->position, nearest->rotation, *v.posed, v.position, v.rotation); });
    if (!wz_in_reach)
        append_line(client.build_hint, fmt::format("Out of reach: the character builds within {:.0f} m.", build_reach));
    else if (client.preview) {
        const auto site = nearest->position + glm::dvec3{nearest->rotation * client.preview->position};
        append_line(client.build_hint, construction_readout(client, session.state(), *client.preview, site));
        append_line(client.build_hint, wind_readout(session.state(), *client.preview, site, nearest->rotation * client.preview->rotation));
    }
    const auto attachment = find_attachment(client, *nearest);
    if (attachment)
        append_line(client.build_hint, fmt::format("{} attaches the {} to vessel {}.", input.keys_text(act::build_attach), part_definition(layout.parts.front().kind).name, attachment->first->id));
    if (input.fired(act::build_remove)) {
        session.submit(remove_part_command{nearest->id, nearest->layout_revision, hit->part});
        client.build_status.clear();
    } else if (input.fired(act::build_attach)) {
        client.build_status.clear();
        if (attachment) {
            const auto& [p_target, part] = *attachment;
            if (can_weld(*p_target->posed, part))
                session.submit(attach_part_command{.vessel = p_target->id, .revision = p_target->layout_revision, .loose = nearest->id, .position = part.position, .rotation = part.rotation});
            else
                client.build_status = vessel_status_text(command_status::invalid_weld);
        } else
            session.submit(detach_part_command{nearest->id, nearest->layout_revision, hit->part});
    } else if (input.fired(act::build_weld)) {
        if (wz_picking_start) {
            client.fit_start    = aimed_end;
            client.fit_vessel   = nearest->id;
            client.build_status = aimed_end ? "" : "Aim at a free hull end to fit a corridor from it.";
        } else if (client.preview_valid) {
            session.submit(weld_part_command{nearest->id, nearest->layout_revision, *client.preview});
            client.build_status.clear();
            client.fit_start.reset();
        } else if (!wz_in_reach)
            client.build_status = vessel_status_text(command_status::no_builder_in_reach);
        else if (client.fit_start)
            client.build_status = client.preview                                 ? "The corridor can't reach that end within its length or angle."
                                  : aimed_end && *aimed_end != *client.fit_start ? "Only straight and bent corridors fit between two ends."
                                                                                 : "Aim at a second free hull end.";
        else
            client.build_status = !snapped && wz_requires_mount(build_part) ? "Aim at a hull port." : vessel_status_text(command_status::invalid_weld);
    }
}
