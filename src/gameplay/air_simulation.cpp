#include "gameplay/game_state.hpp"

namespace {
constexpr double k_molar_gas_constant = 8.314462618; // J/(mol·K)

struct envelope {
    const lifting_gas_envelope_module* p_module{};
    const structure_part*              p_part{};
    float                              volume{};
    glm::vec3                          centroid{}; // Part coordinates.
};
}

auto game_state::push_vessel_force(const physics_world& world, simulated_vessel& vessel, vessel_force_sum& sum, uint32_t body, glm::vec3 force, glm::vec3 point) -> void {
    const auto [world_force, torque]  = world.local_force_and_torque(vessel.body_handle(body), force, point);
    sum.v_forces[body]               += world_force;
    sum.v_pushed[body]                = 1;
    vessel.v_known_torques[body]     += torque;
    vessel.known_force               += world_force;
}

auto game_state::apply_air_forces(group_sim_physics& physics, vessel_id id, simulated_vessel& vessel, vessel_force_sum& sum) -> void {
    auto&                                              world = *physics.world;
    std::optional<terrain_system::environment_reading> reading;
    const auto                                         air_here = [&]() -> const terrain_system::environment_reading& {
        if (!reading)
            reading = terrain_system::environment_at(m_terrain_world.seed(), world.motion(vessel.body).center_of_mass);
        return *reading;
    };
    std::vector<std::optional<std::pair<physics_world::rigid_body_world_transform, physics_world::rigid_body_motion>>> v_bodies(vessel.bodies.count);
    const auto                                                                                                         body_state = [&](uint32_t index) -> const auto& {
        if (!v_bodies[index])
            v_bodies[index] = std::pair{world.get_world_transform(vessel.body_handle(index)), world.motion(vessel.body_handle(index))};
        return *v_bodies[index];
    };
    for (const auto& part : vessel.layout->parts) {
        const auto drag = part_definition(part.kind).drag_coefficient;
        if (drag <= 0)
            continue;
        const auto geometry        = part_geometry_of(part);
        const auto index           = vessel.bodies.body_of(part.id);
        const auto& [pose, motion] = body_state(index);
        const auto center          = part.position + part.rotation * ((geometry->bounds_minimum + geometry->bounds_maximum) * 0.5f);
        const auto offset          = glm::vec3{pose.position + glm::dvec3{pose.rotation * center} - motion.center_of_mass};
        const auto velocity        = glm::vec3{motion.linear_velocity} + glm::cross(motion.angular_velocity, offset);
        const auto speed           = glm::length(velocity);
        if (!(speed > 1e-4f))
            continue;
        const auto density = static_cast<float>(air_here().air_density);
        if (!(density > 0))
            break;
        const auto across = glm::conjugate(pose.rotation * part.rotation) * velocity / speed;
        const auto extent = geometry->bounds_maximum - geometry->bounds_minimum;
        const auto area   = std::abs(across.x) * extent.y * extent.z + std::abs(across.y) * extent.x * extent.z + std::abs(across.z) * extent.x * extent.y;
        const auto force  = -0.5f * density * drag * area * speed * velocity;
        push_vessel_force(world, vessel, sum, index, glm::conjugate(pose.rotation) * force, center);
    }
    std::vector<envelope> v_envelopes;
    double                heating{};
    for (const auto& part : vessel.layout->parts) {
        const auto& definition = part_definition(part.kind);
        if (const auto* p_envelope = find_module<lifting_gas_envelope_module>(definition)) {
            const auto geometry = part_geometry_of(part);
            v_envelopes.push_back({p_envelope, &part, geometry->volume, geometry->segment_centroids[0]});
        }
        if (const auto* p_burner = find_module<burner_module>(definition); p_burner && vessel.commands.buoyancy > 0 && wz_manned(physics, id, part.id))
            heating += p_burner->heat_power * vessel.commands.buoyancy;
    }
    if (v_envelopes.empty())
        return;
    const auto& air         = air_here();
    const auto  gas_density = [&](const envelope& item, double temperature) { return air.pressure * item.p_module->gas_molar_mass / (k_molar_gas_constant * temperature); };
    double      temperature = vessel.gas_temperature != 0 ? vessel.gas_temperature : air.temperature;
    double      capacity{}, loss{}, ceiling = std::numeric_limits<double>::infinity();
    for (const auto& item : v_envelopes) {
        const auto heat_capacity  = gas_density(item, temperature) * item.volume * item.p_module->gas_specific_heat;
        capacity                 += heat_capacity;
        loss                     += heat_capacity * (temperature - air.temperature) / item.p_module->cooling_seconds;
        ceiling                   = std::min<double>(ceiling, item.p_module->maximum_temperature);
    }
    if (capacity > 0 && (heating > 0 || vessel.gas_temperature != 0)) {
        temperature            = std::min(temperature + (heating - loss) / capacity * engine.tick_seconds(), std::max(ceiling, air.temperature));
        // Cooled back to the air's temperature, the gas follows the air again.
        vessel.gas_temperature = heating == 0 && std::abs(temperature - air.temperature) < 0.01 ? 0.0f : static_cast<float>(temperature);
    }
    const auto weight = glm::length(air.gravity);
    if (!(weight > 0))
        return;
    const auto up = glm::vec3{-air.gravity / weight};
    for (const auto& item : v_envelopes) {
        const auto lift = item.p_module->lift_multiplier * item.volume * (air.air_density - gas_density(item, temperature)) * weight;
        if (lift == 0)
            continue;
        const auto index    = vessel.bodies.body_of(item.p_part->id);
        const auto rotation = body_state(index).first.rotation;
        push_vessel_force(world, vessel, sum, index, glm::conjugate(rotation) * up * static_cast<float>(lift), item.p_part->position + item.p_part->rotation * item.centroid);
    }
}
