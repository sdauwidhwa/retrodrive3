#include "gameplay/structure.hpp"

namespace {
// Two corresponding, counterclockwise rings describe one convex piece along local Z.
auto loft(const std::vector<glm::vec2>& ring, float bottom, float top, float base_scale, float tip_scale) -> convex_piece {
    convex_piece piece;
    const auto   n = static_cast<unsigned>(ring.size());
    for (auto p : ring)
        piece.vertices.emplace_back(p * base_scale, bottom);
    for (auto p : ring)
        piece.vertices.emplace_back(p * tip_scale, top);
    piece.faces.resize(2);
    for (unsigned i = 0; i < n; ++i) {
        const unsigned j = (i + 1) % n;
        piece.faces[0].push_back(n - 1 - i);
        piece.faces[1].push_back(n + i);
        piece.faces.push_back({i, j, n + j, n + i});
    }
    return piece;
}

auto box(glm::vec3 center, glm::vec3 half, glm::quat rotation = {1, 0, 0, 0}) -> convex_piece {
    convex_piece piece;
    for (unsigned i = 0; i < 8; ++i)
        piece.vertices.push_back(center + rotation * (half * glm::vec3{i & 1 ? 1 : -1, i & 2 ? 1 : -1, i & 4 ? 1 : -1}));
    piece.faces = {
        {0, 4, 6, 2},
        {1, 3, 7, 5},
        {0, 1, 5, 4},
        {2, 6, 7, 3},
        {0, 2, 3, 1},
        {4, 5, 7, 6}
    };
    return piece;
}
// A regular polygon, counterclockwise, starting at the given angle.
auto polygon(int sides, float radius, float phase = 0) -> std::vector<glm::vec2> {
    std::vector<glm::vec2> ring;
    for (int i = 0; i < sides; ++i) {
        const float angle = phase + glm::two_pi<float>() * static_cast<float>(i) / static_cast<float>(sides);
        ring.emplace_back(radius * std::cos(angle), radius * std::sin(angle));
    }
    return ring;
}
auto oriented(convex_piece piece, glm::quat rotation, glm::vec3 offset) -> convex_piece {
    for (auto& vertex : piece.vertices)
        vertex = offset + rotation * vertex;
    return piece;
}

struct world_piece {
    std::vector<glm::vec3> vertices, normals, edges;
    glm::vec3              low{INFINITY}, high{-INFINITY};
};
auto transformed(const convex_piece& piece, const structure_part& part) -> world_piece {
    world_piece result;
    for (const auto v : piece.vertices) {
        const auto p = part.position + part.rotation * v;
        result.vertices.push_back(p);
        result.low  = glm::min(result.low, p);
        result.high = glm::max(result.high, p);
    }
    const auto& v = result.vertices;
    for (const auto& face : piece.faces) {
        result.normals.push_back(glm::normalize(glm::cross(v[face[1]] - v[face[0]], v[face[2]] - v[face[0]])));
        for (size_t i = 0; i < face.size(); ++i) {
            const auto a = face[i], b = face[(i + 1) % face.size()];
            if (a < b)
                result.edges.push_back(glm::normalize(v[b] - v[a]));
        }
    }
    return result;
}
constexpr float weld_tolerance = 0.003f;
// Separating axis test. The largest signed interval gap distinguishes a weld from penetration.
auto            separation(const world_piece& a, const world_piece& b) -> float {
    auto       bounds_gap = glm::max(a.low - b.high, b.low - a.high);
    float      gap        = std::max({bounds_gap.x, bounds_gap.y, bounds_gap.z});
    const auto test       = [&](glm::vec3 axis) {
        const float length2 = glm::dot(axis, axis);
        if (length2 < 1e-8f)
            return;
        axis                /= std::sqrt(length2);
        const auto interval  = [&](const auto& vertices) {
            float lo = INFINITY, hi = -INFINITY;
            for (auto v : vertices) {
                const float d = glm::dot(v, axis);
                lo            = std::min(lo, d);
                hi            = std::max(hi, d);
            }
            return std::pair{lo, hi};
        };
        const auto [al, ah] = interval(a.vertices);
        const auto [bl, bh] = interval(b.vertices);
        gap                 = std::max({gap, al - bh, bl - ah});
    };
    if (gap > weld_tolerance)
        return gap;
    for (auto n : a.normals)
        test(n);
    for (auto n : b.normals)
        test(n);
    if (gap > weld_tolerance)
        return gap;
    for (auto e : a.edges)
        for (auto f : b.edges)
            test(glm::cross(e, f));
    return gap;
}
auto part_radius(part_kind kind) -> float {
    static const auto radii = [] {
        std::array<float, static_cast<size_t>(part_kind::count)> result{};
        for (size_t i = 0; i < result.size(); ++i)
            for (const auto& piece : part_definition(static_cast<part_kind>(i)).pieces)
                for (auto vertex : piece.vertices)
                    result[i] = std::max(result[i], glm::length(vertex));
        return result;
    }();
    return radii.at(static_cast<size_t>(kind));
}
auto part_gap(const structure_part& a, const structure_part& b) -> float {
    const float bound = glm::distance(a.position, b.position) - part_radius(a.kind) - part_radius(b.kind);
    if (bound > weld_tolerance)
        return bound;
    float gap = INFINITY;
    for (const auto& p : part_definition(a.kind).pieces) {
        const auto ap = transformed(p, a);
        for (const auto& q : part_definition(b.kind).pieces)
            gap = std::min(gap, separation(ap, transformed(q, b)));
    }
    return gap;
}
}

