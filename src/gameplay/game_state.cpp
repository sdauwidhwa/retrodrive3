#include "gameplay/game_state.hpp"
#include "log/log.hpp"
#include "perf/zone_marker.hpp"

namespace {
auto valid_address(const inventory_address& address) -> bool {
    return address.container.id && std::to_underlying(address.container.kind) < std::to_underlying(container_kind::count);
}
auto valid_item_kind(item_kind kind) -> bool { return serial_valid(kind); }

auto valid_command(const game_command& command) -> bool {
    return std::visit([](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, spawn_vessel_command>) {
            for (int i = 0; i < 3; ++i)
                if (!std::isfinite(value.position[i]) || std::abs(value.position[i]) > 1.0e12)
                    return false;
            return valid_part_pose({.kind = value.part.kind, .rotation = value.rotation, .parameters = value.part.parameters, .wz_rigid = value.part.wz_rigid});
        } else if constexpr (std::is_same_v<T, weld_part_command>) {
            return value.vessel && value.revision && !value.part.id && valid_part_pose(value.part);
        } else if constexpr (std::is_same_v<T, remove_part_command> || std::is_same_v<T, detach_part_command>) {
            return value.vessel && value.revision && value.part;
        } else if constexpr (std::is_same_v<T, attach_part_command>) {
            const float length = glm::dot(value.rotation, value.rotation);
            return value.vessel && value.revision && value.loose && value.loose != value.vessel && std::isfinite(value.position.x + value.position.y + value.position.z) && std::abs(value.position.x) < 1e6f &&
                   std::abs(value.position.y) < 1e6f && std::abs(value.position.z) < 1e6f && std::isfinite(length) && length > 0.5f && length < 2.0f;
        } else if constexpr (std::is_same_v<T, connect_sockets_command>) {
            return value.vessel && value.revision && value.connection.ends[0].part && value.connection.ends[1].part;
        } else if constexpr (std::is_same_v<T, disconnect_socket_command>) {
            return value.vessel && value.revision && value.socket.part;
        } else if constexpr (std::is_same_v<T, despawn_vessel_command>) {
            return value.vessel != 0;
        } else if constexpr (std::is_same_v<T, spawn_character_walker_command>) {
            for (int i = 0; i < 3; ++i)
                if (!std::isfinite(value.position[i]) || std::abs(value.position[i]) > 1.0e12)
                    return false;
            return true;
        } else if constexpr (std::is_same_v<T, despawn_character_walker_command>) {
            return value.character != 0;
        } else if constexpr (std::is_same_v<T, move_item_command>) {
            return value.character && valid_address(value.source) && valid_address(value.destination) && valid_item_kind(value.kind) && value.count && value.count <= k_item_stack_limit;
        } else if constexpr (std::is_same_v<T, craft_recipe_command>) {
            return value.character && serial_valid(value.recipe);
        } else if constexpr (std::is_same_v<T, set_machine_recipe_command>) {
            return value.character && value.vessel && value.part && (!value.recipe || serial_valid(*value.recipe));
        } else if constexpr (std::is_same_v<T, drop_item_command>) {
            return value.character && valid_address(value.source) && valid_item_kind(value.kind) && value.count && value.count <= k_item_stack_limit && value.speed >= 0 && value.speed <= k_throw_speed_limit;
        } else if constexpr (std::is_same_v<T, pick_up_command>) {
            return value.character && value.vessel;
        } else if constexpr (std::is_same_v<T, gather_command>) {
            return value.character != 0;
        } else if constexpr (std::is_same_v<T, hold_item_command>) {
            return value.character && value.hand < hand_side::count && (!value.item || (valid_address(value.item->inventory) && valid_item_kind(value.item->kind)));
        } else if constexpr (std::is_same_v<T, spawn_item_command>) {
            return valid_address(value.destination) && valid_item_kind(value.kind) && value.count && value.count <= k_item_stack_limit && (value.count == 1 || !wz_container(value.kind));
        } else if constexpr (std::is_same_v<T, take_seat_command>) {
            return value.character && !value.vessel == !value.part;
        } else if constexpr (std::is_same_v<T, control_character_walker_command>) {
            const float length = glm::dot(value.look, value.look);
            return value.character && std::isfinite(length) && length > 0.5f && length < 2.0f && std::isfinite(value.move.x) && std::isfinite(value.move.y) &&
                   std::isfinite(value.move.z) && std::ranges::all_of(value.seat_inputs.axes, [](float axis) { return std::isfinite(axis); });
        } else if constexpr (std::is_same_v<T, invite_to_faction_command>) {
            return value.player != 0;
        } else if constexpr (std::is_same_v<T, accept_faction_invitation_command>) {
            return value.faction != 0;
        } else if constexpr (std::is_same_v<T, leave_faction_command>) {
            return true;
        } else if constexpr (std::is_same_v<T, set_faction_stance_command>) {
            return value.faction != 0 && value.stance < faction_stance::count;
        } else {
            if (!std::isfinite(value.center.x) || !std::isfinite(value.center.y) || !std::isfinite(value.center.z) || !std::isfinite(value.radius) || value.radius <= 0)
                return false;
            // Bound edits to a finite root neighborhood and the topology grid's integer domain.
            const double coordinate_limit = (static_cast<double>(std::numeric_limits<int32_t>::max()) - 32.0) * terrain_system::k_junction_grid_cell_size;
            if (value.radius > terrain_system::chunk_span_in_meters(15) ||
                std::abs(value.center.x) + value.radius > coordinate_limit ||
                std::abs(value.center.y) + value.radius > coordinate_limit ||
                std::abs(value.center.z) + value.radius > coordinate_limit)
                return false;
            if constexpr (std::is_same_v<std::decay_t<decltype(value)>, extract_terrain_command>)
                return value.samples_per_axis >= 2 && value.samples_per_axis <= 64;
            else
                return value.operation == terrain_system::terraform_operation::add_solid || value.operation == terrain_system::terraform_operation::remove_solid;
        }
    },
                      command);
}
}

