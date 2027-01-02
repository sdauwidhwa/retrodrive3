#include "gameplay/structure.hpp"
#include "gameplay/game_content.hpp"
#include "gameplay/game_data_error.hpp"
#include "utils/deterministic_math.hpp"
#include <bit>
#include <map>
#include <mutex>
#include <numeric>
#include <set>

namespace {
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
constexpr float weld_tolerance      = 0.003f;
// Clearance every pipe and cable keeps from parts and other connections.
constexpr float k_connection_margin = 0.01f;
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
// A box around a stretch of tube, grown by its radius at both ends so bends leave no gaps.
auto segment_box(glm::vec3 p, glm::vec3 q, float radius) -> world_piece {
    const float length = glm::distance(p, q);
    const auto  u      = length > 1e-6f ? (q - p) / length : glm::vec3{1, 0, 0};
    const auto  v      = glm::normalize(glm::cross(u, std::abs(u.x) < 0.9f ? glm::vec3{1, 0, 0} : glm::vec3{0, 1, 0}));
    const auto  w      = glm::cross(u, v);
    const auto  center = (p + q) * 0.5f;
    world_piece box{
        .normals = {u, v, w},
        .edges   = {u, v, w}
    };
    for (unsigned i = 0; i < 8; ++i) {
        const auto vertex = center + u * ((i & 1 ? 1.f : -1.f) * (length * 0.5f + radius)) + v * ((i & 2 ? 1.f : -1.f) * radius) + w * ((i & 4 ? 1.f : -1.f) * radius);
        box.vertices.push_back(vertex);
        box.low  = glm::min(box.low, vertex);
        box.high = glm::max(box.high, vertex);
    }
    return box;
}
auto part_radius(const structure_part& part) -> float { return part_geometry_of(part)->radius; }
struct segment_gap {
    uint8_t first{}, second{};
    float   gap{};
};
// The smallest gap between each pair of the two parts' segments; none when the parts are farther
// apart than a weld.
auto segment_gaps(const structure_part& a, const part_geometry& a_geometry, const structure_part& b, const part_geometry& b_geometry) -> std::vector<segment_gap> {
    if (glm::distance(a.position, b.position) - a_geometry.radius - b_geometry.radius > weld_tolerance)
        return {};
    std::vector<segment_gap> gaps;
    for (uint8_t i = 0; i < a_geometry.segments(); ++i)
        for (uint8_t j = 0; j < b_geometry.segments(); ++j)
            gaps.push_back({i, j, INFINITY});
    std::vector<world_piece> v_b_pieces;
    for (const auto& q : b_geometry.pieces)
        v_b_pieces.push_back(transformed(q, b));
    for (size_t p = 0; p < a_geometry.pieces.size(); ++p) {
        const auto ap = transformed(a_geometry.pieces[p], a);
        for (size_t q = 0; q < v_b_pieces.size(); ++q) {
            auto& entry = gaps[a_geometry.piece_segments[p] * b_geometry.segments() + b_geometry.piece_segments[q]];
            entry.gap   = std::min(entry.gap, separation(ap, v_b_pieces[q]));
        }
    }
    return gaps;
}
auto part_gap(const structure_part& a, const structure_part& b) -> float {
    float gap = INFINITY;
    for (const auto& entry : segment_gaps(a, *part_geometry_of(a), b, *part_geometry_of(b)))
        gap = std::min(gap, entry.gap);
    return gap;
}

auto measure(part_geometry& geometry) -> void {
    geometry.piece_segments.resize(geometry.pieces.size());
    geometry.mount_segments.resize(geometry.mounts.size());
    geometry.radius          = 0;
    geometry.volume          = 0;
    geometry.segment_volumes = {};
    geometry.bounds_minimum  = glm::vec3{std::numeric_limits<float>::max()};
    geometry.bounds_maximum  = glm::vec3{std::numeric_limits<float>::lowest()};
    std::array<glm::vec3, 2> moments{};
    for (size_t p = 0; p < geometry.pieces.size(); ++p) {
        const auto& piece   = geometry.pieces[p];
        const auto  segment = geometry.piece_segments[p];
        for (const auto vertex : piece.vertices) {
            geometry.radius         = std::max(geometry.radius, glm::length(vertex));
            geometry.bounds_minimum = glm::min(geometry.bounds_minimum, vertex);
            geometry.bounds_maximum = glm::max(geometry.bounds_maximum, vertex);
        }
        // Tetrahedra from the part origin to each face triangle.
        for (const auto& face : piece.faces)
            for (size_t i = 2; i < face.size(); ++i) {
                const auto  a = piece.vertices[face[0]], b = piece.vertices[face[i - 1]], c = piece.vertices[face[i]];
                const float volume                 = glm::dot(a, glm::cross(b, c)) / 6;
                geometry.volume                   += volume;
                geometry.segment_volumes[segment] += volume;
                moments[segment]                  += volume * (a + b + c) / 4.f;
            }
    }
    for (size_t s = 0; s < 2; ++s)
        geometry.segment_centroids[s] = geometry.segment_volumes[s] > 0 ? moments[s] / geometry.segment_volumes[s] : glm::vec3{};
    if (geometry.pieces.empty())
        geometry.bounds_minimum = geometry.bounds_maximum = {};
}
// Corners indexed by their x, y and z bits, in a right-handed arrangement.
auto hexahedron(const auto& corner) -> convex_piece {
    constexpr std::array<std::array<int, 3>, 8> k_corners{
        {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}}
    };
    convex_piece piece;
    for (const auto [x, y, z] : k_corners)
        piece.vertices.push_back(corner(x, y, z));
    piece.faces = {
        {3, 2, 1, 0},
        {4, 5, 6, 7},
        {0, 1, 5, 4},
        {1, 2, 6, 5},
        {2, 3, 7, 6},
        {3, 0, 4, 7}
    };
    return piece;
}
// Floor, ceiling and both walls as the low and high corners of each across (x) and up (y).
auto section_slabs(const corridor_section& section) -> std::array<std::array<glm::vec2, 2>, 4> {
    const float w = section.width / 2, h = section.height / 2, t = section.wall_thickness;
    return {
        {{glm::vec2{-w, -h}, glm::vec2{w, -h + t}},
         {glm::vec2{-w, h - t}, glm::vec2{w, h}},
         {glm::vec2{-w, -h + t}, glm::vec2{-w + t, h - t}},
         {glm::vec2{w - t, -h + t}, glm::vec2{w, h - t}}}
    };
}
// The space inside the walls, along z for the given half length.
auto corridor_compartment(const corridor_section& section, float half_length, glm::vec3 center, glm::quat rotation, uint8_t segment) -> compartment_box {
    return {
        .center       = center,
        .half_extents = {section.width / 2 - section.wall_thickness, section.height / 2 - section.wall_thickness, half_length},
        .rotation     = rotation,
        .segment      = segment
    };
}
auto corridor_end(glm::vec3 position, glm::vec3 normal) -> part_mount {
    return {
        .kind     = part_mount_kind::hull_end,
        .position = position,
        .normal   = normal,
        .up       = {0, 1, 0}
    };
}
auto straight_corridor(const straight_corridor_shape& shape, float length) -> part_geometry {
    part_geometry geometry;
    for (const auto slab : section_slabs(shape.section))
        geometry.pieces.push_back(hexahedron([&](int x, int y, int z) { return glm::vec3{slab[x].x, slab[y].y, (z - 0.5f) * length}; }));
    geometry.mounts       = {corridor_end({0, 0, length / 2}, {0, 0, 1}), corridor_end({0, 0, -length / 2}, {0, 0, -1})};
    geometry.compartments = {corridor_compartment(shape.section, length / 2, {}, {1, 0, 0, 0}, 0)};
    return geometry;
}
// Segments of at most 15° approximate the arc with flat faces that meet at its ends.
auto bent_corridor(const bent_corridor_shape& shape, float degrees) -> part_geometry {
    const auto         segments = static_cast<int>(std::ceil(degrees / 15));
    const float        angle    = glm::radians(degrees);
    std::vector<float> v_cosines, v_sines;
    for (int i = 0; i <= segments; ++i) {
        const float turn = angle * (static_cast<float>(i) / static_cast<float>(segments) - 0.5f);
        v_cosines.push_back(deterministic_math::cos(turn));
        v_sines.push_back(deterministic_math::sin(turn));
    }
    const float   r = shape.bend_radius;
    part_geometry geometry;
    for (int i = 0; i < segments; ++i)
        for (const auto slab : section_slabs(shape.section))
            geometry.pieces.push_back(hexahedron([&](int x, int y, int z) {
                const float out = r + slab[x].x;
                return glm::vec3{out * v_cosines[i + z] - r, slab[y].y, out * v_sines[i + z]};
            }));
    const auto end     = [&](size_t i, float side) { return corridor_end({r * v_cosines[i] - r, 0, r * v_sines[i]}, side * glm::vec3{-v_sines[i], 0, v_cosines[i]}); };
    geometry.mounts    = {end(v_cosines.size() - 1, 1), end(0, -1)};
    // One box per segment, long enough at the outer wall to leave no gap between neighbours.
    const float across = shape.section.width / 2 - shape.section.wall_thickness;
    for (int i = 0; i < segments; ++i) {
        const float     middle = angle * ((static_cast<float>(i) + 0.5f) / static_cast<float>(segments) - 0.5f);
        const glm::vec3 center{r * deterministic_math::cos(middle) - r, 0, r * deterministic_math::sin(middle)};
        const float     half_length = (r + across) * deterministic_math::sin(angle / static_cast<float>(2 * segments)) / deterministic_math::cos(angle / static_cast<float>(2 * segments));
        geometry.compartments.push_back(corridor_compartment(shape.section, half_length, center, deterministic_math::angle_axis(-middle, glm::vec3{0, 1, 0}), 0));
    }
    return geometry;
}
// A convex solid of revolution about +Y with twelve sides, through rings of height and radius in
// rising order; a ring of radius zero is a single point, and the end rings close with caps.
auto lathe(std::span<const std::pair<float, float>> rings) -> part_geometry {
    constexpr int         k_sides = 12;
    convex_piece          piece;
    std::vector<unsigned> v_first;
    for (const auto& [height, radius] : rings) {
        v_first.push_back(static_cast<unsigned>(piece.vertices.size()));
        if (radius <= 0)
            piece.vertices.push_back({0, height, 0});
        else
            for (int k = 0; k < k_sides; ++k) {
                const float angle = glm::two_pi<float>() * static_cast<float>(k) / k_sides;
                piece.vertices.push_back({radius * deterministic_math::cos(angle), height, radius * deterministic_math::sin(angle)});
            }
    }
    const auto at = [&](size_t ring, int k) { return rings[ring].second <= 0 ? v_first[ring] : v_first[ring] + static_cast<unsigned>(k % k_sides); };
    for (size_t ring = 0; ring + 1 < rings.size(); ++ring)
        for (int k = 0; k < k_sides; ++k) {
            std::vector<unsigned> face{at(ring, k), at(ring + 1, k)};
            if (rings[ring + 1].second > 0)
                face.push_back(at(ring + 1, k + 1));
            if (rings[ring].second > 0)
                face.push_back(at(ring, k + 1));
            piece.faces.push_back(std::move(face));
        }
    if (rings.front().second > 0) {
        auto& cap = piece.faces.emplace_back();
        for (int k = 0; k < k_sides; ++k)
            cap.push_back(at(0, k));
    }
    if (rings.back().second > 0) {
        auto& cap = piece.faces.emplace_back();
        for (int k = k_sides - 1; k >= 0; --k)
            cap.push_back(at(rings.size() - 1, k));
    }
    part_geometry geometry;
    geometry.pieces.push_back(std::move(piece));
    return geometry;
}
auto crown(tree_canopy_shape canopy, float height, float radius) -> part_geometry {
    if (canopy == tree_canopy_shape::cone) {
        const std::array rings{
            std::pair{0.0f,   radius},
            std::pair{height, 0.0f  }
        };
        return lathe(rings);
    }
    const std::array rings{
        std::pair{0.0f,           0.0f          },
        std::pair{0.25f * height, radius        },
        std::pair{0.7f * height,  0.85f * radius},
        std::pair{height,         0.0f          }
    };
    return lathe(rings);
}
auto cube(float edge) -> part_geometry {
    part_geometry geometry;
    geometry.pieces.push_back(hexahedron([&](int x, int y, int z) { return (glm::vec3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)} - 0.5f) * edge; }));
    return geometry;
}
auto hinged_corridor(const hinged_corridor_shape& shape, float degrees) -> part_geometry {
    const float   length = shape.half_length;
    const auto    turn   = deterministic_math::angle_axis(glm::radians(degrees), glm::vec3{0, 1, 0});
    part_geometry geometry;
    for (uint8_t segment = 0; segment < 2; ++segment)
        for (const auto slab : section_slabs(shape.section)) {
            geometry.pieces.push_back(hexahedron([&](int x, int y, int z) {
                const glm::vec3 corner{slab[x].x, slab[y].y, static_cast<float>(z + segment - 1) * length};
                return segment ? turn * corner : corner;
            }));
            geometry.piece_segments.push_back(segment);
        }
    geometry.mounts         = {corridor_end({0, 0, -length}, {0, 0, -1}), corridor_end(turn * glm::vec3{0, 0, length}, turn * glm::vec3{0, 0, 1})};
    geometry.mount_segments = {0, 1};
    geometry.compartments   = {corridor_compartment(shape.section, length / 2, {0, 0, -length / 2}, {1, 0, 0, 0}, 0), corridor_compartment(shape.section, length / 2, turn * glm::vec3{0, 0, length / 2}, turn, 1)};
    geometry.hinge          = part_hinge{
        .axis         = {0, 1, 0},
        .angle        = degrees,
        .minimum      = shape.angle_minimum,
        .maximum      = shape.angle_maximum,
        .motor_torque = shape.motor_torque
    };
    return geometry;
}
}

