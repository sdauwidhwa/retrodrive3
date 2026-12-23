#include "gameplay/faction.hpp"
#include "gameplay/terrain.hpp"
#include <algorithm>
#include <array>
#include <glm/gtc/constants.hpp>
#include <limits>

namespace {
constexpr auto hash_mix(uint64_t value) noexcept -> uint64_t {
    value ^= value >> 30;
    value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27;
    value *= 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

struct seeded_random {
    uint64_t state;
    auto     next() noexcept -> double {
        state += 0x9e3779b97f4a7c15ULL;
        return static_cast<double>(hash_mix(state) >> 11) * 0x1.0p-53;
    }
    auto pick(size_t count) noexcept -> size_t { return std::min(count - 1, static_cast<size_t>(next() * static_cast<double>(count))); }
};

constexpr std::array k_name_onsets{"K", "V", "S", "T", "Dr", "M", "Or", "Z", "Al", "N", "Gr", "Th"};
constexpr std::array k_name_middles{"ar", "en", "ol", "ir", "aum", "es", "ul", "ov", "ae", "in"};
constexpr std::array k_name_endings{"is", "ex", "on", "ath", "ium", "or", "a", "ek", "and", "ith"};
constexpr std::array k_name_kinds{"Combine", "Concord", "Assembly", "Directorate", "Syndicate", "Order", "Compact", "League"};

auto align_up(glm::dvec3 up) -> glm::quat {
    const glm::vec3 to{up};
    if (to.y < -0.9999f)
        return glm::angleAxis(glm::pi<float>(), glm::vec3{1, 0, 0});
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
            name = std::string{k_name_onsets[random.pick(k_name_onsets.size())]} + k_name_middles[random.pick(k_name_middles.size())] + k_name_endings[random.pick(k_name_endings.size())] + " " +
                   k_name_kinds[random.pick(k_name_kinds.size())];
        } while (std::ranges::contains(result, name, &faction_state::name));
        result.push_back({.id = i + 1, .name = std::move(name), .wz_npc = true});
    }
    return result;
}

// Ground is the surface of the links between junctions. The sites lie on the side of the link
// nearest the world origin that faces it, within a few kilometres of the point nearest the origin:
// the first ground a player flying in from the origin reaches.
auto generate_faction_monoliths(uint64_t seed) -> std::vector<faction_monolith> {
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
    std::vector<faction_monolith> result;
    if (!p_link)
        return result;
    const auto   start_point = (*p_link)[0];
    const auto   along       = (*p_link)[1] - start_point;
    const double length      = glm::length(along);
    const auto   axis        = along / length;
    const auto   side        = glm::normalize(glm::cross(axis, std::abs(axis.y) < 0.9 ? glm::dvec3{0, 1, 0} : glm::dvec3{1, 0, 0}));
    const auto   other_side  = glm::cross(axis, side);
    const double closest     = std::clamp(glm::dot(-start_point, axis), 0.0, length);
    for (const auto& faction : generate_npc_factions(seed)) {
        seeded_random random{hash_mix(seed ^ 0x3010117ULL ^ hash_mix(faction.id))};
        for (int attempt = 0; attempt < 24; ++attempt) {
            const auto   center = start_point + axis * std::clamp(closest + (random.next() - 0.5) * 4000.0, 0.0, length);
            const auto   toward = -center - axis * glm::dot(-center, axis);
            const double facing = glm::length(toward) > 1.0 ? std::atan2(glm::dot(toward, other_side), glm::dot(toward, side)) : 0.0;
            const double angle  = facing + (random.next() - 0.5) * 0.3;
            const auto   out    = side * std::cos(angle) + other_side * std::sin(angle);
            double       radius = 0;
            while (radius < 40000 && terrain_system::generated_signed_distance(seed, center + out * radius, 0) < 0)
                radius += 10;
            if (radius >= 40000)
                continue;
            const auto surface = terrain_system::project_to_generated_surface(seed, center + out * radius, 2.0, 24);
            if (!surface)
                continue;
            const auto gravity = terrain_system::environment_at(seed, *surface).gravity;
            const auto up      = glm::length(gravity) > 0.5 ? -glm::normalize(gravity) : glm::normalize(terrain_system::generated_gradient(seed, *surface, 2.0));
            const auto yaw     = static_cast<float>(random.next() * glm::two_pi<double>());
            result.push_back({.faction = faction.id, .center = *surface + up * (static_cast<double>(k_faction_monolith_half_extent.y) - 1.0), .rotation = align_up(up) * glm::angleAxis(yaw, glm::vec3{0, 1, 0})});
            break;
        }
    }
    return result;
}
