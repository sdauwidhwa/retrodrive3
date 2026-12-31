#include "gameplay/faction.hpp"
#include "gameplay/terrain.hpp"
#include "utils/deterministic_math.hpp"
#include "utils/seeded_random.hpp"
#include <algorithm>
#include <array>
#include <glm/gtc/constants.hpp>
#include <limits>
#include <optional>

namespace {

constexpr std::array k_name_onsets{"K", "V", "S", "T", "Dr", "M", "Or", "Z", "Al", "N", "Gr", "Th"};
constexpr std::array k_name_middles{"ar", "en", "ol", "ir", "aum", "es", "ul", "ov", "ae", "in"};
constexpr std::array k_name_endings{"is", "ex", "on", "ath", "ium", "or", "a", "ek", "and", "ith"};
constexpr std::array k_name_kinds{"Combine", "Concord", "Assembly", "Directorate", "Syndicate", "Order", "Compact", "League"};

auto align_up(glm::dvec3 up) -> glm::quat {
    const glm::vec3 to{up};
    if (to.y < -0.9999f)
        return deterministic_math::angle_axis(glm::pi<float>(), glm::vec3{1, 0, 0});
    const auto c = glm::cross(glm::vec3{0, 1, 0}, to);
    return glm::normalize(glm::quat{1 + to.y, c.x, c.y, c.z});
}
}

auto serial_valid(const faction_roster& value) noexcept -> bool {
    const auto by_id = [](const auto& a, const auto& b) { return a.id < b.id; };
    return value.factions.size() <= 4096 && value.players.size() <= 65536 && std::ranges::is_sorted(value.factions, by_id) && std::ranges::is_sorted(value.players, by_id) &&
           std::ranges::all_of(value.factions, [](const faction_state& faction) {
               return faction.id && std::ranges::all_of(faction.stances, [](const faction_stance_toward& item) { return item.stance < faction_stance::count; });
           });
}

auto stance_toward(const faction_state& from, faction_id to) -> faction_stance {
    const auto found = std::ranges::lower_bound(from.stances, to, {}, &faction_stance_toward::faction);
    return found != from.stances.end() && found->faction == to ? found->stance : faction_stance::neutral;
}

auto find_faction(const faction_roster& roster, faction_id id) -> const faction_state* {
    const auto found = std::ranges::lower_bound(roster.factions, id, {}, &faction_state::id);
    return found != roster.factions.end() && found->id == id ? &*found : nullptr;
}

auto find_faction_player(const faction_roster& roster, player_id id) -> const faction_player* {
    const auto found = std::ranges::lower_bound(roster.players, id, {}, &faction_player::id);
    return found != roster.players.end() && found->id == id ? &*found : nullptr;
}

auto faction_name(const faction_roster& roster, faction_id id) -> std::string {
    const auto* p_faction = find_faction(roster, id);
    return p_faction ? p_faction->name : "Unknown faction";
}

auto faction_stance_name(faction_stance stance) -> std::string_view {
    switch (stance) {
    case faction_stance::allied:
        return "Allied";
    case faction_stance::hostile:
        return "Hostile";
    default:
        return "Neutral";
    }
}

auto generate_npc_factions(uint64_t seed) -> std::vector<faction_state> {
    seeded_random              random{hash_mix(seed ^ 0xfac7105ULL)};
    const size_t               count = 3 + random.pick(3);
    std::vector<faction_state> result;
    for (size_t i = 0; i < count; ++i) {
        std::string name;
        do {
            // One draw per statement: operands of one expression are evaluated in no fixed order, and
            // the Windows and Linux builds differ.
            const auto onset  = random.pick(k_name_onsets.size());
            const auto middle = random.pick(k_name_middles.size());
            const auto ending = random.pick(k_name_endings.size());
            const auto kind   = random.pick(k_name_kinds.size());
            name              = std::string{k_name_onsets[onset]} + k_name_middles[middle] + k_name_endings[ending] + " " + k_name_kinds[kind];
        } while (std::ranges::contains(result, name, &faction_state::name));
        result.push_back({.id = i + 1, .name = std::move(name), .wz_npc = true});
    }
    return result;
}