auto game_state::register_player(const player_identity& identity, std::string_view build) -> player_id {
    if (m_replica)
        throw std::logic_error("replica cannot designate player identities");
    if (!same_build(build))
        throw std::invalid_argument("peer build ID does not match");
    if (!valid_player_profile(identity.profile))
        throw std::invalid_argument("invalid player profile name");
    std::scoped_lock lock(m_command_mutex);
    if (m_closed)
        throw std::logic_error("game session is closed");
    for (const auto& [id, registered] : m_registered_players) {
        if (registered.identity != identity)
            continue;
        if (!m_players.emplace(id, 0).second)
            throw std::invalid_argument("player profile already connected");
        publish_factions();
        return id;
    }
    if (!m_next_player)
        throw std::overflow_error("server player identities exhausted");
    const auto id = m_next_player++;
    m_registered_players.emplace(id, registered_player{.identity = identity});
    m_players.emplace(id, 0);
    found_player_faction(id);
    publish_factions();
    return id;
}
auto game_state::disconnect_player(player_id player) -> void {
    std::scoped_lock lock(m_command_mutex);
    m_players.erase(player);
    publish_factions();
    std::erase_if(m_pending_commands, [=](const auto& value) { return value.player == player; });
    std::erase_if(m_results, [=](const auto& value) { return value.player == player; });
}
auto game_state::submit_command(player_id player, command_request request) -> command_receipt {
    std::scoped_lock lock(m_command_mutex);
    if (m_replica)
        throw std::logic_error("replica cannot execute a gameplay command");
    if (m_closed)
        return {.status = command_status::session_closed};
    const auto found = m_players.find(player);
    if (found == m_players.end())
        return {.status = command_status::unknown_player};
    if (!request.sequence || found->second == std::numeric_limits<uint64_t>::max() || request.sequence != found->second + 1)
        return {.status = command_status::invalid_sequence};
    if (!valid_command(request.payload))
        return {.status = command_status::invalid_payload};
    if (m_pending_commands.size() >= 4096 || (is_terrain_command(request.payload) && m_regions.size() + m_pending_commands.size() >= 65536))
        return {.status = command_status::queue_full};
    if (!m_next_command)
        throw std::overflow_error("server command identities exhausted");
    const auto id = m_next_command;
    m_pending_commands.push_back({.id = id, .player = player, .request = std::move(request)});
    ++m_next_command;
    found->second = m_pending_commands.back().request.sequence;
    return {.status = command_status::queued, .id = id};
}
auto game_state::take_command_results(player_id player) -> std::vector<command_result> {
    std::scoped_lock            lock(m_command_mutex);
    std::vector<command_result> results;
    for (auto it = m_results.begin(); it != m_results.end();) {
        if (it->player == player) {
            results.push_back(std::move(*it));
            it = m_results.erase(it);
        } else
            ++it;
    }
    return results;
}
auto game_state::tick_game_head() const -> uint64_t {
    std::scoped_lock lock(m_command_mutex);
    return m_tick_game_head;
}
auto game_state::apply_tick_commands(thread_pool* p_workers) -> bool {
    std::vector<pending_command> commands;
    uint64_t                     tick;
    {
        std::scoped_lock lock(m_command_mutex);
        if (m_closed)
            return false;
        tick = ++m_tick_game_head;
        commands.swap(m_pending_commands);
    }
    perf_zone_cpu zone("game:apply_commands");
    for (const auto& command : commands) {
        {
            std::scoped_lock lock(m_command_mutex);
            if (!m_players.contains(command.player))
                continue;
        }
        command_result                                      result{.id = command.id, .player = command.player, .request_sequence = command.request.sequence, .tick = tick, .status = command_status::applied};
        std::optional<terrain_system::authoritative_region> region;
        const auto&                                         payload = command.request.payload;
        if (std::holds_alternative<spawn_character_walker_command>(payload) || std::holds_alternative<despawn_character_walker_command>(payload) ||
            std::holds_alternative<control_character_walker_command>(payload) || std::holds_alternative<take_seat_command>(payload) || std::holds_alternative<hold_item_command>(payload) ||
            std::holds_alternative<gather_command>(payload)) {
            apply_character_walker_command(command.player, payload, result);
        } else if (std::holds_alternative<move_item_command>(payload) || std::holds_alternative<spawn_item_command>(payload) || std::holds_alternative<craft_recipe_command>(payload) || std::holds_alternative<set_machine_recipe_command>(payload)) {
            apply_inventory_command(command.player, payload, result);
        } else if (std::holds_alternative<drop_item_command>(payload) || std::holds_alternative<pick_up_command>(payload)) {
            apply_loose_item_command(command.player, payload, result);
        } else if (is_faction_command(payload)) {
            apply_faction_command(command.player, payload, result);
        } else if (!is_terrain_command(payload)) {
            apply_vessel_command(command.player, payload, result);
        } else if (!allowed_control_modes.wz_debug_free_camera) {
            result.status = command_status::debug_free_camera_required;
        } else {
            std::visit([&](const auto& value) {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, extract_terrain_command> || std::is_same_v<T, terraform_command>) {
                    terrain_system::terrain_edit edit{.operation = terrain_system::terraform_operation::remove_solid, .center = value.center, .radius = value.radius};
                    if constexpr (std::is_same_v<T, extract_terrain_command>) {
                        result.extraction = m_terrain_world.extract_sphere(value.center, value.radius, value.samples_per_axis, p_workers);
                        result.edit       = result.extraction->edit_id;
                    } else {
                        result.edit    = m_terrain_world.terraform_sphere(value.center, value.radius, value.operation, value.material);
                        edit.operation = value.operation;
                        edit.material  = value.material;
                    }
                    edit.id = result.edit;
                    region  = terrain_system::authoritative_region{.revision = m_terrain_world.edit_revision(), .tick = tick, .minimum = value.center - glm::dvec3{value.radius}, .maximum = value.center + glm::dvec3{value.radius}, .edit = edit};
                }
            },
                       command.request.payload);
        }
        if (!std::holds_alternative<control_character_walker_command>(payload)) {
            const auto level = result.status == command_status::applied ? log_level::message : log_level::error;
            log_gameplay(level, "Command {} from player {} at tick {} (result {}, vessel {}, character {}, terrain edit {})", result.id, result.player, tick, static_cast<int>(result.status), result.vessel, result.character, result.edit);
        }
        std::scoped_lock lock(m_command_mutex);
        if (region)
            m_regions.push_back(*region);
        if (m_players.contains(command.player))
            m_results.push_back(std::move(result));
    }
    return true;
}
auto game_state::close() noexcept -> void {
    {
        std::scoped_lock lock(m_command_mutex);
        m_closed = true;
        m_pending_commands.clear();
        m_results.clear();
        m_players.clear();
    }
    m_session_jobs.cancel_and_wait();
    terrain_loading.close();
    std::scoped_lock lock(m_command_mutex);
    for (auto& tick_group : m_v_group_sim_tick)
        for (auto& physics : tick_group.v_group_sim_physics) {
            physics.vessels.clear();
            physics.character_walkers.clear();
            physics.world.reset();
        }
    m_vessel_history.clear();
    m_vessel_snapshot.vessels.clear();
}
auto gameplay_tick(game_state& state, thread_pool* p_workers) -> void {
    perf_execution_scope execution(perf_execution_kind::tick);
    perf_zone_cpu        zone("gameplay_tick");
    if (state.is_replica())
        throw std::logic_error("a client replica is not a simulation authority");
    if (!state.apply_tick_commands(p_workers))
        return;
    const auto head = state.tick_game_head();
    state.bake_terrain(head, p_workers);
    state.extract_deposits();
    state.merge_groups_sim();
    if (head % state.engine.tick_game_grouping == 0)
        state.split_groups_sim();
    state.step_groups_sim(p_workers);
    state.damage_from_impacts();
    state.apply_shaft_wear();
    state.finish_machine_recipes();
    state.evict_terrain_shapes(head);
    for (auto& tick_group : state.m_v_group_sim_tick)
        tick_group.tick = head;
    state.publish_vessels();
}
auto update_terrain_loading(game_state& state, thread_pool& workers) -> void {
    perf_zone_cpu zone("terrain_loading");
    state.terrain_loading.update(state.m_terrain_world, workers);
}

auto game_state::bake_terrain(uint64_t tick, thread_pool* p_workers) -> void {
    auto regions = m_terrain_world.bake_step(k_terrain_bake_chunks, k_terrain_bake_edits, p_workers, &m_session_jobs);
    if (regions.empty())
        return;
    log_gameplay(log_level::message, "Terrain baked at tick {}: {} boxes, {} edits remain", tick, regions.size(), m_terrain_world.edit_count());
    std::scoped_lock lock(m_command_mutex);
    for (auto& region : regions) {
        region.tick = tick;
        m_regions.push_back(region);
    }
}

auto game_state::regions_since(size_t index) const -> std::vector<terrain_system::authoritative_region> {
    std::scoped_lock lock(m_command_mutex);
    if (index > m_regions.size())
        throw std::out_of_range("terrain region cursor");
    return {m_regions.begin() + static_cast<ptrdiff_t>(index), m_regions.end()};
}
