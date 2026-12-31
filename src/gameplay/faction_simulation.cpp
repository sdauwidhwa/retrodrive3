#include "gameplay/game_state.hpp"

auto game_state::factions() const -> faction_roster {
    std::scoped_lock lock(m_command_mutex);
    return m_faction_roster;
}

auto game_state::apply_server_factions(faction_roster value) -> void {
    if (!m_replica)
        throw std::logic_error("only a replica receives factions");
    std::scoped_lock lock(m_command_mutex);
    if (value.revision > m_faction_roster.revision)
        m_faction_roster = std::move(value);
}

auto game_state::faction_monoliths() const -> const std::vector<faction_monolith>& {
    std::call_once(m_monoliths_generated, [this] { m_faction_monoliths = generate_faction_monoliths(m_terrain_world.seed()); });
    return m_faction_monoliths;
}

auto game_state::world_spawn() const -> glm::dvec3 {
    std::call_once(m_world_spawn_generated, [this] { m_world_spawn = generate_world_spawn(m_terrain_world.seed()); });
    return m_world_spawn;
}

auto game_state::faction_of_player(player_id player) const -> faction_id {
    std::scoped_lock lock(m_command_mutex);
    const auto       found = m_registered_players.find(player);
    return found == m_registered_players.end() ? 0 : found->second.faction;
}

auto game_state::wz_faction_attended(faction_id faction) const -> bool {
    return std::ranges::any_of(m_registered_players, [&](const auto& item) { return item.second.faction == faction && m_players.contains(item.first); });
}

auto game_state::found_player_faction(player_id player) -> faction_id {
    if (m_next_faction == UINT64_MAX)
        throw std::overflow_error("faction identities exhausted");
    auto&      registered = m_registered_players.at(player);
    const auto id         = m_next_faction++;
    m_player_factions.emplace(id, player_faction{.name = registered.identity.profile});
    registered.faction = id;
    return id;
}

// A player faction goes once it has no members and owns nothing.
auto game_state::remove_abandoned_factions() -> void {
    std::set<faction_id> kept;
    for (const auto& [id, registered] : m_registered_players)
        kept.insert(registered.faction);
    for (const auto& tick_group : m_v_group_sim_tick)
        for (const auto& physics : tick_group.v_group_sim_physics) {
            for (const auto& [id, vessel] : physics.vessels)
                kept.insert(vessel.faction);
            for (const auto& [id, walker] : physics.character_walkers)
                kept.insert(walker.faction);
        }
    std::vector<faction_id> removed;
    std::erase_if(m_player_factions, [&](const auto& item) {
        if (kept.contains(item.first))
            return false;
        removed.push_back(item.first);
        return true;
    });
    for (const auto faction : removed) {
        std::erase_if(m_faction_invitations, [&](const faction_invitation& invitation) { return invitation.faction == faction; });
        for (auto& [id, other] : m_player_factions)
            std::erase_if(other.stances, [&](const faction_stance_toward& item) { return item.faction == faction; });
    }
}

auto game_state::publish_factions() -> void {
    faction_roster roster{.revision = m_faction_roster.revision + 1, .factions = m_npc_factions};
    for (const auto& [id, faction] : m_player_factions)
        roster.factions.push_back({.id = id, .name = faction.name, .stances = faction.stances});
    for (const auto& [id, registered] : m_registered_players)
        roster.players.push_back({.id = id, .profile = registered.identity.profile, .faction = registered.faction, .wz_connected = m_players.contains(id)});
    roster.invitations.assign(m_faction_invitations.begin(), m_faction_invitations.end());
    m_faction_roster = std::move(roster);
}

auto game_state::apply_faction_command(player_id player, const game_command& command, command_result& result) -> void {
    std::scoped_lock lock(m_command_mutex);
    auto&            me           = m_registered_players.at(player);
    const auto       move_members = [&](faction_id faction) {
        me.faction = faction;
        for (auto& tick_group : m_v_group_sim_tick)
            for (auto& physics : tick_group.v_group_sim_physics)
                for (auto& [id, walker] : physics.character_walkers)
                    if (walker.player == player)
                        walker.faction = faction;
    };
    const auto members = [&](faction_id faction) { return std::ranges::count(m_registered_players, faction, [](const auto& item) { return item.second.faction; }); };
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, invite_to_faction_command>) {
            const auto target = m_registered_players.find(value.player);
            if (target == m_registered_players.end() || target->second.faction == me.faction) {
                result.status = command_status::invalid_payload;
                return;
            }
            m_faction_invitations.insert({me.faction, value.player});
        } else if constexpr (std::is_same_v<T, accept_faction_invitation_command>) {
            if (!m_faction_invitations.erase({value.faction, player})) {
                result.status = command_status::no_invitation;
                return;
            }
            if (!m_player_factions.contains(value.faction)) {
                result.status = command_status::unknown_faction;
                return;
            }
            const auto old = me.faction;
            move_members(value.faction);
            // The last member brings its faction's vessels along.
            if (!members(old))
                for (auto& tick_group : m_v_group_sim_tick)
                    for (auto& physics : tick_group.v_group_sim_physics)
                        for (auto& [id, vessel] : physics.vessels)
                            if (vessel.faction == old)
                                vessel.faction = value.faction;
            remove_abandoned_factions();
        } else if constexpr (std::is_same_v<T, leave_faction_command>) {
            // A faction's last member stays, so its property is not left without one.
            if (members(me.faction) <= 1) {
                result.status = command_status::invalid_payload;
                return;
            }
            move_members(found_player_faction(player));
        } else if constexpr (std::is_same_v<T, set_faction_stance_command>) {
            const bool wz_npc = std::ranges::contains(m_npc_factions, value.faction, &faction_state::id);
            if (value.faction == me.faction || (!wz_npc && !m_player_factions.contains(value.faction))) {
                result.status = command_status::unknown_faction;
                return;
            }
            if (!wz_npc && value.stance == faction_stance::hostile && !rules.wz_player_versus_player) {
                result.status = command_status::player_versus_player_disabled;
                return;
            }
            auto&      stances = m_player_factions.at(me.faction).stances;
            const auto found   = std::ranges::lower_bound(stances, value.faction, {}, &faction_stance_toward::faction);
            if (found != stances.end() && found->faction == value.faction) {
                if (value.stance == faction_stance::neutral)
                    stances.erase(found);
                else
                    found->stance = value.stance;
            } else if (value.stance != faction_stance::neutral)
                stances.insert(found, {value.faction, value.stance});
        }
    },
               command);
    if (result.status == command_status::applied)
        publish_factions();
}