auto part_definition(part_kind kind) -> const structure_part_definition& {
    static const auto definitions = [] {
        const std::vector<glm::vec2> frame{
            {-1.5f, -0.85f},
            {1.5f,  -0.85f},
            {1.5f,  0.85f },
            {-1.5f, 0.85f }
        };
        const std::vector<glm::vec2> engine{
            {-.32f, -.48f},
            {.32f,  -.48f},
            {.48f,  -.32f},
            {.48f,  .32f },
            {.32f,  .48f },
            {-.32f, .48f },
            {-.48f, .32f },
            {-.48f, -.32f}
        };
        using enum part_mount_kind;
        // Hull: 3 m wide, 2.5 m tall and 3 m long outside, 8 cm walls, 0.8 m square ports in both
        // sides and the ceiling, open ends. Ports face out with their up along the hull's length.
        constexpr float           t = 0.08f, h = t / 2, hw = 1.5f, hh = 1.25f, hl = 1.5f, hole = 0.4f, ih = hh - t, collar = hole - 0.001f;
        std::vector<convex_piece> section{
            box({0, -hh + h, 0}, {hw, h, hl}),
            box({0, hh - h, (hole + hl) / 2}, {hw, h, (hl - hole) / 2}),
            box({0, hh - h, -(hole + hl) / 2}, {hw, h, (hl - hole) / 2}),
            box({(hole + hw) / 2, hh - h, 0}, {(hw - hole) / 2, h, hole}),
            box({-(hole + hw) / 2, hh - h, 0}, {(hw - hole) / 2, h, hole}),
        };
        for (const float side : {1.f, -1.f}) {
            const float x = side * (hw - h);
            section.push_back(box({x, 0, (hole + hl) / 2}, {h, ih, (hl - hole) / 2}));
            section.push_back(box({x, 0, -(hole + hl) / 2}, {h, ih, (hl - hole) / 2}));
            section.push_back(box({x, (hole + ih) / 2, 0}, {h, (ih - hole) / 2, hole}));
            section.push_back(box({x, -(hole + ih) / 2, 0}, {h, (ih - hole) / 2, hole}));
        }
        constexpr float               door = 0.5f, lintel = -hh + 2.1f;
        const std::vector<part_mount> plug_mount{
            {.kind = plug, .normal = {0, 0, 1}, .up = {0, 1, 0}}
        };
        const auto                collar_box = box({}, {collar, collar, h});
        const auto                along_y    = glm::angleAxis(-glm::half_pi<float>(), glm::vec3{1, 0, 0});
        std::vector<convex_piece> propeller{
            collar_box,
            box({0, 0, -h - 0.3f}, {0.45f, 0.45f, 0.3f}),
            box({0, 0.2f, -h - 0.75f}, {0.025f, 0.025f, 0.15f}),
            box({0, 0.2f, -h - 0.93f}, {0.05f, 0.05f, 0.03f}),
            box({0, 0, h + 0.5f}, {0.12f, 0.12f, 0.5f}),
            oriented(loft(polygon(8, 0.3f), -0.8f, 0.6f, 1, 1), along_y, {0, 0, 1.3f}),
            oriented(loft(polygon(8, 0.3f), 0.6f, 0.85f, 1, 0.3f), along_y, {0, 0, 1.3f}),
        };
        for (int blade = 0; blade < 3; ++blade) {
            const auto turn = glm::angleAxis(blade * glm::two_pi<float>() / 3, glm::vec3{0, 1, 0});
            propeller.push_back(box(glm::vec3{0, 0.72f, 1.3f} + turn * glm::vec3{0, 0, 0.7f}, {0.07f, 0.012f, 0.55f}, turn));
        }
        const auto envelope_ring = polygon(12, 1, -glm::radians(75.f));
        return std::array{
            structure_part_definition{.name = "Frame", .category = "Structure", .pieces = {loft(frame, -1, 1, 1, 1)}, .density = 120},
            structure_part_definition{.name              = "Rocket engine",
                                      .category          = "Propulsion",
                                      .pieces            = {loft(engine, -0.55f, 0, 1, .65f), loft(engine, 0, .75f, .65f, 1.25f)},
                                      .density           = 250,
                                      .thrust            = {0, 0, -6000},
                                      .application_point = {0, 0, .75f}},
            structure_part_definition{.name     = "Hull section",
                                      .category = "Structure",
                                      .pieces   = std::move(section),
                                      .density  = 180,
                                      .mounts   = {{hull_end, {0, 0, hl}, {0, 0, 1}, {0, 1, 0}},
                                                   {hull_end, {0, 0, -hl}, {0, 0, -1}, {0, 1, 0}},
                                                   {port, {hw - h, 0, 0}, {1, 0, 0}, {0, 0, 1}},
                                                   {port, {-(hw - h), 0, 0}, {-1, 0, 0}, {0, 0, 1}},
                                                   {port, {0, hh - h, 0}, {0, 1, 0}, {0, 0, 1}}}},
            structure_part_definition{.name     = "Bulkhead",
                                      .category = "Structure",
                                      .pieces   = {box({-(door + hw) / 2, 0, 0}, {(hw - door) / 2, hh, h}), box({(door + hw) / 2, 0, 0}, {(hw - door) / 2, hh, h}), box({0, (lintel + hh) / 2, 0}, {door, (hh - lintel) / 2, h})},
                                      .density  = 180,
                                      .mounts   = {{hull_end, {0, 0, -h}, {0, 0, -1}, {0, 1, 0}}, {hull_end, {0, 0, h}, {0, 0, 1}, {0, 1, 0}}}},
            structure_part_definition{.name = "Port cover", .category = "Structure", .pieces = {collar_box}, .density = 180, .mounts = plug_mount},
            structure_part_definition{.name              = "Propeller engine",
                                      .category          = "Propulsion",
                                      .pieces            = std::move(propeller),
                                      .density           = 300,
                                      .thrust            = {0, 2500, 0},
                                      .application_point = {0, 0.72f, 1.3f},
                                      .mounts            = plug_mount,
                                      .station           = glm::vec3{0, 0.2f, -h - 0.93f},
                                      .wz_operated       = true,
                                      .wz_air_breathing  = true},
            structure_part_definition{.name        = "Control surface",
                                      .category    = "Steering",
                                      .pieces      = {collar_box,
                                                      box({0, 0, -h - 0.2f}, {0.25f, 0.25f, 0.2f}),
                                                      box({0, 0.15f, -h - 0.56f}, {0.02f, 0.02f, 0.16f}),
                                                      box({0, 0.15f, -h - 0.75f}, {0.04f, 0.04f, 0.03f}),
                                                      box({0, 0, h + 0.26f}, {0.06f, 0.06f, 0.26f}),
                                                      box({0, 0, h + 0.52f + 0.75f}, {0.025f, 0.6f, 0.75f})},
                                      .density     = 250,
                                      .mounts      = plug_mount,
                                      .station     = glm::vec3{0, 0.15f, -h - 0.75f},
                                      .wz_operated = true},
            structure_part_definition{.name        = "Burner",
                                      .category    = "Lift",
                                      .pieces      = {collar_box,
                                                      loft(polygon(8, 0.3f), -h - 0.5f, -h, 1, 1),
                                                      box({0.15f, 0, -h - 0.66f}, {0.02f, 0.02f, 0.16f}),
                                                      box({0.15f, 0, -h - 0.85f}, {0.04f, 0.04f, 0.03f}),
                                                      loft(polygon(8, 0.25f), h, 0.6f, 1, 1),
                                                      box({0, 0, 0.62f}, {0.35f, 0.35f, 0.02f})},
                                      .density     = 400,
                                      .mounts      = plug_mount,
                                      .station     = glm::vec3{0.15f, 0, -h - 0.85f},
                                      .wz_operated = true},
            structure_part_definition{.name     = "Gas envelope",
                                      .category = "Lift",
                                      .pieces   = {loft(envelope_ring, -10, -6, 0.8f, 2.9f), loft(envelope_ring, -6, 0, 2.9f, 3.5f), loft(envelope_ring, 0, 6, 3.5f, 2.9f), loft(envelope_ring, 6, 10, 2.9f, 0.8f)},
                                      .density  = 0.25f},
            structure_part_definition{.name     = "Core drill",
                                      .category = "Industry",
                                      .pieces   = {collar_box,
                                                   loft(polygon(8, 0.35f), h, h + 0.4f, 1, 1),
                                                   loft(polygon(8, 0.18f), h + 0.4f, h + 1.6f, 1, 0.15f)},
                                      .density  = 600,
                                      .mounts   = plug_mount},
        };
    }();
    static_assert(static_cast<size_t>(part_kind::count) == 10);
    return definitions.at(static_cast<size_t>(kind));
}

