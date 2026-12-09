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
        return std::array{
            structure_part_definition{{loft(frame, -1, 1, 1, 1)}, 120},
            structure_part_definition{{loft(engine, -0.55f, 0, 1, .65f), loft(engine, 0, .75f, .65f, 1.25f)}, 250, {0, 0, -6000}, {0, 0, .75f}}
        };
    }();
    return definitions.at(static_cast<size_t>(kind));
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
