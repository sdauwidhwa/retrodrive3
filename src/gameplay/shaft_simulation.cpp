#include "gameplay/game_content.hpp"
#include "gameplay/game_state.hpp"
#include <map>

namespace {
constexpr float k_resting_speed = 1e-3f; // rad/s below which a transmission is stored as still.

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
                const auto rotor_speed = speed->speed * rotor.factor;
                const auto thrust      = p_propeller->thrust_coefficient * rotor_speed * std::abs(rotor_speed) * *density;
                push_vessel_force(*physics.world, vessel, sum, vessel.bodies.body_of(part->id), part->rotation * p_propeller->thrust_direction * thrust, part->position + part->rotation * p_propeller->application_point);
            }
        }
    }
}

// Each transmission's speed is integrated implicitly against its inertia, so stiff springs and
// strong drag stay stable: J (W' - W) = dt (F - B W' - sum k K (a + dt k W')).
auto game_state::step_shafts(group_sim_physics& physics) -> void {
    const float dt = engine.tick_seconds();
    for (auto& [id, vessel] : physics.vessels) {
        std::optional<float> density;
        if (vessel.transmissions_layout != vessel.layout) {
            auto v_transmissions        = shaft_transmissions(*vessel.layout);
            vessel.shafts               = remapped_shafts(vessel.shafts, vessel.v_transmissions, v_transmissions, *vessel.layout);
            vessel.transmissions_layout = vessel.layout;
            vessel.v_transmissions      = std::move(v_transmissions);
        }
        if (vessel.v_transmissions.empty())
            continue;
        vessel_shafts next;
        for (const auto& transmission : vessel.v_transmissions) {
            const auto speed_found = std::ranges::find(vessel.shafts.speeds, transmission.root, &shaft_speed::root);
            const auto speed       = speed_found != vessel.shafts.speeds.end() ? speed_found->speed : 0.0f;
            float      force{}, damping{}, stiffness{};
            struct wound {
                structure_part_id part{};
                float             factor{};
                float             angle{};
            };
            std::vector<wound> v_wound;
            for (const auto& rotor : transmission.v_rotors) {
                const auto& definition = *part_definition_of(*vessel.layout, rotor.part);
                const auto  k          = rotor.factor;
                if (const auto* p_crank = find_module<hand_crank_module>(definition); p_crank && p_crank->free_speed > 0) {
                    const auto effort_found = vessel.crank_efforts.find(rotor.part);
                    const auto effort       = effort_found != vessel.crank_efforts.end() ? effort_found->second : 0.0f;
                    // Torque falls from stall to nothing at free speed; a hand cannot follow faster,
                    // and holds its full torque against being driven backward.
                    const auto ahead        = effort * k * speed;
                    if (effort != 0 && ahead < std::abs(effort) * p_crank->free_speed) {
                        force += k * effort * p_crank->stall_torque;
                        if (ahead >= 0)
                            damping += k * k * std::abs(effort) * p_crank->stall_torque / p_crank->free_speed;
                    }
                }
                if (const auto* p_flywheel = find_module<flywheel_module>(definition))
                    damping += k * k * p_flywheel->drag;
                // Drag torque c w|w| taken as damping at the speed it starts the step with.
                if (const auto* p_propeller = find_module<shaft_propeller_module>(definition)) {
                    if (!density)
                        density = relative_air_density(physics, vessel);
                    damping += k * k * p_propeller->torque_coefficient * std::abs(k * speed) * *density;
                }
                if (const auto* p_spring = find_module<torsion_spring_module>(definition)) {
                    const auto wind_found  = std::ranges::find(vessel.shafts.winds, rotor.part, &spring_wind::part);
                    const auto angle       = wind_found != vessel.shafts.winds.end() ? wind_found->angle : 0.0f;
                    force                 -= k * p_spring->stiffness * angle;
                    stiffness             += k * k * p_spring->stiffness;
                    v_wound.push_back({rotor.part, k, angle});
                }
            }
            float next_speed{};
            if (!transmission.wz_jammed && transmission.inertia > 0)
                next_speed = (transmission.inertia * speed + dt * force) / (transmission.inertia + dt * damping + dt * dt * stiffness);
            if (std::abs(next_speed) < k_resting_speed && stiffness == 0)
                next_speed = 0;
            if (next_speed != 0)
                next.speeds.push_back({transmission.root, next_speed});
            for (const auto& item : v_wound)
                if (const auto angle = item.angle + dt * item.factor * next_speed; angle != 0)
                    next.winds.push_back({item.part, angle});
        }
        std::ranges::sort(next.winds, {}, &spring_wind::part);
        vessel.shafts = std::move(next);
        vessel.crank_efforts.clear();
    }
}