auto part_mass(part_kind kind) -> float {
    const auto& definition = part_definition(kind);
    float       volume{};
    for (const auto& piece : definition.pieces)
        for (const auto& face : piece.faces)
            for (size_t i = 2; i < face.size(); ++i)
                volume += glm::dot(piece.vertices[face[0]], glm::cross(piece.vertices[face[i - 1]], piece.vertices[face[i]])) / 6;
    return volume * definition.density;
}

auto valid_part_pose(const structure_part& p) -> bool {
    return p.kind < part_kind::count && std::abs(glm::dot(p.rotation, p.rotation) - 1.f) < 0.0001f &&
           glm::dot(p.position, p.position) <= 256.f * 256.f;
}
auto valid_structure(const structure_rigid_group& group) -> bool {
    if (!group.revision || group.parts.empty() || group.parts.size() > max_structure_parts)
        return false;
    const auto& root = group.parts.front();
    if (root.id != 1 || root.welded_to || root.kind != part_kind::frame || root.position != glm::vec3{} || root.rotation != glm::quat{1, 0, 0, 0})
        return false;
    structure_part_id last{};
    for (const auto& p : group.parts) {
        if (!valid_part_pose(p) || p.id <= last || p.id > group.revision)
            return false;
        if (last && (!p.welded_to || p.welded_to >= p.id || std::ranges::find(group.parts, p.welded_to, &structure_part::id) == group.parts.end()))
            return false;
        last = p.id;
    }
    return true;
}
auto structure_radius(const structure_rigid_group& group) -> float {
    float radius{};
    for (const auto& p : group.parts)
        radius = std::max(radius, glm::length(p.position) + part_radius(p.kind));
    return radius;
}
auto structure_bounds(const structure_rigid_group& group) -> std::pair<glm::vec3, glm::vec3> {
    glm::vec3 lo{std::numeric_limits<float>::max()}, hi{std::numeric_limits<float>::lowest()};
    for (const auto& part : group.parts)
        for (const auto& piece : part_definition(part.kind).pieces)
            for (const auto& vertex : piece.vertices) {
                const auto point = part.position + part.rotation * vertex;
                lo               = glm::min(lo, point);
                hi               = glm::max(hi, point);
            }
    return {lo, hi};
}
auto overlaps_structure(const structure_part& part, glm::dvec3 origin, glm::quat rotation, const structure_rigid_group& other, glm::dvec3 other_origin, glm::quat other_rotation) -> bool {
    const auto delta = (origin - other_origin) + glm::dvec3{rotation * part.position};
    if (glm::length(delta) > structure_radius(other) + part_radius(part.kind))
        return false;
    const auto inverse = glm::conjugate(other_rotation);
    auto       local   = part;
    local.position     = inverse * glm::vec3{delta};
    local.rotation     = inverse * rotation * part.rotation;
    return std::ranges::any_of(other.parts, [&](const auto& p) { return part_gap(p, local) < -weld_tolerance; });
}
auto can_weld(const structure_rigid_group& group, const structure_part& candidate) -> bool {
    if (!valid_part_pose(candidate) || group.parts.size() >= max_structure_parts)
        return false;
    bool attached = false;
    for (const auto& part : group.parts) {
        const float gap = part_gap(part, candidate);
        if (gap < -weld_tolerance)
            return false;
        if (part.id == candidate.welded_to && gap <= weld_tolerance)
            attached = true;
    }
    return attached;
}