namespace {
// Ground is the surface of the links between junctions. Sites lie on the side of the link nearest the
// world origin that faces it, within a few kilometres of the point nearest the origin: the first
// ground a player flying in from the origin reaches.
struct origin_ground {
    glm::dvec3 start_point{}, axis{}, side{}, other_side{};
    double     length{}, closest{};
};

auto find_origin_ground(uint64_t seed) -> std::optional<origin_ground> {
    const auto                       junctions = terrain_system::generate_junctions_near(seed, glm::dvec3{-200000}, glm::dvec3{200000});
    const auto                       links     = terrain_system::generate_links(seed, junctions);
    const std::array<glm::dvec3, 2>* p_link{};
    double                           nearest = std::numeric_limits<double>::infinity();
    for (const auto& link : links.links) {
        const auto   along = link[1] - link[0];
        const double t     = std::clamp(glm::dot(-link[0], along) / glm::dot(along, along), 0.0, 1.0);
        if (const double distance = glm::length(link[0] + along * t); distance < nearest) {
            nearest = distance;
            p_link  = &link;
        }
    }
    if (!p_link)
        return std::nullopt;
    origin_ground ground{.start_point = (*p_link)[0]};
    const auto    along = (*p_link)[1] - ground.start_point;
    ground.length       = glm::length(along);
    ground.axis         = along / ground.length;
    ground.side         = glm::normalize(glm::cross(ground.axis, std::abs(ground.axis.y) < 0.9 ? glm::dvec3{0, 1, 0} : glm::dvec3{1, 0, 0}));
    ground.other_side   = glm::cross(ground.axis, ground.side);
    ground.closest      = std::clamp(glm::dot(-ground.start_point, ground.axis), 0.0, ground.length);
    return ground;
}

struct ground_site {
    glm::dvec3 surface{}, up{};
};

auto find_ground_site(uint64_t seed, const origin_ground& ground, seeded_random& random) -> std::optional<ground_site> {
    for (int attempt = 0; attempt < 24; ++attempt) {
        const auto   center = ground.start_point + ground.axis * std::clamp(ground.closest + (random.next() - 0.5) * 4000.0, 0.0, ground.length);
        const auto   toward = -center - ground.axis * glm::dot(-center, ground.axis);
        const double facing = glm::length(toward) > 1.0 ? deterministic_math::atan2(glm::dot(toward, ground.other_side), glm::dot(toward, ground.side)) : 0.0;
        const double angle  = facing + (random.next() - 0.5) * 0.3;
        const auto   out    = ground.side * deterministic_math::cos(angle) + ground.other_side * deterministic_math::sin(angle);
        double       radius = 0;
        while (radius < 40000 && terrain_system::generated_signed_distance(seed, center + out * radius, 0) < 0)
            radius += 10;
        if (radius >= 40000)
            continue;
        const auto surface = terrain_system::project_to_generated_surface(seed, center + out * radius, 2.0, 24);
        if (!surface)
            continue;
        const auto gravity = terrain_system::environment_at(seed, *surface).gravity;
        return ground_site{.surface = *surface, .up = glm::length(gravity) > 0.5 ? -glm::normalize(gravity) : glm::normalize(terrain_system::generated_gradient(seed, *surface, 2.0))};
    }
    return std::nullopt;
}
}

auto generate_faction_monoliths(uint64_t seed) -> std::vector<faction_monolith> {
    std::vector<faction_monolith> result;
    const auto                    ground = find_origin_ground(seed);
    if (!ground)
        return result;
    for (const auto& faction : generate_npc_factions(seed)) {
        seeded_random random{hash_mix(seed ^ 0x3010117ULL ^ hash_mix(faction.id))};
        if (const auto site = find_ground_site(seed, *ground, random)) {
            const auto yaw = static_cast<float>(random.next() * glm::two_pi<double>());
            result.push_back({.faction = faction.id, .center = site->surface + site->up * (static_cast<double>(k_faction_monolith_half_extent.y) - 1.0), .rotation = align_up(site->up) * deterministic_math::angle_axis(yaw, glm::vec3{0, 1, 0})});
        }
    }
    return result;
}

auto generate_world_spawn(uint64_t seed) -> glm::dvec3 {
    const auto ground = find_origin_ground(seed);
    if (!ground)
        return {};
    seeded_random random{hash_mix(seed ^ 0x5ba3e5ULL)};
    const auto    site = find_ground_site(seed, *ground, random);
    return site ? site->surface + site->up * k_world_spawn_height : glm::dvec3{};
}
