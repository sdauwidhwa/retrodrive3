#include "gameplay/deposit.hpp"
#include "gameplay/biome.hpp"
#include "gameplay/character_walker.hpp"
#include "gameplay/game_content.hpp"
#include "gameplay/terrain.hpp"
#include "utils/deterministic_math.hpp"
#include "utils/seeded_random.hpp"

namespace {
auto field(uint64_t seed, glm::dvec3 position) -> double { return terrain_system::generated_signed_distance(seed, position, 0); }

auto align_up(glm::dvec3 normal) -> glm::quat {
    const glm::vec3 to{normal};
    const float     d = to.y;
    if (d < -0.9999f)
        return deterministic_math::angle_axis(glm::pi<float>(), glm::vec3{1, 0, 0});
    const auto c = glm::cross(glm::vec3{0, 1, 0}, to);
    return glm::normalize(glm::quat{1 + d, c.x, c.y, c.z});
}

auto tangent_basis(glm::dvec3 normal) -> std::pair<glm::dvec3, glm::dvec3> {
    const auto helper = std::abs(normal.x) < 0.9 ? glm::dvec3{1, 0, 0} : glm::dvec3{0, 1, 0};
    const auto u      = glm::normalize(glm::cross(normal, helper));
    return {u, glm::cross(normal, u)};
}
}

auto deposit_cell_size(deposit_class kind) noexcept -> double {
    return kind == deposit_class::core ? k_deposit_cell_core : k_deposit_cell_finite;
}

auto deposit_at(uint64_t seed, deposit_id id) -> std::optional<deposit> {
    const double     cell   = deposit_cell_size(id.kind);
    const glm::dvec3 origin = glm::dvec3{static_cast<double>(id.x), static_cast<double>(id.y), static_cast<double>(id.z)} * cell;
    seeded_random    random{hash_values(0, seed ^ 0xde9051700ULL ^ std::to_underlying(id.kind), id.x, id.y, id.z)};
    const bool       wz_core = id.kind == deposit_class::core;
    if (random.next() >= (wz_core ? 0.35 : 0.8))
        return std::nullopt;
    glm::dvec3 start;
    for (int axis = 0; axis < 3; ++axis)
        start[axis] = origin[axis] + cell * (0.1 + 0.8 * random.next());
    if (std::abs(field(seed, start)) > 0.5 * cell)
        return std::nullopt;
    const auto surface = terrain_system::project_to_generated_surface(seed, start, wz_core ? 2.0 : 0.1, wz_core ? 16 : 8);
    if (!surface || glm::any(glm::lessThan(*surface, origin)) || glm::any(glm::greaterThanEqual(*surface, origin + glm::dvec3{cell})))
        return std::nullopt;
    const auto normal = glm::normalize(terrain_system::generated_gradient(seed, *surface, wz_core ? 2.0 : 0.1));

    deposit      result{.id = id};
    const double size = random.next();
    const float  yaw  = static_cast<float>(random.next() * glm::two_pi<double>());
    result.rotation   = align_up(normal) * deterministic_math::angle_axis(yaw, glm::vec3{0, 1, 0});
    const auto [u, v] = tangent_basis(normal);
    if (wz_core) {
        result.radius = static_cast<float>(25.0 + 20.0 * size);
        result.center = *surface - normal * (result.radius + 15.0 + 25.0 * random.next());
        // Buried whole: a shell just outside the body is rock everywhere.
        for (int i = 0; i < 14; ++i) {
            const glm::dvec3 axis = i < 6 ? glm::dvec3{i == 0 ? 1. : i == 1 ? -1.
                                                                            : 0.,
                                                       i == 2 ? 1. : i == 3 ? -1.
                                                                            : 0.,
                                                       i == 4 ? 1. : i == 5 ? -1.
                                                                            : 0.}
                                          : glm::normalize(glm::dvec3{(i - 6) & 1 ? 1. : -1., (i - 6) & 2 ? 1. : -1., (i - 6) & 4 ? 1. : -1.});
            if (field(seed, result.center + axis * (result.radius + 4.0)) >= 0.0)
                return std::nullopt;
        }
    } else {
        result.radius = static_cast<float>(1.1 + 0.9 * size);
        result.center = *surface - normal * (0.3 * result.radius);
        // Never in the air: the ring around its buried base is rock.
        for (int i = 0; i < 8; ++i) {
            const double angle = glm::two_pi<double>() * i / 8;
            const auto   point = *surface - normal * (0.25 * result.radius) + (u * deterministic_math::cos(angle) + v * deterministic_math::sin(angle)) * (0.85 * result.radius);
            if (field(seed, point) >= 0.0)
                return std::nullopt;
        }
    }

    const auto& deposits = biome_of(biome_at(seed, result.center, biome_depth(seed, result.center))).deposits;
    if (deposits.empty())
        return std::nullopt;
    double total{};
    for (const auto& entry : deposits)
        total += entry.weight;
    const double draw = random.next() * total;
    double       below{};
    result.resource = deposits.back().resource.index;
    for (const auto& entry : deposits) {
        below += entry.weight;
        if (draw < below) {
            result.resource = entry.resource.index;
            break;
        }
    }
    const auto& resource = deposit_resource_of(result.resource);
    result.content       = wz_core ? item_stack{.kind = resource.item.index} : new_item_stack(resource.item.index, resource.finite_count_minimum + static_cast<uint32_t>(resource.finite_count_span * size));
    const auto graded    = [&](double minimum, double maximum) {
        const auto steps = std::lround((maximum - minimum) / k_deposit_grade_step);
        return minimum + static_cast<double>(std::min(static_cast<long>(random.next() * static_cast<double>(steps + 1)), steps)) * k_deposit_grade_step;
    };
    if (resource.ease_minimum < resource.ease_maximum)
        result.ease = static_cast<float>(graded(resource.ease_minimum, resource.ease_maximum));
    if (resource.remainder) {
        mixture_masses shares;
        double         rest = 1;
        for (const auto& entry : resource.components) {
            const auto share               = graded(entry.minimum, entry.maximum);
            shares[entry.component.index] += share;
            rest                          -= share;
        }
        shares[resource.remainder->index]          = rest;
        result.content.traits.material.composition = composition_of(shares, 1);
    }
    return result;
}

