#include "gameplay/game_content.hpp"
#include "gameplay/game_state.hpp"
#include "gameplay/wind.hpp"
#include <map>
#include <ranges>

namespace {
constexpr float k_resting_speed            = 1e-3f; // rad/s below which a transmission is stored as still.
constexpr float k_overload_wear_per_second = 1;     // Damage a second for each multiple of its rating a part is over by.

auto part_power_of(const structure_layout& layout, structure_part_id part) -> float {
    const auto found = std::ranges::find(layout.parts, part, &structure_part::id);
    return found != layout.parts.end() ? power_factor(found->material.qualities) : 1;
}

auto part_definition_of(const structure_layout& layout, structure_part_id part) -> const structure_part_definition* {
    const auto found = std::ranges::find(layout.parts, part, &structure_part::id);
    return found != layout.parts.end() ? &part_definition(found->kind) : nullptr;
}

// Each new transmission takes its speed from the first of its sockets that turned before, through
// the old transmissions, or through the saved roots alone when there are none.
auto remapped_shafts(const vessel_shafts& old, const std::vector<shaft_transmission>& v_old_transmissions, const std::vector<shaft_transmission>& v_transmissions, const structure_layout& layout) -> vessel_shafts {
    std::map<structure_socket, float> v_socket_speeds;
    for (const auto& [root, speed] : old.speeds) {
        v_socket_speeds.emplace(root, speed);
        if (const auto found = std::ranges::find(v_old_transmissions, root, &shaft_transmission::root); found != v_old_transmissions.end())
            for (size_t i = 0; i < found->v_sockets.size(); ++i)
                v_socket_speeds.emplace(found->v_sockets[i], found->v_factors[i] * speed);
    }
    vessel_shafts out;
    for (const auto& transmission : v_transmissions)
        for (size_t i = 0; i < transmission.v_sockets.size(); ++i)
            if (const auto found = v_socket_speeds.find(transmission.v_sockets[i]); found != v_socket_speeds.end() && transmission.v_factors[i] != 0) {
                out.speeds.push_back({transmission.root, found->second / transmission.v_factors[i]});
                break;
            }
    for (const auto& wind : old.winds)
        if (const auto* p_definition = part_definition_of(layout, wind.part); p_definition && find_module<torsion_spring_module>(*p_definition))
            out.winds.push_back(wind);
    return out;
}
}

auto game_state::relative_air_density(const group_sim_physics& physics, const simulated_vessel& vessel) const -> float {
    const auto position = physics.world->get_world_transform(vessel.body).position;
    return static_cast<float>(terrain_system::environment_at(m_terrain_world.seed(), position).air_density / terrain_system::k_sea_level_air_density);
}

auto game_state::propeller_airflow_of(const physics_world& world, const simulated_vessel& vessel, const structure_part& part, const shaft_propeller_module& propeller) const -> propeller_airflow {
    const auto body     = vessel.body_handle(vessel.bodies.body_of(part.id));
    const auto pose     = world.get_world_transform(body);
    const auto motion   = world.motion(body);
    const auto point    = pose.position + glm::dvec3{pose.rotation * (part.position + part.rotation * propeller.application_point)};
    const auto velocity = glm::vec3{motion.linear_velocity} + glm::cross(motion.angular_velocity, glm::vec3{point - motion.center_of_mass});
    const auto seed     = m_terrain_world.seed();
    const auto airflow  = glm::conjugate(pose.rotation * part.rotation) * (wind_at(seed, point, terrain_system::environment_at(seed, point)) - velocity);
    const auto head     = propeller_head(propeller, airflow);
    return {head, -glm::dot(airflow, head * propeller.thrust_direction)};
}

auto game_state::refresh_transmissions(simulated_vessel& vessel) -> void {
    if (vessel.transmissions_layout == vessel.layout)
        return;
    auto v_transmissions        = shaft_transmissions(*vessel.layout);
    vessel.shafts               = remapped_shafts(vessel.shafts, vessel.v_transmissions, v_transmissions, *vessel.layout);
    vessel.transmissions_layout = vessel.layout;
    vessel.v_transmissions      = std::move(v_transmissions);
}