auto compile_connection_kind_definition(const connection_kind_definition& definition) -> void {
    const auto positive     = [](float value) { return value > 0 && std::isfinite(value); };
    const auto not_negative = [](float value) { return value >= 0 && std::isfinite(value); };
    if (!positive(definition.radius))
        throw game_data_field_error("radius", "needs a positive radius");
    if (!positive(definition.length_maximum))
        throw game_data_field_error("length_maximum", "needs a positive maximum length");
    if (!not_negative(definition.bend_radius_minimum))
        throw game_data_field_error("bend_radius_minimum", "needs a finite bend radius of at least 0");
    if (!not_negative(definition.linear_density))
        throw game_data_field_error("linear_density", "needs a finite linear density of at least 0");
    if ((definition.form == connection_form::shaft) != definition.joint_angle_maximum.has_value())
        throw game_data_field_error("joint_angle_maximum", "needs a joint angle limit if and only if it is a shaft");
    if (definition.joint_angle_maximum && !(*definition.joint_angle_maximum > 0 && *definition.joint_angle_maximum < 90))
        throw game_data_field_error("joint_angle_maximum", "needs a joint angle limit between 0 and 90 degrees");
    if ((definition.form == connection_form::shaft) != definition.torque_rating.has_value() || (definition.torque_rating && !positive(*definition.torque_rating)))
        throw game_data_field_error("torque_rating", "needs a positive torque rating if and only if it is a shaft");
    if (definition.form == connection_form::shaft && definition.bend_radius_minimum != 0)
        throw game_data_field_error("bend_radius_minimum", "is a shaft, which has no bend radius");
    if (const auto& power = definition.power) {
        if (definition.form != connection_form::cable)
            throw game_data_field_error("power", "carries power but is not a cable");
        if (!positive(power->voltage))
            throw game_data_field_error("power/voltage", "needs a positive voltage");
        if (!positive(power->reach))
            throw game_data_field_error("power/reach", "needs a positive reach");
        if ((power->current == power_current::ac) != (power->phases > 0))
            throw game_data_field_error("power/phases", "needs phases if and only if it is AC");
    }
}

