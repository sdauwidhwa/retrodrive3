#include "gameplay/deposit.hpp"
#include "gameplay/game_content.hpp"
#include "gameplay/terrain.hpp"

namespace {
constexpr auto hash_mix(uint64_t value) noexcept -> uint64_t {
    value ^= value >> 30;
    value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27;
    value *= 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

struct cell_random {
    uint64_t state;
    auto     next() noexcept -> double {
        state += 0x9e3779b97f4a7c15ULL;
        return static_cast<double>(hash_mix(state) >> 11) * 0x1.0p-53;
    }
};

auto field(uint64_t seed, glm::dvec3 position) -> double { return terrain_system::generated_signed_distance(seed, position, 0); }

auto gradient(uint64_t seed, glm::dvec3 position, double step) -> glm::dvec3 {
    glm::dvec3 result;
    for (int axis = 0; axis < 3; ++axis) {
        glm::dvec3 offset{};
        offset[axis] = step;
        result[axis] = (field(seed, position + offset) - field(seed, position - offset)) / (2 * step);
    }
    return result;
}

// Newton steps along the gradient onto the generated surface.
auto project_to_surface(uint64_t seed, glm::dvec3 position, double step, int iterations) -> std::optional<glm::dvec3> {
    double value = field(seed, position);
    for (int i = 0; i < iterations && std::abs(value) > 0.005; ++i) {
        const auto slope   = gradient(seed, position, step);
        const auto length2 = glm::dot(slope, slope);
        if (length2 < 0.04)
            return std::nullopt;
        position -= slope * (value / length2);
        value     = field(seed, position);
    }
    if (std::abs(value) > 0.05)
        return std::nullopt;
    return position;
}

auto align_up(glm::dvec3 normal) -> glm::quat {
    const glm::vec3 to{normal};
    const float     d = to.y;
    if (d < -0.9999f)
        return glm::angleAxis(glm::pi<float>(), glm::vec3{1, 0, 0});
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
    cell_random      random{hash_mix(hash_mix(hash_mix(hash_mix(seed ^ 0xde9051700ULL ^ std::to_underlying(id.kind)) ^ static_cast<uint64_t>(id.x)) ^ static_cast<uint64_t>(id.y)) ^ static_cast<uint64_t>(id.z))};
    const bool       wz_core = id.kind == deposit_class::core;
    if (random.next() >= (wz_core ? 0.35 : 0.2))
        return std::nullopt;
    glm::dvec3 start;
    for (int axis = 0; axis < 3; ++axis)
        start[axis] = origin[axis] + cell * (0.1 + 0.8 * random.next());
    if (std::abs(field(seed, start)) > 0.5 * cell)
        return std::nullopt;
    const auto surface = project_to_surface(seed, start, wz_core ? 2.0 : 0.1, wz_core ? 16 : 8);
    if (!surface || glm::any(glm::lessThan(*surface, origin)) || glm::any(glm::greaterThanEqual(*surface, origin + glm::dvec3{cell})))
        return std::nullopt;
    const auto normal = glm::normalize(gradient(seed, *surface, wz_core ? 2.0 : 0.1));

    deposit result{.id = id};
    {
        const auto& resources = game_content().deposit_resources;
        double      total{};
        for (const auto& resource : resources)
            total += resource.weight;
        const double draw = random.next();
        double       below{};
        result.resource = {static_cast<uint16_t>(resources.size() - 1)};
        for (size_t i = 0; i + 1 < resources.size(); ++i) {
            below += resources[i].weight;
            if (draw < below / total) {
                result.resource = {static_cast<uint16_t>(i)};
                break;
            }
        }
    }
    const double size   = random.next();
    const float  yaw    = static_cast<float>(random.next() * glm::two_pi<double>());
    result.rotation     = align_up(normal) * glm::angleAxis(yaw, glm::vec3{0, 1, 0});
    const auto [u, v]   = tangent_basis(normal);
    result.content.kind = deposit_resource_of(result.resource).item.index;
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
        return result;
    }
    const auto& resource = deposit_resource_of(result.resource);
    result.content       = new_item_stack(resource.item.index, resource.finite_count_minimum + static_cast<uint32_t>(resource.finite_count_span * size));
    result.radius        = static_cast<float>(1.1 + 0.9 * size);
    result.center        = *surface - normal * (0.3 * result.radius);
    // Never in the air: the ring around its buried base is rock.
    for (int i = 0; i < 8; ++i) {
        const double angle = glm::two_pi<double>() * i / 8;
        const auto   point = *surface - normal * (0.25 * result.radius) + (u * std::cos(angle) + v * std::sin(angle)) * (0.85 * result.radius);
        if (field(seed, point) >= 0.0)
            return std::nullopt;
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

auto deposit_name(const deposit& value) -> std::string_view {
    const auto& resource = deposit_resource_of(value.resource);
    return value.id.kind == deposit_class::core ? resource.core_name : resource.finite_name;
}