auto deposit_cells_near(glm::dvec3 position, double radius, deposit_class kind) -> std::vector<deposit_id> {
    const double                               cell = deposit_cell_size(kind);
    const auto                                 low  = glm::floor((position - glm::dvec3{radius}) / cell);
    const auto                                 high = glm::floor((position + glm::dvec3{radius}) / cell);
    std::vector<std::pair<double, deposit_id>> found;
    for (double z = low.z; z <= high.z; ++z)
        for (double y = low.y; y <= high.y; ++y)
            for (double x = low.x; x <= high.x; ++x) {
                const glm::dvec3 origin  = glm::dvec3{x, y, z} * cell;
                const glm::dvec3 nearest = glm::clamp(position, origin, origin + glm::dvec3{cell});
                const double     d       = glm::distance(nearest, position);
                if (d <= radius)
                    found.push_back({
                        d,
                        {kind, static_cast<int64_t>(x), static_cast<int64_t>(y), static_cast<int64_t>(z)}
                    });
            }
    std::ranges::sort(found, [](const auto& a, const auto& b) { return a.first != b.first ? a.first < b.first : a.second < b.second; });
    std::vector<deposit_id> result;
    result.reserve(found.size());
    for (const auto& [d, id] : found)
        result.push_back(id);
    return result;
}

auto deposit_resource_of(deposit_resource resource) -> const deposit_resource_definition& { return game_content().deposit_resources.at(resource.value); }

auto held_extractor(const std::vector<inventory_instance>& inventories, uint64_t character, const std::optional<held_item>& main_hand, deposit_resource resource) -> const hand_extractor_module* {
    const auto works = [&](const hand_extractor_module* p_extractor) {
        return p_extractor && std::ranges::contains(p_extractor->resources, resource, [](const auto& reference) { return reference.index; }) ? p_extractor : nullptr;
    };
    if (wz_bare_hands(inventories, character, main_hand))
        return works(&character_walker_capabilities_of().bare_hands);
    const auto* p_stack = wz_hands_busy(inventories) ? nullptr : held_stack(inventories, character, main_hand);
    return p_stack ? works(find_module<hand_extractor_module>(item_definition_of(p_stack->kind))) : nullptr;
}

auto held_chopper(const std::vector<inventory_instance>& inventories, uint64_t character, const std::optional<held_item>& main_hand) -> const chopping_module* {
    const auto* p_stack = wz_hands_busy(inventories) ? nullptr : held_stack(inventories, character, main_hand);
    return p_stack ? find_module<chopping_module>(item_definition_of(p_stack->kind)) : nullptr;
}

auto held_repairer(const std::vector<inventory_instance>& inventories, uint64_t character, const std::optional<held_item>& main_hand) -> const repairing_module* {
    const auto* p_stack = wz_hands_busy(inventories) ? nullptr : held_stack(inventories, character, main_hand);
    return p_stack ? find_module<repairing_module>(item_definition_of(p_stack->kind)) : nullptr;
}

auto deposit_unit(const deposit& value) -> item_stack {
    auto unit   = new_item_stack(value.content.kind, 1);
    unit.traits = value.content.traits;
    return unit;
}

auto deposit_grade_text(const deposit& value) -> std::string {
    const auto& composition = value.content.traits.material.composition;
    return composition.empty() ? std::string{} : fmt::format("{} · {:.2f}× output", composition_text(composition), value.ease);
}

auto deposit_name(const deposit& value) -> std::string_view {
    const auto& resource = deposit_resource_of(value.resource);
    return value.id.kind == deposit_class::core ? resource.core_name : resource.finite_name;
}