auto compile_part_definition(structure_part_definition& definition) -> void {
    const auto positive = [](float value) { return value > 0 && std::isfinite(value); };
    if (!(definition.drag_coefficient >= 0 && std::isfinite(definition.drag_coefficient)))
        throw game_data_field_error("drag_coefficient", "needs a drag coefficient of 0 or more");
    if (const auto& kind = definition.shape.kind) {
        if (!definition.shape.pieces.empty())
            throw game_data_field_error("shape/pieces", "has pieces besides a shape kind");
        if (!definition.mounts.empty())
            throw game_data_field_error("mounts", "has mounts besides a shape kind, which places them");
        const auto check_section = [&](const corridor_section& section) {
            if (!positive(section.wall_thickness))
                throw game_data_field_error("shape/kind/section/wall_thickness", "needs a positive wall thickness");
            if (!positive(section.width) || !(section.width > 2 * section.wall_thickness))
                throw game_data_field_error("shape/kind/section/width", "needs a width of more than two walls");
            if (!positive(section.height) || !(section.height > 2 * section.wall_thickness))
                throw game_data_field_error("shape/kind/section/height", "needs a height of more than floor and ceiling");
        };
        if (const auto* p_straight = std::get_if<straight_corridor_shape>(&*kind)) {
            check_section(p_straight->section);
            if (!positive(p_straight->length_minimum) || !(p_straight->length_maximum >= p_straight->length_minimum) || !std::isfinite(p_straight->length_maximum))
                throw game_data_field_error("shape/kind/length_maximum", "needs a positive minimum length no greater than a finite maximum");
        }
        if (const auto* p_bent = std::get_if<bent_corridor_shape>(&*kind)) {
            check_section(p_bent->section);
            if (!positive(p_bent->bend_radius) || !(p_bent->bend_radius > p_bent->section.width / 2))
                throw game_data_field_error("shape/kind/bend_radius", "needs a bend radius of more than half the width");
            if (!positive(p_bent->angle_minimum) || !(p_bent->angle_maximum >= p_bent->angle_minimum) || !(p_bent->angle_maximum <= 180))
                throw game_data_field_error("shape/kind/angle_maximum", "needs a positive minimum angle no greater than a maximum of at most 180 degrees");
        }
        if (const auto* p_hinged = std::get_if<hinged_corridor_shape>(&*kind)) {
            check_section(p_hinged->section);
            if (!positive(p_hinged->half_length))
                throw game_data_field_error("shape/kind/half_length", "needs a positive half length");
            if (!(p_hinged->angle_minimum > -180) || !(p_hinged->angle_maximum >= p_hinged->angle_minimum) || !(p_hinged->angle_maximum - p_hinged->angle_minimum <= 180))
                throw game_data_field_error("shape/kind/angle_maximum", "needs angle limits at most 180 degrees apart, the minimum above -180");
            if (!positive(p_hinged->motor_torque))
                throw game_data_field_error("shape/kind/motor_torque", "needs a positive motor torque");
        }
        if (const auto* p_cube = std::get_if<cube_shape>(&*kind); p_cube && !(p_cube->edge_minimum > 0.02f && p_cube->edge_maximum >= p_cube->edge_minimum && std::isfinite(p_cube->edge_maximum)))
            throw game_data_field_error("shape/kind/edge_maximum", "needs a minimum edge of more than 0.02 m no greater than a finite maximum");
        const auto check_range = [](float minimum, float maximum, std::string_view field) {
            if (!(minimum > 0.02f && maximum >= minimum && std::isfinite(maximum)))
                throw game_data_field_error(fmt::format("shape/kind/{}_maximum", field), fmt::format("needs a minimum {} of more than 0.02 m no greater than a finite maximum", field));
        };
        if (const auto* p_cylinder = std::get_if<cylinder_shape>(&*kind)) {
            check_range(p_cylinder->length_minimum, p_cylinder->length_maximum, "length");
            check_range(p_cylinder->radius_minimum, p_cylinder->radius_maximum, "radius");
        }
        if (const auto* p_crown = std::get_if<crown_shape>(&*kind)) {
            if (std::to_underlying(p_crown->canopy) >= std::to_underlying(tree_canopy_shape::count))
                throw game_data_field_error("shape/kind/canopy", "needs a cone or round crown");
            check_range(p_crown->height_minimum, p_crown->height_maximum, "height");
            check_range(p_crown->radius_minimum, p_crown->radius_maximum, "radius");
        }
        if (find_module<compartment_module>(definition))
            throw game_data_field_error("modules", "has a compartment module besides a shape kind, which makes its compartments");
        if (std::holds_alternative<hinged_corridor_shape>(*kind) && find_module<foundation_module>(definition))
            throw game_data_field_error("modules", "has a foundation module on a hinged part, whose halves would both be held still");
        definition.geometry.reset();
    } else if (definition.shape.pieces.empty())
        throw game_data_field_error("shape/pieces", "has no pieces");
    const auto check_pieces = [](std::span<const convex_piece> pieces, std::string_view field) {
        for (size_t p = 0; p < pieces.size(); ++p) {
            const auto& piece = pieces[p];
            if (piece.vertices.size() < 4)
                throw game_data_field_error(fmt::format("{}/{}/vertices", field, p), "has a piece with fewer than 4 vertices");
            if (piece.faces.size() < 4)
                throw game_data_field_error(fmt::format("{}/{}/faces", field, p), "has a piece with fewer than 4 faces");
            for (size_t f = 0; f < piece.faces.size(); ++f)
                if (piece.faces[f].size() < 3 || std::ranges::any_of(piece.faces[f], [&](unsigned i) { return i >= piece.vertices.size(); }))
                    throw game_data_field_error(fmt::format("{}/{}/faces/{}", field, p, f), "has a face with fewer than 3 vertices or a vertex out of range");
            for (size_t v = 0; v < piece.vertices.size(); ++v) {
                const auto vertex = piece.vertices[v];
                if (!std::isfinite(vertex.x) || !std::isfinite(vertex.y) || !std::isfinite(vertex.z))
                    throw game_data_field_error(fmt::format("{}/{}/vertices/{}", field, p, v), "has a vertex that is not finite");
            }
        }
    };
    check_pieces(definition.shape.pieces, "shape/pieces");
    if (!definition.shape.kind) {
        part_geometry geometry{.pieces = definition.shape.pieces, .mounts = definition.mounts};
        for (size_t m = 0; m < definition.modules.size(); ++m)
            if (const auto* p_compartments = std::get_if<compartment_module>(&definition.modules[m]))
                for (size_t c = 0; c < p_compartments->compartments.size(); ++c) {
                    const auto& compartment = p_compartments->compartments[c];
                    if (!std::isfinite(compartment.center.x + compartment.center.y + compartment.center.z) || !positive(compartment.half_extents.x) || !positive(compartment.half_extents.y) || !positive(compartment.half_extents.z))
                        throw game_data_field_error(fmt::format("modules/{}/compartments/{}", m, c), "needs a finite centre and positive half extents");
                    geometry.compartments.push_back({.center = compartment.center, .half_extents = compartment.half_extents});
                }
        measure(geometry);
        definition.geometry = std::make_shared<const part_geometry>(std::move(geometry));
    }
    if (!positive(definition.density))
        throw game_data_field_error("density", "needs a positive density");
    for (size_t s = 0; s < definition.sockets.size(); ++s) {
        auto& socket = definition.sockets[s];
        if (!std::isfinite(socket.position.x + socket.position.y + socket.position.z))
            throw game_data_field_error(fmt::format("sockets/{}/position", s), "has a socket with a non-finite position");
        const float length = glm::length(socket.direction);
        if (!(length > 0.5f) || !std::isfinite(length))
            throw game_data_field_error(fmt::format("sockets/{}/direction", s), "has a socket without a direction");
        socket.direction /= length;
    }
    if (std::ranges::count_if(definition.modules, [](const auto& module) { return std::holds_alternative<gameplay_container_module>(module); }) > 1)
        throw game_data_field_error("modules", "has more than one gameplay container module");
    if (std::ranges::count_if(definition.modules, [](const auto& module) { return std::holds_alternative<part_item_module>(module); }) > 1)
        throw game_data_field_error("modules", "has more than one part item module");
    for (size_t m = 0; m < definition.modules.size(); ++m) {
        if (const auto* p_chopped = std::get_if<choppable_module>(&definition.modules[m])) {
            if (!positive(p_chopped->work_per_cubic_metre))
                throw game_data_field_error(fmt::format("modules/{}/work_per_cubic_metre", m), "needs a positive work per cubic metre");
            for (size_t y = 0; y < p_chopped->yields.size(); ++y)
                if (!(p_chopped->yields[y].per_cubic_metre >= 0 && p_chopped->yields[y].per_cubic_metre <= 10000))
                    throw game_data_field_error(fmt::format("modules/{}/yields/{}/per_cubic_metre", m, y), "needs a count from 0 to 10000");
        }
        if (const auto* p_item = std::get_if<part_item_module>(&definition.modules[m])) {
            if (std::to_underlying(p_item->category) >= std::to_underlying(item_category::count) || p_item->category == item_category::held)
                throw game_data_field_error(fmt::format("modules/{}/category", m), "needs an item category other than held");
            if (definition.shape.kind)
                throw game_data_field_error(fmt::format("modules/{}", m), "has a part item module on a part with parameters, which is no item");
        }
        if (const auto* p_storage = std::get_if<gameplay_container_module>(&definition.modules[m])) {
            if (p_storage->inventories.empty() || p_storage->inventories.size() > UINT8_MAX)
                throw game_data_field_error(fmt::format("modules/{}/inventories", m), "has a gameplay container without inventories, or more than 255");
            for (size_t i = 0; i < p_storage->inventories.size(); ++i)
                if (p_storage->inventories[i].wz_worn || !(p_storage->inventories[i].capacity_volume > 0) || !std::isfinite(p_storage->inventories[i].capacity_volume))
                    throw game_data_field_error(fmt::format("modules/{}/inventories/{}", m, i), "needs a positive capacity and nothing worn");
            if (!p_storage->fill_steps.empty() && definition.shape.kind)
                throw game_data_field_error(fmt::format("modules/{}/fill_steps", m), "has fill steps on a part with parameters, whose pieces they would not follow");
            for (size_t step = 0; step < p_storage->fill_steps.size(); ++step) {
                const auto& value = p_storage->fill_steps[step];
                if (!(value.fill >= 0 && value.fill <= 1) || (step && !(value.fill > p_storage->fill_steps[step - 1].fill)))
                    throw game_data_field_error(fmt::format("modules/{}/fill_steps/{}/fill", m, step), "needs a fill from 0 to 1, above the step before");
                if (value.pieces.empty())
                    throw game_data_field_error(fmt::format("modules/{}/fill_steps/{}/pieces", m, step), "has no pieces");
                check_pieces(value.pieces, fmt::format("modules/{}/fill_steps/{}/pieces", m, step));
            }
        }
        if (const auto* p_drill = std::get_if<core_drill_module>(&definition.modules[m])) {
            if (!(p_drill->seconds_per_unit > 0 && std::isfinite(p_drill->seconds_per_unit)))
                throw game_data_field_error(fmt::format("modules/{}/seconds_per_unit", m), "has a core drill without a positive time per unit");
            if (!(p_drill->storage_reach > 0))
                throw game_data_field_error(fmt::format("modules/{}/storage_reach", m), "has a core drill without a positive storage reach");
        }
        if (const auto* p_envelope = std::get_if<lifting_gas_envelope_module>(&definition.modules[m]))
            for (const auto& [field, value] : {
                     std::pair{"gas_molar_mass",      p_envelope->gas_molar_mass     },
                     {"gas_specific_heat",   p_envelope->gas_specific_heat  },
                     {"cooling_seconds",     p_envelope->cooling_seconds    },
                     {"maximum_temperature", p_envelope->maximum_temperature},
                     {"lift_multiplier",     p_envelope->lift_multiplier    }
            })
                if (!positive(value))
                    throw game_data_field_error(fmt::format("modules/{}/{}", m, field), "needs a positive value");
        if (const auto* p_surface = std::get_if<control_surface_module>(&definition.modules[m])) {
            const auto unit = [](glm::vec3 value) { return std::abs(glm::length(value) - 1) < 1e-3f; };
            if (!unit(p_surface->normal) || !unit(p_surface->hinge_axis) || std::abs(glm::dot(p_surface->normal, p_surface->hinge_axis)) > 1e-3f)
                throw game_data_field_error(fmt::format("modules/{}/normal", m), "needs a unit normal at right angles to a unit hinge axis");
            for (const auto& [field, value] : {
                     std::pair{"area",                     p_surface->area                    },
                     {"maximum_deflection",       p_surface->maximum_deflection      },
                     {"normal_force_coefficient", p_surface->normal_force_coefficient}
            })
                if (!positive(value))
                    throw game_data_field_error(fmt::format("modules/{}/{}", m, field), "needs a positive value");
        }
        if (const auto* p_burner = std::get_if<burner_module>(&definition.modules[m]); p_burner && !positive(p_burner->heat_power))
            throw game_data_field_error(fmt::format("modules/{}/heat_power", m), "needs a positive heat power");
        std::visit(
            [&]<class M>(const M& value) {
                if constexpr (requires { value.inertia; })
                    if (!(value.inertia >= 0 && std::isfinite(value.inertia)))
                        throw game_data_field_error(fmt::format("modules/{}/inertia", m), "needs an inertia of zero or more");
            },
            definition.modules[m]);
        if (const auto* p_crank = std::get_if<hand_crank_module>(&definition.modules[m]))
            for (const auto& [field, value] : {
                     std::pair{"stall_torque", p_crank->stall_torque},
                     {"free_speed",   p_crank->free_speed  }
            })
                if (!positive(value))
                    throw game_data_field_error(fmt::format("modules/{}/{}", m, field), "needs a positive value");
        if (const auto* p_machine = std::get_if<crafting_machine_module>(&definition.modules[m])) {
            if (!positive(p_machine->load))
                throw game_data_field_error(fmt::format("modules/{}/load", m), "needs a positive value");
            if (!(p_machine->drag >= 0 && std::isfinite(p_machine->drag)))
                throw game_data_field_error(fmt::format("modules/{}/drag", m), "needs a drag of zero or more");
            const auto* p_storage = find_module<gameplay_container_module>(definition);
            if (!p_storage || p_storage->inventories.size() != 2)
                throw game_data_field_error(fmt::format("modules/{}", m), "needs a gameplay container with two inventories, staging and output");
            if (!find_module<seat_module>(definition))
                throw game_data_field_error(fmt::format("modules/{}", m), "needs a seat for its operator");
            if (!std::ranges::contains(definition.sockets, std::string{}, &part_socket::port))
                throw game_data_field_error(fmt::format("modules/{}", m), "needs a shaft socket without a port");
        }
        if (const auto* p_excavator = std::get_if<excavator_module>(&definition.modules[m])) {
            for (const auto& [field, value] : {
                     std::pair{"reach",         p_excavator->reach        },
                     {"work_per_unit", p_excavator->work_per_unit},
                     {"load",          p_excavator->load         }
            })
                if (!positive(value))
                    throw game_data_field_error(fmt::format("modules/{}/{}", m, field), "needs a positive value");
            if (!(p_excavator->drag >= 0 && std::isfinite(p_excavator->drag)))
                throw game_data_field_error(fmt::format("modules/{}/drag", m), "needs a drag of zero or more");
            if (const auto* p_storage = find_module<gameplay_container_module>(definition); !p_storage || p_storage->inventories.size() != 1)
                throw game_data_field_error(fmt::format("modules/{}", m), "needs a gameplay container with one inventory, its output");
            if (!std::ranges::contains(definition.sockets, std::string{}, &part_socket::port))
                throw game_data_field_error(fmt::format("modules/{}", m), "needs a shaft socket without a port");
        }
        if (const auto* p_flywheel = std::get_if<flywheel_module>(&definition.modules[m]); p_flywheel && !(p_flywheel->drag >= 0 && std::isfinite(p_flywheel->drag)))
            throw game_data_field_error(fmt::format("modules/{}/drag", m), "needs a drag of zero or more");
        if (const auto* p_spring = std::get_if<torsion_spring_module>(&definition.modules[m]))
            for (const auto& [field, value] : {
                     std::pair{"stiffness",     p_spring->stiffness    },
                     {"torque_rating", p_spring->torque_rating}
            })
                if (!positive(value))
                    throw game_data_field_error(fmt::format("modules/{}/{}", m, field), "needs a positive value");
        if (const auto* p_propeller = std::get_if<shaft_propeller_module>(&definition.modules[m])) {
            for (const auto& [field, value] : {
                     std::pair{"thrust_coefficient", p_propeller->thrust_coefficient},
                     {"torque_coefficient", p_propeller->torque_coefficient},
                     {"radius",             p_propeller->radius            },
                     {"pitch",              p_propeller->pitch             }
            })
                if (!positive(value))
                    throw game_data_field_error(fmt::format("modules/{}/{}", m, field), "needs a positive value");
            if (p_propeller->thrust_coefficient * p_propeller->pitch > p_propeller->torque_coefficient)
                throw game_data_field_error(fmt::format("modules/{}/torque_coefficient", m), "needs at least the thrust coefficient times the pitch, or the propeller would give more than it takes");
            if (std::abs(glm::length(p_propeller->thrust_direction) - 1) > 1e-3f)
                throw game_data_field_error(fmt::format("modules/{}/thrust_direction", m), "needs a unit direction");
            const auto& axis = p_propeller->head_axis;
            if (axis != glm::vec3{} && !(std::abs(glm::length(axis) - 1) <= 1e-3f && std::abs(glm::dot(axis, p_propeller->thrust_direction)) <= 1e-3f))
                throw game_data_field_error(fmt::format("modules/{}/head_axis", m), "needs a unit direction square to the thrust direction, or zero");
            check_pieces(p_propeller->head_pieces, fmt::format("modules/{}/head_pieces", m));
            check_pieces(p_propeller->rotor_pieces, fmt::format("modules/{}/rotor_pieces", m));
        }
        if (const auto* p_gearbox = std::get_if<gearbox_module>(&definition.modules[m])) {
            if (!positive(p_gearbox->torque_rating))
                throw game_data_field_error(fmt::format("modules/{}/torque_rating", m), "needs a positive torque rating");
            if (p_gearbox->ports.size() < 2)
                throw game_data_field_error(fmt::format("modules/{}/ports", m), "has a gearbox with fewer than two ports");
            for (size_t i = 0; i < p_gearbox->ports.size(); ++i) {
                const auto& port = p_gearbox->ports[i];
                if (!(port.speed != 0) || !std::isfinite(port.speed))
                    throw game_data_field_error(fmt::format("modules/{}/ports/{}/speed", m, i), "has a gearbox port without a nonzero speed");
                if (port.port.empty() || std::ranges::count(definition.sockets, port.port, &part_socket::port) != 1 || std::ranges::count(p_gearbox->ports, port.port, &gearbox_port::port) != 1)
                    throw game_data_field_error(fmt::format("modules/{}/ports/{}/port", m, i), "has a gearbox port without exactly one socket");
            }
        }
    }
}