auto game_state::push_shaft_propellers(const group_sim_physics& physics, simulated_vessel& vessel, vessel_force_sum& sum) const -> void {
    std::optional<float> density;
    for (const auto& transmission : vessel.v_transmissions) {
        const auto speed = std::ranges::find(vessel.shafts.speeds, transmission.root, &shaft_speed::root);
        if (speed == vessel.shafts.speeds.end())
            continue;
        for (const auto& rotor : transmission.v_rotors) {
            const auto part = std::ranges::find(vessel.layout->parts, rotor.part, &structure_part::id);
            if (const auto* p_propeller = find_module<shaft_propeller_module>(part_definition(part->kind))) {
                if (!density)
                    density = relative_air_density(physics, vessel);
                const auto rotor_speed     = speed->speed * rotor.factor;
                const auto [head, advance] = propeller_airflow_of(*physics.world, vessel, *part, *p_propeller);
                const auto thrust          = propeller_load_of(*p_propeller, rotor_speed, advance, *density).thrust;
                // The wind turns a parked vessel's rotor without pushing the vessel.
                if (vessel.wz_parked && thrust * advance < 0)
                    continue;
                push_vessel_force(*physics.world, vessel, sum, vessel.bodies.body_of(part->id), part->rotation * head * p_propeller->thrust_direction * thrust, part->position + part->rotation * head * p_propeller->application_point);
            }
        }
    }
}