auto pick_structure(const structure_rigid_group& group, glm::vec3 origin, glm::vec3 direction, float reach) -> std::optional<structure_hit> {
    std::optional<structure_hit> hit;
    for (const auto& part : group.parts) {
        const auto inverse = glm::conjugate(part.rotation);
        const auto o = inverse * (origin - part.position), d = inverse * direction;
        for (const auto& piece : part_definition(part.kind).pieces) {
            float                        entry = 0, exit = reach;
            const std::vector<unsigned>* surface = nullptr;
            glm::vec3                    normal{};
            for (const auto& face : piece.faces) {
                const auto& v        = piece.vertices;
                const auto  n        = glm::normalize(glm::cross(v[face[1]] - v[face[0]], v[face[2]] - v[face[0]]));
                const float distance = glm::dot(n, v[face[0]] - o), denominator = glm::dot(n, d);
                if (std::abs(denominator) < 1e-7f) {
                    if (distance < 0) {
                        exit = -1;
                        break;
                    }
                } else if (denominator < 0) {
                    const float t = distance / denominator;
                    if (t > entry) {
                        entry   = t;
                        normal  = n;
                        surface = &face;
                    }
                } else
                    exit = std::min(exit, distance / denominator);
                if (entry > exit)
                    break;
            }
            if (!surface || entry > exit || (hit && entry >= hit->distance))
                continue;
            glm::vec3 center{};
            for (auto i : *surface)
                center += piece.vertices[i];
            hit = structure_hit{part.id, entry, origin + entry * direction, part.rotation * normal, part.position + part.rotation * (center / static_cast<float>(surface->size()))};
        }
    }
    return hit;
}
auto place_on_surface(const structure_hit& hit, part_kind kind, glm::quat rotation, bool center) -> structure_part {
    float support = INFINITY;
    for (const auto& piece : part_definition(kind).pieces)
        for (auto p : piece.vertices)
            support = std::min(support, glm::dot(rotation * p, hit.normal));
    return {.welded_to = hit.part, .kind = kind, .position = (center ? hit.face_center : hit.point) - hit.normal * support, .rotation = rotation};
}