auto part_parameters(part_kind kind) -> std::vector<part_parameter> {
    const auto& shape = part_definition(kind).shape.kind;
    if (!shape)
        return {};
    if (const auto* p_straight = std::get_if<straight_corridor_shape>(&*shape))
        return {
            {.name = "Length", .unit = "m", .minimum = p_straight->length_minimum, .maximum = p_straight->length_maximum, .increment = 0.1f}
        };
    if (const auto* p_cube = std::get_if<cube_shape>(&*shape))
        return {
            {.name = "Edge", .unit = "m", .minimum = p_cube->edge_minimum, .maximum = p_cube->edge_maximum, .increment = 0.01f}
        };
    if (const auto* p_cylinder = std::get_if<cylinder_shape>(&*shape))
        return {
            {.name = "Length", .unit = "m", .minimum = p_cylinder->length_minimum, .maximum = p_cylinder->length_maximum, .increment = 0.01f},
            {.name = "Radius", .unit = "m", .minimum = p_cylinder->radius_minimum, .maximum = p_cylinder->radius_maximum, .increment = 0.01f}
        };
    if (const auto* p_crown = std::get_if<crown_shape>(&*shape))
        return {
            {.name = "Height", .unit = "m", .minimum = p_crown->height_minimum, .maximum = p_crown->height_maximum, .increment = 0.01f},
            {.name = "Radius", .unit = "m", .minimum = p_crown->radius_minimum, .maximum = p_crown->radius_maximum, .increment = 0.01f}
        };
    const auto [minimum, maximum] = std::visit([](const auto& angled) -> std::pair<float, float> {
        if constexpr (requires { angled.angle_minimum; })
            return {angled.angle_minimum, angled.angle_maximum};
        else
            return {};
    },
                                               *shape);
    return {
        {.name = "Angle", .unit = "°", .minimum = minimum, .maximum = maximum, .increment = 1}
    };
}
auto minimum_part_parameters(part_kind kind) -> std::vector<float> {
    std::vector<float> values;
    for (const auto& parameter : part_parameters(kind))
        values.push_back(parameter.minimum);
    return values;
}
namespace {
auto valid_part_parameters(part_kind kind, std::span<const float> values) -> bool {
    const auto ranges = part_parameters(kind);
    if (values.size() != ranges.size())
        return false;
    for (size_t i = 0; i < values.size(); ++i)
        if (!(values[i] >= ranges[i].minimum && values[i] <= ranges[i].maximum) || (values[i] == 0 && std::signbit(values[i])))
            return false;
    return true;
}
}

// Geometry for parameters is made on first use; the cache is emptied rather than left to grow
// with every value a player tries, and callers keep what they hold.
auto part_geometry_of(part_kind kind, std::span<const float> parameters) -> std::shared_ptr<const part_geometry> {
    const auto& definition = part_definition(kind);
    if (!definition.shape.kind)
        return definition.geometry;
    if (!valid_part_parameters(kind, parameters))
        throw std::invalid_argument(fmt::format("invalid parameters for {}", definition.editor_name));
    using geometry_key = std::pair<const structure_part_definition*, std::vector<uint32_t>>;
    static std::mutex                                                   mutex;
    static std::map<geometry_key, std::shared_ptr<const part_geometry>> v_by_parameters;
    geometry_key                                                        key{&definition, {}};
    for (const float value : parameters)
        key.second.push_back(std::bit_cast<uint32_t>(value));
    {
        std::scoped_lock lock(mutex);
        if (const auto found = v_by_parameters.find(key); found != v_by_parameters.end())
            return found->second;
    }
    auto geometry = std::visit([&](const auto& shape) {
        using shape_type = std::decay_t<decltype(shape)>;
        if constexpr (std::is_same_v<shape_type, straight_corridor_shape>)
            return straight_corridor(shape, parameters[0]);
        else if constexpr (std::is_same_v<shape_type, bent_corridor_shape>)
            return bent_corridor(shape, parameters[0]);
        else if constexpr (std::is_same_v<shape_type, cube_shape>)
            return cube(parameters[0]);
        else if constexpr (std::is_same_v<shape_type, cylinder_shape>) {
            const std::array rings{
                std::pair{0.0f,          parameters[1]},
                std::pair{parameters[0], parameters[1]}
            };
            return lathe(rings);
        } else if constexpr (std::is_same_v<shape_type, crown_shape>)
            return crown(shape.canopy, parameters[0], parameters[1]);
        else
            return hinged_corridor(shape, parameters[0]);
    },
                               *definition.shape.kind);
    measure(geometry);
    auto             made = std::make_shared<const part_geometry>(std::move(geometry));
    std::scoped_lock lock(mutex);
    if (v_by_parameters.size() >= 4096)
        v_by_parameters.clear();
    v_by_parameters.emplace(std::move(key), made);
    return made;
}
auto part_geometry_of(const structure_part& part) -> std::shared_ptr<const part_geometry> { return part_geometry_of(part.kind, part.parameters); }
auto container_fill_step_of(const gameplay_container_module& storage, std::span<const inventory_instance> held) -> std::optional<size_t> {
    if (storage.fill_steps.empty() || std::ranges::all_of(held, [](const inventory_instance& inventory) { return inventory.content.empty(); }))
        return std::nullopt;
    double used{}, capacity{};
    for (size_t i = 0; i < held.size() && i < storage.inventories.size(); ++i) {
        used     += inventory_volume(held[i]);
        capacity += storage.inventories[i].capacity_volume;
    }
    std::optional<size_t> step;
    for (size_t i = 0; i < storage.fill_steps.size(); ++i)
        if (used >= storage.fill_steps[i].fill * capacity)
            step = i;
    return step;
}

auto part_mass(const structure_part& part) -> float { return part_geometry_of(part)->volume * part_density(part); }

auto part_density(const structure_part& part) -> float { return part_definition(part.kind).density * mass_factor(part.material.qualities); }

auto valid_part_pose(const structure_part& p) -> bool {
    return serial_valid(p.kind) && std::abs(glm::dot(p.rotation, p.rotation) - 1.f) < 0.0001f &&
           glm::dot(p.position, p.position) <= 256.f * 256.f && valid_part_parameters(p.kind, p.parameters) && p.damage >= 0 && p.damage < 1 && valid_item_material(p.material) &&
           (!p.wz_rigid || std::holds_alternative<hinged_corridor_shape>(part_definition(p.kind).shape.kind.value_or(part_shape_kind{})));
}

namespace {
struct disjoint_sets {
    std::vector<uint32_t> v_parents;
    explicit disjoint_sets(size_t count)
        : v_parents(count) { std::iota(v_parents.begin(), v_parents.end(), 0u); }
    auto find(uint32_t item) -> uint32_t {
        while (v_parents[item] != item)
            item = v_parents[item] = v_parents[v_parents[item]];
        return item;
    }
    auto join(uint32_t a, uint32_t b) -> void { v_parents[find(a)] = find(b); }
};
auto part_index(const structure_layout& layout, structure_part_id id) -> std::optional<uint32_t> {
    const auto found = std::ranges::lower_bound(layout.parts, id, {}, &structure_part::id);
    if (found == layout.parts.end() || found->id != id)
        return std::nullopt;
    return static_cast<uint32_t>(found - layout.parts.begin());
}
// Whether every part but the one skipped reaches every other through welds; a hinge holds its
// segments together here.
auto wz_connected(const structure_layout& layout, structure_part_id skipped) -> bool {
    disjoint_sets sets(layout.parts.size());
    for (const auto& weld : layout.welds)
        if (weld.ends[0].part != skipped && weld.ends[1].part != skipped)
            sets.join(*part_index(layout, weld.ends[0].part), *part_index(layout, weld.ends[1].part));
    std::optional<uint32_t> first;
    for (uint32_t i = 0; i < layout.parts.size(); ++i) {
        if (layout.parts[i].id == skipped)
            continue;
        if (!first)
            first = sets.find(i);
        else if (sets.find(i) != *first)
            return false;
    }
    return true;
}
}