// Each transmission's speed is integrated implicitly against its inertia, so stiff springs and
// strong drag stay stable: J (W' - W) = dt (F - B W' - sum k K (a + dt k W')). What each rotor
// takes or gives at the new speed, less what spins it up, passes along the transmission's spanning
// tree; a jam takes whatever is left over.
auto game_state::step_shafts(group_sim_physics& physics) -> void {
    const float dt = engine.tick_seconds();
    for (auto& [id, vessel] : physics.vessels) {
        std::optional<float> density;
        if (vessel.v_transmissions.empty())
            continue;
        const auto    wear = [&](float torque, float rating) { return std::max(0.0f, std::abs(torque) / rating - 1) * k_overload_wear_per_second * dt; };
        vessel_shafts next;
        for (const auto& transmission : vessel.v_transmissions) {
            const auto speed_found = std::ranges::find(vessel.shafts.speeds, transmission.root, &shaft_speed::root);
            const auto speed       = speed_found != vessel.shafts.speeds.end() ? speed_found->speed : 0.0f;
            // Referred to the transmission's speed; force includes a spring's push at its wind.
            struct rotor_load {
                float                        force{}, damping{}, stiffness{};
                float                        angle{};
                const torsion_spring_module* p_spring{};
                float*                       p_work{}; // Of a crafting machine or excavator at work.
                float                        work_damping{};
            };
            std::vector<rotor_load> v_loads(transmission.v_rotors.size());
            for (size_t r = 0; r < transmission.v_rotors.size(); ++r) {
                const auto& rotor      = transmission.v_rotors[r];
                auto&       load       = v_loads[r];
                const auto& definition = *part_definition_of(*vessel.layout, rotor.part);
                const auto  k          = rotor.factor;
                if (const auto* p_crank = find_module<hand_crank_module>(definition); p_crank && p_crank->free_speed > 0) {
                    const auto effort_found = vessel.crank_efforts.find(rotor.part);
                    const auto effort       = effort_found != vessel.crank_efforts.end() ? effort_found->second : 0.0f;
                    // Torque falls from stall to nothing at free speed; a hand cannot follow faster,
                    // and holds its full torque against being driven backward.
                    const auto ahead        = effort * k * speed;
                    if (effort != 0 && ahead < std::abs(effort) * p_crank->free_speed) {
                        load.force += k * effort * p_crank->stall_torque;
                        if (ahead >= 0)
                            load.damping += k * k * std::abs(effort) * p_crank->stall_torque / p_crank->free_speed;
                    }
                }
                if (const auto* p_flywheel = find_module<flywheel_module>(definition))
                    load.damping += k * k * p_flywheel->drag;
                if (const auto* p_machine = find_module<crafting_machine_module>(definition)) {
                    load.damping += k * k * p_machine->drag;
                    if (const auto state = std::ranges::find(vessel.crafting_machines, rotor.part, &crafting_machine_state::part); state != vessel.crafting_machines.end() && wz_machine_working(physics, id, vessel, *state)) {
                        load.p_work        = &state->work;
                        load.work_damping  = k * k * p_machine->load;
                        load.damping      += load.work_damping;
                    }
                }
                if (const auto* p_excavator = find_module<excavator_module>(definition)) {
                    load.damping += k * k * p_excavator->drag;
                    if (const auto state = std::ranges::find(vessel.excavators, rotor.part, &excavator_state::part); state != vessel.excavators.end()) {
                        load.p_work        = &state->work;
                        load.work_damping  = k * k * p_excavator->load;
                        load.damping      += load.work_damping;
                    }
                }
                // Taken at the speed it starts the step with.
                if (const auto* p_propeller = find_module<shaft_propeller_module>(definition)) {
                    if (!density)
                        density = relative_air_density(physics, vessel);
                    const auto air  = propeller_load_of(*p_propeller, k * speed, propeller_airflow_of(*physics.world, vessel, *std::ranges::find(vessel.layout->parts, rotor.part, &structure_part::id), *p_propeller).advance, *density);
                    load.force     += k * air.drive;
                    load.damping   += k * k * air.damping;
                }
                if (const auto* p_spring = find_module<torsion_spring_module>(definition)) {
                    const auto wind_found  = std::ranges::find(vessel.shafts.winds, rotor.part, &spring_wind::part);
                    load.angle             = wind_found != vessel.shafts.winds.end() ? wind_found->angle : 0.0f;
                    load.p_spring          = p_spring;
                    load.force            -= k * p_spring->stiffness * load.angle;
                    load.stiffness        += k * k * p_spring->stiffness;
                }
            }
            float force{}, damping{}, stiffness{};
            for (const auto& load : v_loads) {
                force     += load.force;
                damping   += load.damping;
                stiffness += load.stiffness;
            }
            float next_speed{};
            if (!transmission.wz_jammed && transmission.inertia > 0)
                next_speed = (transmission.inertia * speed + dt * force) / (transmission.inertia + dt * damping + dt * dt * stiffness);
            if (std::abs(next_speed) < k_resting_speed && stiffness == 0)
                next_speed = 0;
            if (next_speed != 0)
                next.speeds.push_back({transmission.root, next_speed});

            const auto         acceleration = (next_speed - speed) / dt;
            std::vector<float> v_torques(transmission.v_sockets.size());
            for (size_t i = 0; i < v_torques.size(); ++i)
                v_torques[i] = -transmission.v_inertias[i] * acceleration;
            for (size_t r = 0; r < v_loads.size(); ++r) {
                const auto& rotor = transmission.v_rotors[r];
                const auto& load  = v_loads[r];
                if (load.p_work)
                    *load.p_work += dt * load.work_damping * next_speed * next_speed;
                v_torques[rotor.socket] += load.force - (load.damping + dt * load.stiffness) * next_speed;
                if (load.p_spring) {
                    const auto angle = load.angle + dt * rotor.factor * next_speed;
                    if (angle != 0)
                        next.winds.push_back({rotor.part, angle});
                    if (const auto added = wear(load.p_spring->stiffness * angle, load.p_spring->torque_rating * part_power_of(*vessel.layout, rotor.part)); added > 0)
                        vessel.part_wear[rotor.part] += added;
                }
            }
            if (transmission.wz_jammed) {
                float left{};
                for (const auto torque : v_torques)
                    left += torque;
                v_torques[transmission.jam] -= left;
            }
            for (const auto index : std::views::reverse(transmission.v_order)) {
                const auto parent = transmission.v_parents[index];
                const auto socket = transmission.v_sockets[index];
                const auto torque = v_torques[index];
                if (transmission.v_links[index] == shaft_link::connection) {
                    const auto& definition = *part_definition_of(*vessel.layout, socket.part);
                    const auto& kind       = connection_kind_definition_of(definition.sockets[socket.socket].kind.index);
                    if (const auto added = wear(torque / transmission.v_factors[index], kind.torque_rating.value_or(std::numeric_limits<float>::infinity())); added > 0)
                        vessel.connection_wear[socket] += added;
                } else if (transmission.v_links[index] == shaft_link::gearbox) {
                    const auto* p_gearbox = find_module<gearbox_module>(*part_definition_of(*vessel.layout, socket.part));
                    const auto  heaviest  = std::max(std::abs(torque / transmission.v_factors[index]), std::abs(torque / transmission.v_factors[parent]));
                    if (const auto added = wear(heaviest, p_gearbox->torque_rating * part_power_of(*vessel.layout, socket.part)); added > 0)
                        vessel.part_wear[socket.part] += added;
                }
                if (transmission.v_links[index] != shaft_link::root)
                    v_torques[parent] += torque;
            }
        }
        std::ranges::sort(next.winds, {}, &spring_wind::part);
        vessel.shafts = std::move(next);
        vessel.crank_efforts.clear();
    }
}