auto wz_requires_mount(part_kind kind) -> bool {
    return std::ranges::any_of(part_definition(kind).mounts, [](const auto& mount) { return mount.kind == part_mount_kind::plug; });
}

auto snap_to_mount(const structure_rigid_group& group, glm::vec3 origin, glm::vec3 direction, float reach, part_kind kind, glm::quat rotation) -> std::optional<structure_part> {
    constexpr float        k_snap_distance = 1.2f;
    const auto             hit             = pick_structure(group, origin, direction, reach);
    const float            limit           = hit ? hit->distance + 1.5f : reach;
    const auto             basis           = [](glm::vec3 normal, glm::vec3 up) { return glm::mat3{glm::cross(up, normal), up, normal}; };
    // A mount another part already sits on is taken.
    std::vector<glm::vec3> used;
    for (const auto& part : group.parts)
        for (const auto& mount : part_definition(part.kind).mounts)
            used.push_back(part.position + part.rotation * mount.position);
    const auto                    taken = [&](glm::vec3 position) { return std::ranges::count_if(used, [&](glm::vec3 other) { return glm::distance(other, position) < 0.01f; }) > 1; };
    std::optional<structure_part> best;
    float                         best_score = INFINITY;
    for (const auto& mine : part_definition(kind).mounts) {
        const float along = glm::dot(glm::vec3{rotation.x, rotation.y, rotation.z}, mine.normal);
        const int   turns = static_cast<int>(std::lround(2 * std::atan2(along, rotation.w) / glm::half_pi<float>())) & 3;
        for (const auto& target : group.parts)
            for (const auto& theirs : part_definition(target.kind).mounts) {
                const bool face = mine.kind == part_mount_kind::hull_end && theirs.kind == part_mount_kind::hull_end;
                const bool plug = mine.kind == part_mount_kind::plug && theirs.kind == part_mount_kind::port;
                if (!face && !plug)
                    continue;
                const auto  position = target.position + target.rotation * theirs.position;
                const auto  normal   = target.rotation * theirs.normal;
                const float t        = glm::dot(position - origin, direction);
                const float distance = glm::length(origin + direction * t - position);
                // An open end is only offered from outside; a port from either side. Nearer mounts
                // win among those close to the ray, then the pose nearest the chosen rotation.
                if (t < 0 || t > limit || distance >= k_snap_distance || (face && glm::dot(normal, direction) > -0.2f) || taken(position))
                    continue;
                const auto  n     = face ? -normal : normal;
                const auto  up    = glm::angleAxis(static_cast<float>(turns) * glm::half_pi<float>(), n) * (target.rotation * theirs.up);
                const auto  q     = glm::normalize(glm::quat_cast(basis(n, up) * glm::transpose(basis(mine.normal, mine.up))));
                const float score = distance + 0.1f * t + 0.01f * (1 - std::abs(glm::dot(q, rotation)));
                if (score >= best_score)
                    continue;
                best       = structure_part{.welded_to = target.id, .kind = kind, .position = position - q * mine.position, .rotation = q};
                best_score = score;
            }
    }
    return best;
}

auto station_position(const structure_part& part) -> std::optional<glm::vec3> {
    if (part.kind >= part_kind::count)
        return std::nullopt;
    const auto& station = part_definition(part.kind).station;
    if (!station)
        return std::nullopt;
    return part.position + part.rotation * *station;
}