auto valid_structure(const structure_layout& layout) -> bool {
    if (!layout.revision || layout.parts.empty())
        return false;
    structure_part_id last{};
    for (const auto& p : layout.parts) {
        if (!valid_part_pose(p) || p.id <= last || p.id > layout.revision)
            return false;
        last = p.id;
    }
    for (const auto& weld : layout.welds) {
        if (weld.ends[0].part <= weld.ends[1].part)
            return false;
        for (const auto end : weld.ends) {
            const auto index = part_index(layout, end.part);
            if (!index || end.segment >= part_geometry_of(layout.parts[*index])->segments())
                return false;
        }
    }
    if (std::ranges::adjacent_find(layout.welds, std::greater_equal{}) != layout.welds.end() || !wz_connected(layout, 0))
        return false;
    std::vector<structure_socket> used;
    for (const auto& connection : layout.connections) {
        const auto a = find_socket(layout, connection.ends[0]), b = find_socket(layout, connection.ends[1]);
        if (!a || !b || connection.ends[0].part == connection.ends[1].part || a->kind != b->kind)
            return false;
        used.insert(used.end(), connection.ends.begin(), connection.ends.end());
    }
    std::ranges::sort(used);
    return std::ranges::adjacent_find(used) == used.end();
}
auto structure_radius(const structure_layout& layout) -> float {
    float radius{};
    for (const auto& p : layout.parts)
        radius = std::max(radius, glm::length(p.position) + part_radius(p));
    for (const auto& connection : layout.connections) {
        const float thickness = connection_kind_definition_of(connection_kind_of(layout, connection)).radius;
        for (const auto point : connection_curve(layout, connection))
            radius = std::max(radius, glm::length(point) + thickness);
    }
    return radius;
}
auto structure_bounds(const structure_layout& layout) -> std::pair<glm::vec3, glm::vec3> {
    glm::vec3 lo{std::numeric_limits<float>::max()}, hi{std::numeric_limits<float>::lowest()};
    for (const auto& part : layout.parts)
        for (const auto& piece : part_geometry_of(part)->pieces)
            for (const auto& vertex : piece.vertices) {
                const auto point = part.position + part.rotation * vertex;
                lo               = glm::min(lo, point);
                hi               = glm::max(hi, point);
            }
    for (const auto& connection : layout.connections) {
        const glm::vec3 thickness{connection_kind_definition_of(connection_kind_of(layout, connection)).radius};
        for (const auto point : connection_curve(layout, connection)) {
            lo = glm::min(lo, point - thickness);
            hi = glm::max(hi, point + thickness);
        }
    }
    return {lo, hi};
}
auto overlaps_structure(const structure_part& part, glm::dvec3 origin, glm::quat rotation, const structure_layout& other, glm::dvec3 other_origin, glm::quat other_rotation) -> bool {
    const auto delta = (origin - other_origin) + glm::dvec3{rotation * part.position};
    if (glm::length(delta) > structure_radius(other) + part_radius(part))
        return false;
    const auto inverse = glm::conjugate(other_rotation);
    auto       local   = part;
    local.position     = inverse * glm::vec3{delta};
    local.rotation     = inverse * rotation * part.rotation;
    return std::ranges::any_of(other.parts, [&](const auto& p) { return part_gap(p, local) < -weld_tolerance; });
}
auto weld_contacts(const structure_layout& layout, const structure_part& candidate) -> std::vector<structure_weld> {
    if (!valid_part_pose(candidate))
        return {};
    const auto                  geometry = part_geometry_of(candidate);
    std::vector<structure_weld> welds;
    for (const auto& part : layout.parts)
        for (const auto [mine, theirs, gap] : segment_gaps(candidate, *geometry, part, *part_geometry_of(part))) {
            if (gap < -weld_tolerance)
                return {};
            if (gap <= weld_tolerance)
                welds.push_back({{{{candidate.id, mine}, {part.id, theirs}}}});
        }
    std::ranges::sort(welds);
    if (welds.empty() || layout.connections.empty())
        return welds;
    std::vector<world_piece> pieces;
    for (const auto& piece : geometry->pieces)
        pieces.push_back(transformed(piece, candidate));
    for (const auto& connection : layout.connections) {
        const auto  points = connection_curve(layout, connection);
        const float radius = connection_kind_definition_of(connection_kind_of(layout, connection)).radius + k_connection_margin;
        for (size_t i = 1; i < points.size(); ++i) {
            const float reach = glm::distance(points[i - 1], points[i]) * 0.5f + radius;
            if (glm::distance((points[i - 1] + points[i]) * 0.5f, candidate.position) > reach + geometry->radius)
                continue;
            const auto box = segment_box(points[i - 1], points[i], radius);
            if (std::ranges::any_of(pieces, [&](const auto& piece) { return separation(box, piece) < 0; }))
                return {};
        }
    }
    return welds;
}
auto can_remove(const structure_layout& layout, structure_part_id part) -> bool { return wz_connected(layout, part); }

auto structure_pieces_without(const structure_layout& layout, structure_part_id removed) -> std::vector<std::vector<structure_part_id>> {
    disjoint_sets sets(layout.parts.size());
    for (const auto& weld : layout.welds)
        if (weld.ends[0].part != removed && weld.ends[1].part != removed)
            sets.join(*part_index(layout, weld.ends[0].part), *part_index(layout, weld.ends[1].part));
    std::map<uint32_t, size_t>                  piece_of_root;
    std::vector<std::vector<structure_part_id>> pieces;
    for (uint32_t i = 0; i < layout.parts.size(); ++i) {
        if (layout.parts[i].id == removed)
            continue;
        const auto [found, wz_new] = piece_of_root.try_emplace(sets.find(i), pieces.size());
        if (wz_new)
            pieces.emplace_back();
        pieces[found->second].push_back(layout.parts[i].id);
    }
    return pieces;
}

auto structure_subset(const structure_layout& layout, std::span<const structure_part_id> parts) -> structure_layout {
    const auto       kept = [&](structure_part_id id) { return std::ranges::binary_search(parts, id); };
    structure_layout out{.revision = layout.revision};
    for (const auto& part : layout.parts)
        if (kept(part.id))
            out.parts.push_back(part);
    for (const auto& weld : layout.welds)
        if (kept(weld.ends[0].part) && kept(weld.ends[1].part))
            out.welds.push_back(weld);
    for (const auto& connection : layout.connections)
        if (kept(connection.ends[0].part) && kept(connection.ends[1].part))
            out.connections.push_back(connection);
    return out;
}

auto part_bounds_distance(const structure_part& part, glm::vec3 point) -> float {
    const auto geometry = part_geometry_of(part);
    const auto local    = glm::conjugate(part.rotation) * (point - part.position);
    return glm::distance(local, glm::clamp(local, geometry->bounds_minimum, geometry->bounds_maximum));
}

auto wz_choppable(const structure_layout& layout, const structure_part& part) -> bool {
    return find_module<choppable_module>(part_definition(part.kind)) && (layout.parts.size() == 1 || can_remove(layout, part.id));
}
auto recenter_structure(structure_layout& layout) -> glm::vec3 {
    const auto bodies = map_structure_bodies(layout);
    float      mass{};
    glm::vec3  moment{};
    for (size_t i = 0; i < bodies.v_segments.size(); ++i) {
        if (bodies.v_bodies[i])
            continue;
        const auto& part      = *std::ranges::lower_bound(layout.parts, bodies.v_segments[i].part, {}, &structure_part::id);
        const auto  geometry  = part_geometry_of(part);
        const auto  segment   = bodies.v_segments[i].segment;
        const float added     = geometry->segment_volumes[segment] * part_density(part);
        mass                 += added;
        moment               += added * (part.position + part.rotation * geometry->segment_centroids[segment]);
    }
    const auto center = mass > 0 ? moment / mass : glm::vec3{};
    for (auto& part : layout.parts)
        part.position -= center;
    return center;
}
auto valid_welds(const structure_layout& layout) -> bool {
    const auto bodies = map_structure_bodies(layout);
    size_t     touching{};
    for (size_t i = 0; i < layout.parts.size(); ++i)
        for (size_t j = 0; j < i; ++j) {
            const auto& a = layout.parts[i];
            const auto& b = layout.parts[j];
            for (const auto [first, second, gap] : segment_gaps(a, *part_geometry_of(a), b, *part_geometry_of(b))) {
                const structure_segment mine{a.id, first}, theirs{b.id, second};
                const bool              wz_welded = std::ranges::binary_search(layout.welds, structure_weld{
                                                                                                 {mine, theirs}
                });
                if ((wz_welded && (gap > weld_tolerance || gap < -weld_tolerance)) || (bodies.body_of(mine) == bodies.body_of(theirs) && gap < -weld_tolerance))
                    return false;
                touching += wz_welded;
            }
        }
    return touching == layout.welds.size();
}

auto structure_body_map::body_of(structure_segment segment) const -> uint32_t {
    const auto found = std::ranges::lower_bound(v_segments, segment);
    if (found == v_segments.end() || *found != segment)
        throw std::out_of_range("no such segment");
    return v_bodies[found - v_segments.begin()];
}
auto map_structure_bodies(const structure_layout& layout) -> structure_body_map {
    structure_body_map map;
    std::vector<bool>  v_joined; // Whether a segment is held to the one before it.
    for (const auto& part : layout.parts) {
        const auto geometry = part_geometry_of(part);
        for (uint8_t segment = 0; segment < geometry->segments(); ++segment) {
            map.v_segments.push_back({part.id, segment});
            v_joined.push_back(segment && part.wz_rigid);
        }
    }
    disjoint_sets sets(map.v_segments.size());
    for (uint32_t i = 1; i < map.v_segments.size(); ++i)
        if (v_joined[i])
            sets.join(i, i - 1);
    const auto index = [&](structure_segment segment) { return static_cast<uint32_t>(std::ranges::lower_bound(map.v_segments, segment) - map.v_segments.begin()); };
    for (const auto& weld : layout.welds)
        sets.join(index(weld.ends[0]), index(weld.ends[1]));
    std::map<uint32_t, uint32_t> v_numbers;
    for (uint32_t i = 0; i < map.v_segments.size(); ++i)
        map.v_bodies.push_back(v_numbers.try_emplace(sets.find(i), static_cast<uint32_t>(v_numbers.size())).first->second);
    map.count = static_cast<uint32_t>(v_numbers.size());
    std::vector<float> v_masses(map.count);
    for (uint32_t i = 0; i < map.v_segments.size(); ++i) {
        const auto& part           = *std::ranges::lower_bound(layout.parts, map.v_segments[i].part, {}, &structure_part::id);
        v_masses[map.v_bodies[i]] += part_geometry_of(part)->segment_volumes[map.v_segments[i].segment] * part_density(part);
    }
    const auto heaviest = static_cast<uint32_t>(std::ranges::max_element(v_masses, std::less{}) - v_masses.begin());
    map.v_fixed.resize(map.count);
    for (uint32_t i = 0; i < map.v_segments.size(); ++i) {
        auto& body = map.v_bodies[i];
        body       = body == heaviest ? 0 : body < heaviest ? body + 1
                                                            : body;
        if (find_module<foundation_module>(part_definition(std::ranges::lower_bound(layout.parts, map.v_segments[i].part, {}, &structure_part::id)->kind)))
            map.v_fixed[body] = true;
    }
    return map;
}
auto turning_hinges(const structure_layout& layout, const structure_body_map& bodies) -> std::vector<structure_part_id> {
    std::vector<structure_part_id> hinges;
    for (const auto& part : layout.parts)
        if (part_geometry_of(part)->hinge && bodies.body_of({part.id, 0}) != bodies.body_of({part.id, 1}))
            hinges.push_back(part.id);
    return hinges;
}
auto hinge_angle(const structure_part& part, const structure_body_pose& first, const structure_body_pose& second) -> float {
    const auto& hinge    = *part_geometry_of(part)->hinge;
    const auto  relative = glm::conjugate(first.rotation) * second.rotation;
    const float along    = glm::dot(glm::vec3{relative.x, relative.y, relative.z}, part.rotation * hinge.axis);
    float       turn     = glm::degrees(2 * deterministic_math::atan2(along, relative.w));
    if (turn > 180)
        turn -= 360;
    else if (turn < -180)
        turn += 360;
    return hinge.angle + turn;
}
auto posed_layout(const structure_layout& layout, const structure_body_map& bodies, std::span<const structure_body_pose> poses) -> structure_layout {
    auto posed = layout;
    if (bodies.count < 2)
        return posed;
    for (size_t i = 0; i < posed.parts.size(); ++i) {
        auto&       part     = posed.parts[i];
        const auto& original = layout.parts[i];
        const auto& pose     = poses[bodies.body_of(part.id)];
        part.position        = pose.position + pose.rotation * original.position;
        part.rotation        = glm::normalize(pose.rotation * original.rotation);
        const auto geometry  = part_geometry_of(original);
        if (!geometry->hinge)
            continue;
        const auto second = bodies.body_of({part.id, 1});
        if (second == bodies.body_of(part.id))
            continue;
        const float angle  = std::clamp(hinge_angle(original, pose, poses[second]), geometry->hinge->minimum, geometry->hinge->maximum);
        part.parameters[0] = angle == 0 ? 0.f : angle;
    }
    return posed;
}