auto game_state::wz_machine_working(const group_sim_physics& physics, vessel_id id, const simulated_vessel& vessel, const crafting_machine_state& state) const -> bool {
    const auto* p_held = vessel.inventories ? find_part_inventories(*vessel.inventories, state.part) : nullptr;
    if (!p_held || !valid_crafting_machine(*vessel.layout, state) || !wz_manned(physics, id, state.part))
        return false;
    auto    trial = p_held->inventories;
    item_id next_item{1};
    return run_machine_recipe(recipe_definition_of(state.recipe), std::ranges::find(vessel.layout->parts, state.part, &structure_part::id)->kind, trial, next_item) == machine_run::done;
}

auto game_state::finish_machine_recipes() -> void {
    for (auto& tick_group : m_v_group_sim_tick)
        for (auto& physics : tick_group.v_group_sim_physics)
            for (auto& [id, vessel] : physics.vessels) {
                std::erase_if(vessel.crafting_machines, [&](const auto& state) { return !valid_crafting_machine(*vessel.layout, state); });
                std::erase_if(vessel.excavators, [&](const auto& state) { return !std::ranges::contains(vessel.layout->parts, state.part, &structure_part::id); });
                for (auto& state : vessel.crafting_machines) {
                    const auto& recipe = recipe_definition_of(state.recipe);
                    const auto* p_held = vessel.inventories ? find_part_inventories(*vessel.inventories, state.part) : nullptr;
                    if (state.work < recipe.work || !p_held)
                        continue;
                    auto inventories = p_held->inventories;
                    if (run_machine_recipe(recipe, std::ranges::find(vessel.layout->parts, state.part, &structure_part::id)->kind, inventories, m_next_item) != machine_run::done)
                        continue;
                    store_part_inventories(*physics.world, vessel, state.part, std::move(inventories));
                    state.work = std::min(state.work - recipe.work, recipe.work);
                }
            }
}

auto game_state::apply_shaft_wear() -> void {
    for (auto& tick_group : m_v_group_sim_tick)
        for (auto& physics : tick_group.v_group_sim_physics) {
            std::vector<std::tuple<vessel_id, structure_part_id, float>> v_parts;
            std::vector<std::tuple<vessel_id, structure_socket, float>>  v_connections;
            for (auto& [id, vessel] : physics.vessels) {
                for (const auto& [part, added] : vessel.part_wear)
                    v_parts.emplace_back(id, part, added);
                for (const auto& [socket, added] : vessel.connection_wear)
                    v_connections.emplace_back(id, socket, added);
                vessel.part_wear.clear();
                vessel.connection_wear.clear();
            }
            // Shafts first: a part destroyed takes its shafts with it.
            for (const auto& [id, socket, added] : v_connections)
                if (physics.vessels.contains(id))
                    damage_vessel_connection(physics, id, socket, added);
            for (const auto& [id, part, added] : v_parts)
                if (physics.vessels.contains(id))
                    damage_vessel_part(physics, id, part, added);
        }
}

auto game_state::damage_vessel_connection(group_sim_physics& physics, vessel_id id, structure_socket socket, float added) -> void {
    auto&      vessel = physics.vessels.at(id);
    const auto found  = std::ranges::find_if(vessel.layout->connections, [&](const auto& connection) { return std::ranges::contains(connection.ends, socket); });
    if (found == vessel.layout->connections.end())
        return;
    const auto index  = found - vessel.layout->connections.begin();
    auto       layout = std::make_shared<structure_layout>(*vessel.layout);
    ++layout->revision;
    if (found->damage + added < 1) {
        layout->connections[index].damage += added;
        vessel.layout                      = std::move(layout);
        refresh_posed_layout(*physics.world, vessel);
        return;
    }
    layout->connections.erase(layout->connections.begin() + index);
    const auto offset = recenter_structure(*layout);
    relayout_vessel(*physics.world, vessel, std::move(layout), 0, offset);
}