auto pick_structure(const structure_layout& layout, glm::vec3 origin, glm::vec3 direction, float reach) -> std::optional<structure_hit> {
    std::optional<structure_hit> hit;
    for (const auto& part : layout.parts) {
        const auto inverse = glm::conjugate(part.rotation);
        const auto o = inverse * (origin - part.position), d = inverse * direction;
        for (const auto& piece : part_geometry_of(part)->pieces) {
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
auto place_on_surface(const structure_hit& hit, const structure_part& candidate, bool center) -> structure_part {
    float support = INFINITY;
    for (const auto& piece : part_geometry_of(candidate)->pieces)
        for (auto p : piece.vertices)
            support = std::min(support, glm::dot(candidate.rotation * p, hit.normal));
    auto placed     = candidate;
    placed.id       = 0;
    placed.position = (center ? hit.face_center : hit.point) - hit.normal * support;
    return placed;
}

auto flush_against(const structure_layout& layout, structure_part part, float reach) -> std::optional<structure_part> {
    const auto geometry = part_geometry_of(part);
    const auto extent   = [&](glm::vec3 direction) {
        float most = -INFINITY;
        for (const auto& piece : geometry->pieces)
            for (auto p : piece.vertices)
                most = std::max(most, glm::dot(part.rotation * p, direction));
        return most;
    };
    std::optional<structure_hit> touch;
    glm::vec3                    face{};
    float                        gap = INFINITY;
    for (int axis = 0; axis < 3; ++axis)
        for (const float sign : {-1.f, 1.f}) {
            glm::vec3 local{};
            local[axis]       = sign;
            const auto toward = part.rotation * local;
            const auto inside = extent(toward);
            if (const auto hit = pick_structure(layout, part.position, toward, inside + reach); hit && hit->distance - inside < gap) {
                touch = hit;
                face  = toward;
                gap   = hit->distance - inside;
            }
        }
    if (!touch)
        return std::nullopt;
    if (const auto d = glm::dot(face, -touch->normal); d > -0.999f) {
        const auto c  = glm::cross(face, -touch->normal);
        part.rotation = glm::normalize(glm::normalize(glm::quat{1 + d, c.x, c.y, c.z}) * part.rotation);
    }
    part.position += touch->normal * (glm::dot(touch->point - part.position, touch->normal) + extent(-touch->normal));
    return part;
}

auto part_definition(part_kind kind) -> const structure_part_definition& { return game_content().parts.at(kind.value); }

auto part_inventory_definitions(part_kind kind) -> std::span<const inventory_definition> {
    const auto* p_storage = find_module<gameplay_container_module>(part_definition(kind));
    return p_storage ? std::span{p_storage->inventories} : std::span<const inventory_definition>{};
}

auto wz_shared_storage(part_kind kind) -> bool { return !part_inventory_definitions(kind).empty() && !find_module<crafting_machine_module>(part_definition(kind)) && !find_module<excavator_module>(part_definition(kind)); }

auto propeller_head(const shaft_propeller_module& propeller, glm::vec3 airflow) -> glm::quat {
    const auto& axis   = propeller.head_axis;
    const auto  across = airflow - axis * glm::dot(airflow, axis);
    const auto  speed  = glm::length(across);
    if (axis == glm::vec3{} || !(speed > 1e-3f))
        return {1, 0, 0, 0};
    const auto  facing = across / -speed;
    const float along  = glm::dot(propeller.thrust_direction, facing);
    if (along < -0.99999f)
        return {0, axis.x, axis.y, axis.z};
    const auto side = axis * glm::dot(glm::cross(propeller.thrust_direction, facing), axis);
    return glm::normalize(glm::quat{1 + along, side.x, side.y, side.z});
}

auto propeller_load_of(const shaft_propeller_module& propeller, float speed, float advance, float density) -> propeller_load {
    // The blades push by how far they screw ahead of the air, at the airspeed their tips meet, and
    // the torque gives exactly the power that push takes; the rest of the torque is their friction.
    const auto tip      = std::sqrt(propeller.radius * speed * (propeller.radius * speed) + advance * advance);
    const auto grip     = propeller.thrust_coefficient / (propeller.radius * propeller.pitch) * tip * density;
    const auto friction = (propeller.torque_coefficient - propeller.thrust_coefficient * propeller.pitch) * std::abs(speed) * density;
    return {
        .drive   = grip * propeller.pitch * advance,
        .damping = grip * propeller.pitch * propeller.pitch + friction,
        .thrust  = grip * (propeller.pitch * speed - advance),
    };
}

auto wz_requires_mount(part_kind kind) -> bool {
    return std::ranges::any_of(part_definition(kind).mounts, [](const auto& mount) { return mount.kind == part_mount_kind::plug; });
}

namespace {
auto mount_basis(glm::vec3 normal, glm::vec3 up) -> glm::mat3 { return {glm::cross(up, normal), up, normal}; }
struct offered_mount {
    structure_mount      mount;
    structure_mount_pose pose;
    part_mount_kind      kind{};
    float                along{}, distance{};
};
// Free mounts near the view ray, up to just behind the first surface hit. An open end is only
// offered from outside; a port from either side.
auto offered_mounts(const structure_layout& layout, glm::vec3 origin, glm::vec3 direction, float reach) -> std::vector<offered_mount> {
    constexpr float                                   k_snap_distance = 1.2f;
    const auto                                        hit             = pick_structure(layout, origin, direction, reach);
    const float                                       limit           = hit ? hit->distance + 1.5f : reach;
    std::vector<glm::vec3>                            used;
    std::vector<std::shared_ptr<const part_geometry>> v_geometries;
    for (const auto& part : layout.parts) {
        v_geometries.push_back(part_geometry_of(part));
        for (const auto& mount : v_geometries.back()->mounts)
            used.push_back(part.position + part.rotation * mount.position);
    }
    // A mount another part already sits on is taken.
    const auto                 taken = [&](glm::vec3 position) { return std::ranges::count_if(used, [&](glm::vec3 other) { return glm::distance(other, position) < 0.01f; }) > 1; };
    std::vector<offered_mount> offered;
    for (size_t index = 0; index < layout.parts.size(); ++index) {
        const auto& part = layout.parts[index];
        for (uint16_t i = 0; i < v_geometries[index]->mounts.size(); ++i) {
            const auto&                mount = v_geometries[index]->mounts[i];
            const structure_mount_pose pose{.position = part.position + part.rotation * mount.position, .normal = part.rotation * mount.normal, .up = part.rotation * mount.up};
            const float                along    = glm::dot(pose.position - origin, direction);
            const float                distance = glm::length(origin + direction * along - pose.position);
            if (along < 0 || along > limit || distance >= k_snap_distance || (mount.kind == part_mount_kind::hull_end && glm::dot(pose.normal, direction) > -0.2f) || taken(pose.position))
                continue;
            offered.push_back({
                .mount    = {part.id, i},
                .pose     = pose,
                .kind     = mount.kind,
                .along    = along,
                .distance = distance
            });
        }
    }
    return offered;
}
}

auto snap_to_mount(const structure_layout& layout, glm::vec3 origin, glm::vec3 direction, float reach, const structure_part& candidate) -> std::optional<structure_part> {
    const auto                    offered = offered_mounts(layout, origin, direction, reach);
    std::optional<structure_part> best;
    float                         best_score = INFINITY;
    const auto                    rotation   = candidate.rotation;
    for (const auto& mine : part_geometry_of(candidate)->mounts) {
        const float along = glm::dot(glm::vec3{rotation.x, rotation.y, rotation.z}, mine.normal);
        const int   turns = static_cast<int>(std::lround(2 * deterministic_math::atan2(along, rotation.w) / glm::half_pi<float>())) & 3;
        for (const auto& theirs : offered) {
            const bool face = mine.kind == part_mount_kind::hull_end && theirs.kind == part_mount_kind::hull_end;
            const bool plug = mine.kind == part_mount_kind::plug && theirs.kind == part_mount_kind::port;
            if (!face && !plug)
                continue;
            // Nearer mounts win among those close to the ray, then the pose nearest the chosen rotation.
            const auto  n     = face ? -theirs.pose.normal : theirs.pose.normal;
            const auto  up    = deterministic_math::angle_axis(static_cast<float>(turns) * glm::half_pi<float>(), n) * theirs.pose.up;
            const auto  q     = glm::normalize(glm::quat_cast(mount_basis(n, up) * glm::transpose(mount_basis(mine.normal, mine.up))));
            const float score = theirs.distance + 0.1f * theirs.along + 0.01f * (1 - std::abs(glm::dot(q, rotation)));
            if (score >= best_score)
                continue;
            best           = candidate;
            best->id       = 0;
            best->position = theirs.pose.position - q * mine.position;
            best->rotation = q;
            best_score     = score;
        }
    }
    return best;
}

auto pick_free_end(const structure_layout& layout, glm::vec3 origin, glm::vec3 direction, float reach) -> std::optional<structure_mount> {
    std::optional<structure_mount> best;
    float                          best_score = INFINITY;
    for (const auto& offered : offered_mounts(layout, origin, direction, reach))
        if (const float score = offered.distance + 0.1f * offered.along; offered.kind == part_mount_kind::hull_end && score < best_score) {
            best       = offered.mount;
            best_score = score;
        }
    return best;
}

auto find_mount(const structure_layout& layout, structure_mount mount) -> std::optional<structure_mount_pose> {
    const auto index = part_index(layout, mount.part);
    if (!index)
        return std::nullopt;
    const auto& part     = layout.parts[*index];
    const auto  geometry = part_geometry_of(part);
    if (mount.mount >= geometry->mounts.size())
        return std::nullopt;
    const auto& found = geometry->mounts[mount.mount];
    return structure_mount_pose{.position = part.position + part.rotation * found.position, .normal = part.rotation * found.normal, .up = part.rotation * found.up};
}

auto wz_fits_between_mounts(part_kind kind) -> bool {
    const auto& shape = part_definition(kind).shape.kind;
    return shape && (std::holds_alternative<straight_corridor_shape>(*shape) || std::holds_alternative<bent_corridor_shape>(*shape));
}

auto fit_between_mounts(const structure_part& candidate, const structure_mount_pose& first, const structure_mount_pose& second) -> std::optional<structure_part> {
    const auto& shape = part_definition(candidate.kind).shape.kind;
    if (!shape)
        return std::nullopt;
    float                  value{};
    std::vector<glm::vec3> v_ups;
    if (std::holds_alternative<straight_corridor_shape>(*shape)) {
        value = glm::dot(second.position - first.position, first.normal);
        v_ups = {first.up};
    } else if (std::holds_alternative<bent_corridor_shape>(*shape)) {
        // The bend turns about the corridor's up, so its up is the axis from one end's direction to
        // the other's; with the ends in line any quarter turn of the first end's up will do.
        const auto toward = -second.normal;
        const auto axis   = glm::cross(first.normal, toward);
        value             = glm::degrees(deterministic_math::acos(std::clamp(glm::dot(first.normal, toward), -1.f, 1.f)));
        if (glm::length(axis) > 1e-4f)
            v_ups = {glm::normalize(axis), -glm::normalize(axis)};
        else {
            const auto side = glm::cross(first.up, first.normal);
            v_ups           = {first.up, -first.up, side, -side};
        }
    } else
        return std::nullopt;
    const auto bounds   = part_parameters(candidate.kind);
    auto       fitted   = candidate;
    fitted.id           = 0;
    fitted.parameters   = {std::clamp(value, bounds.front().minimum, bounds.front().maximum)};
    const auto geometry = part_geometry_of(fitted);
    if (geometry->mounts.size() != 2)
        return std::nullopt;
    std::optional<structure_part> best;
    float                         best_score = INFINITY;
    for (const auto up : v_ups)
        for (size_t i = 0; i < 2; ++i) {
            const auto& mine     = geometry->mounts[i];
            const auto& other    = geometry->mounts[1 - i];
            const auto  rotation = glm::normalize(glm::quat_cast(mount_basis(-first.normal, up) * glm::transpose(mount_basis(mine.normal, mine.up))));
            const auto  position = first.position - rotation * mine.position;
            // A bend fits upright or upside down from its other end; the floor level with the first
            // end's breaks the tie.
            const float score    = glm::distance(position + rotation * other.position, second.position) + 1 + glm::dot(rotation * other.normal, second.normal) + 0.001f * (1 - glm::dot(up, first.up));
            if (score >= best_score)
                continue;
            best           = fitted;
            best->position = position;
            best->rotation = rotation;
            best_score     = score;
        }
    return best;
}

auto seat_kind_of(const structure_part& part, uint16_t seat) -> const seat_kind_definition* {
    if (!serial_valid(part.kind))
        return nullptr;
    const auto* p_seats = find_module<seat_module>(part_definition(part.kind));
    if (!p_seats || seat >= p_seats->seats.size())
        return nullptr;
    return &game_content().seat_kinds[p_seats->seats[seat].kind.index.value];
}

auto seat_position(const structure_part& part, uint16_t seat) -> std::optional<glm::vec3> {
    if (!serial_valid(part.kind))
        return std::nullopt;
    const auto* p_seats = find_module<seat_module>(part_definition(part.kind));
    if (!p_seats || seat >= p_seats->seats.size())
        return std::nullopt;
    return part.position + part.rotation * p_seats->seats[seat].handle;
}

auto connection_kind_definition_of(connection_kind kind) -> const connection_kind_definition& { return game_content().connection_kinds.at(kind.value); }

auto find_socket(const structure_layout& layout, structure_socket socket) -> std::optional<structure_socket_pose> {
    const auto part = std::ranges::find(layout.parts, socket.part, &structure_part::id);
    if (part == layout.parts.end() || !serial_valid(part->kind))
        return std::nullopt;
    const auto& sockets = part_definition(part->kind).sockets;
    if (socket.socket >= sockets.size())
        return std::nullopt;
    const auto& found = sockets[socket.socket];
    return structure_socket_pose{part->position + part->rotation * found.position, part->rotation * found.direction, found.kind.index, !found.port.empty()};
}

auto socket_taken(const structure_layout& layout, structure_socket socket) -> bool {
    return std::ranges::any_of(layout.connections, [&](const auto& connection) { return std::ranges::contains(connection.ends, socket); });
}

namespace {
constexpr int k_connection_segments = 16;

// A cubic Bézier whose handles run along both socket directions, each half the distance apart.
struct connection_bezier {
    std::array<glm::vec3, 4> p;
    auto                     at(float t) const -> glm::vec3 {
        const float s = 1 - t;
        return s * s * s * p[0] + 3 * s * s * t * p[1] + 3 * s * t * t * p[2] + t * t * t * p[3];
    }
    auto bend_radius(float t) const -> float {
        const float s      = 1 - t;
        const auto  first  = 3 * s * s * (p[1] - p[0]) + 6 * s * t * (p[2] - p[1]) + 3 * t * t * (p[3] - p[2]);
        const auto  second = 6 * s * (p[2] - 2.f * p[1] + p[0]) + 6 * t * (p[3] - 2.f * p[2] + p[1]);
        const float speed  = glm::length(first);
        const float turn   = glm::length(glm::cross(first, second));
        return speed < 1e-6f ? 0 : turn < 1e-9f ? INFINITY
                                                : speed * speed * speed / turn;
    }
};
auto bezier_between(const structure_socket_pose& a, const structure_socket_pose& b) -> connection_bezier {
    const float handle = 0.5f * glm::distance(a.position, b.position);
    return {
        {a.position, a.position + a.direction * handle, b.position + b.direction * handle, b.position}
    };
}
auto sample(const connection_bezier& curve) -> std::vector<glm::vec3> {
    std::vector<glm::vec3> points;
    for (int i = 0; i <= k_connection_segments; ++i)
        points.push_back(curve.at(static_cast<float>(i) / k_connection_segments));
    return points;
}

// A shaft between sockets facing each other on one line, within about half a degree, runs straight. Otherwise a universal
// joint sits out from each socket along its direction, and the shaft runs straight between the joints.
constexpr float k_shaft_aligned_cosine     = 0.99996f;
constexpr float k_shaft_joint_offset_radii = 4;

auto shaft_joints(const structure_socket_pose& a, const structure_socket_pose& b, float radius) -> std::optional<std::array<glm::vec3, 2>> {
    const auto  across   = b.position - a.position;
    const float distance = glm::length(across);
    if (distance > 1e-6f && glm::dot(a.direction, across) > k_shaft_aligned_cosine * distance && glm::dot(-b.direction, across) > k_shaft_aligned_cosine * distance)
        return std::nullopt;
    const float offset = k_shaft_joint_offset_radii * radius;
    return std::array{a.position + a.direction * offset, b.position + b.direction * offset};
}
auto degrees_between(glm::vec3 u, glm::vec3 v) -> float {
    return glm::degrees(deterministic_math::atan2(glm::length(glm::cross(u, v)), glm::dot(u, v)));
}
// The steeper of the two joints' angles; zero for a straight shaft.
auto shaft_joint_angle(const structure_socket_pose& a, const structure_socket_pose& b, float radius) -> float {
    const auto joints = shaft_joints(a, b, radius);
    if (!joints)
        return 0;
    const auto middle = (*joints)[1] - (*joints)[0];
    if (glm::length(middle) < 1e-6f)
        return degrees_between(a.direction, -b.direction);
    return std::max(degrees_between(a.direction, middle), degrees_between(middle, -b.direction));
}
// Straight runs are split so that clearance exemptions near the ends stay short.
auto shaft_points(const structure_socket_pose& a, const structure_socket_pose& b, float radius) -> std::vector<glm::vec3> {
    std::vector<glm::vec3> points;
    const auto             run = [&](glm::vec3 from, glm::vec3 to) {
        for (int i = 0; i <= k_connection_segments; ++i)
            points.push_back(glm::mix(from, to, static_cast<float>(i) / k_connection_segments));
    };
    if (const auto joints = shaft_joints(a, b, radius)) {
        points.push_back(a.position);
        if (glm::distance((*joints)[0], (*joints)[1]) < 1e-4f)
            points.push_back((*joints)[0]);
        else
            run((*joints)[0], (*joints)[1]);
        points.push_back(b.position);
    } else
        run(a.position, b.position);
    return points;
}
auto path_between(const structure_socket_pose& a, const structure_socket_pose& b) -> std::vector<glm::vec3> {
    const auto& kind = connection_kind_definition_of(a.kind);
    return kind.form == connection_form::shaft ? shaft_points(a, b, kind.radius) : sample(bezier_between(a, b));
}

struct connection_tube {
    std::vector<glm::vec3>           points;
    std::vector<float>               arc; // Length along the tube at each point.
    float                            radius{};
    std::array<structure_part_id, 2> parts{};
    auto                             length() const -> float { return arc.back(); }
    // Near its ends a tube sits in its own sockets' parts and beside other tubes at those parts.
    auto                             exempt(size_t segment, size_t end) const -> bool {
        const float stretch = 2 * (radius + k_connection_margin) + 0.05f;
        return end == 0 ? arc[segment] < stretch : length() - arc[segment + 1] < stretch;
    }
};
auto make_tube(std::vector<glm::vec3> points, float radius, std::array<structure_part_id, 2> parts) -> connection_tube {
    connection_tube tube{.points = std::move(points), .radius = radius, .parts = parts};
    tube.arc.push_back(0);
    for (size_t i = 1; i < tube.points.size(); ++i)
        tube.arc.push_back(tube.arc.back() + glm::distance(tube.points[i - 1], tube.points[i]));
    return tube;
}
auto tube_of(const structure_layout& layout, const structure_connection& connection) -> connection_tube {
    return make_tube(connection_curve(layout, connection), connection_kind_definition_of(connection_kind_of(layout, connection)).radius, {connection.ends[0].part, connection.ends[1].part});
}

// Parameters along both segments of their closest points.
auto closest_parameters(glm::vec3 p1, glm::vec3 q1, glm::vec3 p2, glm::vec3 q2) -> std::pair<float, float> {
    const auto  d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
    const float a = glm::dot(d1, d1), e = glm::dot(d2, d2), f = glm::dot(d2, r);
    if (a < 1e-12f && e < 1e-12f)
        return {0, 0};
    if (a < 1e-12f)
        return {0, std::clamp(f / e, 0.f, 1.f)};
    const float c = glm::dot(d1, r);
    if (e < 1e-12f)
        return {std::clamp(-c / a, 0.f, 1.f), 0};
    const float b     = glm::dot(d1, d2);
    const float denom = a * e - b * b;
    float       s     = denom > 1e-12f ? std::clamp((b * f - c * e) / denom, 0.f, 1.f) : 0;
    float       t     = (b * s + f) / e;
    if (t < 0) {
        t = 0;
        s = std::clamp(-c / a, 0.f, 1.f);
    } else if (t > 1) {
        t = 1;
        s = std::clamp((b - c) / a, 0.f, 1.f);
    }
    return {s, t};
}
auto segment_distance(glm::vec3 p1, glm::vec3 q1, glm::vec3 p2, glm::vec3 q2) -> float {
    const auto [s, t] = closest_parameters(p1, q1, p2, q2);
    return glm::distance(p1 + (q1 - p1) * s, p2 + (q2 - p2) * t);
}

auto tube_hits_parts(const structure_layout& layout, const connection_tube& tube) -> bool {
    const float grown = tube.radius + k_connection_margin;
    for (size_t i = 0; i + 1 < tube.points.size(); ++i) {
        const auto                 center = (tube.points[i] + tube.points[i + 1]) * 0.5f;
        const float                reach  = glm::distance(tube.points[i], tube.points[i + 1]) * 0.5f + grown;
        std::optional<world_piece> box;
        for (const auto& part : layout.parts) {
            if ((part.id == tube.parts[0] && tube.exempt(i, 0)) || (part.id == tube.parts[1] && tube.exempt(i, 1)))
                continue;
            const auto geometry = part_geometry_of(part);
            if (glm::distance(center, part.position) > reach + geometry->radius)
                continue;
            if (!box)
                box = segment_box(tube.points[i], tube.points[i + 1], grown);
            for (const auto& piece : geometry->pieces)
                if (separation(*box, transformed(piece, part)) < 0)
                    return true;
        }
    }
    return false;
}
auto tubes_clash(const connection_tube& a, const connection_tube& b) -> bool {
    const float limit = a.radius + b.radius + k_connection_margin;
    for (size_t i = 0; i + 1 < a.points.size(); ++i)
        for (size_t j = 0; j + 1 < b.points.size(); ++j) {
            const float reach = (a.arc[i + 1] - a.arc[i] + b.arc[j + 1] - b.arc[j]) * 0.5f + limit;
            if (glm::distance(a.points[i] + a.points[i + 1], b.points[j] + b.points[j + 1]) * 0.5f > reach ||
                segment_distance(a.points[i], a.points[i + 1], b.points[j], b.points[j + 1]) >= limit)
                continue;
            bool wz_shared = false;
            for (size_t ea = 0; ea < 2; ++ea)
                for (size_t eb = 0; eb < 2; ++eb)
                    wz_shared = wz_shared || (a.parts[ea] == b.parts[eb] && a.exempt(i, ea) && b.exempt(j, eb));
            if (!wz_shared)
                return true;
        }
    return false;
}

// How far apart the farthest two sockets of the candidate's grid are along cables. Sockets of one
// kind without a port are joined inside their part.
auto grid_extent(const structure_layout& layout, const structure_connection& candidate, connection_kind kind) -> float {
    std::vector<structure_socket>                      nodes;
    std::vector<glm::vec3>                             positions;
    std::vector<std::vector<std::pair<size_t, float>>> edges;
    for (const auto& part : layout.parts) {
        const auto& sockets = part_definition(part.kind).sockets;
        const auto  first   = nodes.size();
        for (uint16_t i = 0; i < sockets.size(); ++i)
            if (sockets[i].kind.index == kind) {
                nodes.push_back({part.id, i});
                positions.push_back(part.position + part.rotation * sockets[i].position);
                edges.emplace_back();
            }
        for (size_t a = first; a < nodes.size(); ++a)
            for (size_t b = a + 1; b < nodes.size(); ++b)
                if (sockets[nodes[a].socket].port.empty() && sockets[nodes[b].socket].port.empty()) {
                    const float distance = glm::distance(positions[a], positions[b]);
                    edges[a].emplace_back(b, distance);
                    edges[b].emplace_back(a, distance);
                }
    }
    const auto index = [&](structure_socket socket) { return static_cast<size_t>(std::ranges::find(nodes, socket) - nodes.begin()); };
    const auto link  = [&](const structure_connection& connection, float length) {
        const auto a = index(connection.ends[0]), b = index(connection.ends[1]);
        edges[a].emplace_back(b, length);
        edges[b].emplace_back(a, length);
    };
    for (const auto& connection : layout.connections)
        if (connection_kind_of(layout, connection) == kind)
            link(connection, tube_of(layout, connection).length());
    link(candidate, make_tube(connection_curve(layout, candidate), 0, {}).length());
    const auto distances_from = [&](size_t source) {
        std::vector<float>                 distance(nodes.size(), INFINITY);
        std::set<std::pair<float, size_t>> queue{
            {0.f, source}
        };
        distance[source] = 0;
        while (!queue.empty()) {
            const auto [d, node] = *queue.begin();
            queue.erase(queue.begin());
            for (const auto [next, length] : edges[node])
                if (d + length < distance[next]) {
                    queue.erase({distance[next], next});
                    distance[next] = d + length;
                    queue.insert({distance[next], next});
                }
        }
        return distance;
    };
    const auto reached = distances_from(index(candidate.ends[0]));
    float      extent{};
    for (size_t source = 0; source < nodes.size(); ++source)
        if (std::isfinite(reached[source]))
            for (const float d : distances_from(source))
                if (std::isfinite(d))
                    extent = std::max(extent, d);
    return extent;
}
}

auto connection_curve(const structure_layout& layout, const structure_connection& connection) -> std::vector<glm::vec3> {
    const auto a = find_socket(layout, connection.ends[0]), b = find_socket(layout, connection.ends[1]);
    if (!a || !b)
        return {};
    return path_between(*a, *b);
}

auto connection_kind_of(const structure_layout& layout, const structure_connection& connection) -> connection_kind {
    const auto socket = find_socket(layout, connection.ends[0]);
    return socket ? socket->kind : connection_kind{};
}

auto cable_mass(const structure_layout& layout) -> float {
    float mass{};
    for (const auto& connection : layout.connections) {
        const auto& kind = connection_kind_definition_of(connection_kind_of(layout, connection));
        if (kind.form == connection_form::cable)
            mass += tube_of(layout, connection).length() * kind.linear_density;
    }
    return mass;
}

auto check_connection(const structure_layout& layout, const structure_connection& candidate, size_t connection_limit) -> connection_problem {
    const auto a = find_socket(layout, candidate.ends[0]), b = find_socket(layout, candidate.ends[1]);
    if (!a || !b)
        return connection_problem::unknown_socket;
    if (candidate.ends[0].part == candidate.ends[1].part)
        return connection_problem::same_part;
    if (socket_taken(layout, candidate.ends[0]) || socket_taken(layout, candidate.ends[1]))
        return connection_problem::socket_taken;
    if (a->kind != b->kind)
        return connection_problem::different_kinds;
    if (const auto bodies = map_structure_bodies(layout); bodies.body_of(candidate.ends[0].part) != bodies.body_of(candidate.ends[1].part))
        return connection_problem::across_hinge;
    if (layout.connections.size() >= connection_limit)
        return connection_problem::too_many;
    const auto& kind = connection_kind_definition_of(a->kind);
    const auto  tube = make_tube(path_between(*a, *b), kind.radius, {candidate.ends[0].part, candidate.ends[1].part});
    if (tube.length() > kind.length_maximum)
        return connection_problem::too_long;
    if (kind.joint_angle_maximum) {
        if (shaft_joint_angle(*a, *b, kind.radius) > *kind.joint_angle_maximum)
            return connection_problem::too_steep;
    } else {
        const auto curve = bezier_between(*a, *b);
        for (int i = 0; i <= k_connection_segments; ++i)
            if (curve.bend_radius(static_cast<float>(i) / k_connection_segments) < kind.bend_radius_minimum)
                return connection_problem::too_tight;
    }
    if (tube_hits_parts(layout, tube) || std::ranges::any_of(layout.connections, [&](const auto& other) { return tubes_clash(tube, tube_of(layout, other)); }))
        return connection_problem::blocked;
    if (kind.power && grid_extent(layout, candidate, a->kind) > kind.power->reach)
        return connection_problem::beyond_reach;
    return connection_problem::none;
}

auto connection_problem_text(connection_problem problem) -> std::string_view {
    switch (problem) {
    case connection_problem::unknown_socket:
        return "That socket is gone.";
    case connection_problem::socket_taken:
        return "That socket already has a connection.";
    case connection_problem::same_part:
        return "Connect two different parts.";
    case connection_problem::different_kinds:
        return "Those sockets take different pipes, cables or shafts.";
    case connection_problem::too_many:
        return "The vessel has too many connections.";
    case connection_problem::too_long:
        return "Too long for this connection.";
    case connection_problem::too_tight:
        return "Bends too tightly. Add a junction.";
    case connection_problem::too_steep:
        return "A joint bends too steeply. Add a gearbox.";
    case connection_problem::blocked:
        return "Something is in the way.";
    case connection_problem::beyond_reach:
        return "The power grid would reach farther than its standard allows.";
    case connection_problem::across_hinge:
        return "Pipes, cables and shafts can't cross a hinge yet.";
    default:
        return {};
    }
}

auto pick_socket(const structure_layout& layout, connection_kind kind, glm::vec3 origin, glm::vec3 direction, float reach) -> std::optional<structure_socket> {
    const auto                      hit   = pick_structure(layout, origin, direction, reach);
    const float                     limit = hit ? hit->distance + 0.3f : reach;
    std::optional<structure_socket> best;
    float                           best_score = INFINITY;
    for (const auto& part : layout.parts) {
        const auto& sockets = part_definition(part.kind).sockets;
        for (uint16_t i = 0; i < sockets.size(); ++i) {
            if (sockets[i].kind.index != kind)
                continue;
            const structure_socket socket{part.id, i};
            const auto             position = part.position + part.rotation * sockets[i].position;
            const float            t        = glm::dot(position - origin, direction);
            const float            distance = glm::length(origin + direction * t - position);
            const float            snap     = std::max(0.12f, 2 * connection_kind_definition_of(kind).radius);
            if (t < 0 || t > limit || distance >= snap || socket_taken(layout, socket))
                continue;
            if (const float score = distance + 0.01f * t; score < best_score) {
                best       = socket;
                best_score = score;
            }
        }
    }
    return best;
}

auto pick_connection(const structure_layout& layout, connection_kind kind, glm::vec3 origin, glm::vec3 direction, float reach) -> std::optional<std::pair<size_t, float>> {
    std::optional<std::pair<size_t, float>> best;
    const auto                              end = origin + direction * reach;
    for (size_t index = 0; index < layout.connections.size(); ++index) {
        if (connection_kind_of(layout, layout.connections[index]) != kind)
            continue;
        const auto tube = tube_of(layout, layout.connections[index]);
        for (size_t i = 0; i + 1 < tube.points.size(); ++i) {
            const auto [s, t] = closest_parameters(origin, end, tube.points[i], tube.points[i + 1]);
            const float along = s * reach;
            if (glm::distance(origin + direction * along, tube.points[i] + (tube.points[i + 1] - tube.points[i]) * t) < tube.radius + 0.05f && (!best || along < best->second))
                best = std::pair{index, along};
        }
    }
    return best;
}
