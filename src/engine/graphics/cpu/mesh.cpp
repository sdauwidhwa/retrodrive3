#include "engine/graphics/cpu/mesh.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/geometric.hpp>

namespace {

constexpr float k_pi = std::numbers::pi_v<float>;

// Shared by make_sphere_octa only: after barycentric-subdividing an octahedron face and pushing
// the result out to the sphere surface there's no pre-existing (row, column) grid index left to
// derive UV/tangent from directly, so both are reconstructed from the final normalized position
// instead (phi = azimuth around +Y, theta = polar angle from +Y — same convention
// make_sphere_latlong uses, just computed the other direction). make_sphere_latlong builds its
// grid from a known phi/theta already, so it fills UV/tangent directly instead of using these.
auto spherical_uv(const glm::vec3& normalized_position) -> glm::vec2 {
    const float phi   = std::atan2(normalized_position.z, normalized_position.x);
    const float theta = std::acos(std::clamp(normalized_position.y, -1.0f, 1.0f));
    return {phi / (2.0f * k_pi) + 0.5f, theta / k_pi};
}

auto spherical_tangent(const glm::vec3& normalized_position) -> glm::vec3 {
    const float phi = std::atan2(normalized_position.z, normalized_position.x);
    return {-std::sin(phi), 0.0f, std::cos(phi)};
}

} // namespace

auto cpu_mesh::make_cube(float size_x, float size_y, float size_z, std::uint32_t face_subdivision) -> cpu_mesh {
    const std::uint32_t n = std::max<std::uint32_t>(1, face_subdivision);
    const glm::vec3     half{size_x * 0.5f, size_y * 0.5f, size_z * 0.5f};

    // Each face's own basis: (u=0,v=0) corner, full-extent u/v edge vectors, outward normal.
    // u_axis/v_axis are chosen per face so cross(u_axis, v_axis) always points along +normal —
    // that's what makes the single shared triangulation loop below come out CCW-from-outside
    // for every face (verified by hand against this engine's VK_FRONT_FACE_COUNTER_CLOCKWISE +
    // back-face-cull rasterization state).
    struct face_desc {
        glm::vec3 origin;
        glm::vec3 u_axis;
        glm::vec3 v_axis;
        glm::vec3 normal;
    };
    const std::array<face_desc, 6> faces{
        face_desc{{half.x, -half.y, -half.z},  {0.0f, 2.0f * half.y, 0.0f}, {0.0f, 0.0f, 2.0f * half.z}, {1.0f, 0.0f, 0.0f} }, // +X
        face_desc{{-half.x, -half.y, -half.z}, {0.0f, 0.0f, 2.0f * half.z}, {0.0f, 2.0f * half.y, 0.0f}, {-1.0f, 0.0f, 0.0f}}, // -X
        face_desc{{-half.x, half.y, -half.z},  {0.0f, 0.0f, 2.0f * half.z}, {2.0f * half.x, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f} }, // +Y
        face_desc{{-half.x, -half.y, -half.z}, {2.0f * half.x, 0.0f, 0.0f}, {0.0f, 0.0f, 2.0f * half.z}, {0.0f, -1.0f, 0.0f}}, // -Y
        face_desc{{-half.x, -half.y, half.z},  {2.0f * half.x, 0.0f, 0.0f}, {0.0f, 2.0f * half.y, 0.0f}, {0.0f, 0.0f, 1.0f} }, // +Z
        face_desc{{-half.x, -half.y, -half.z}, {0.0f, 2.0f * half.y, 0.0f}, {2.0f * half.x, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}}, // -Z
    };

    const std::uint32_t verts_per_face = (n + 1) * (n + 1);

    cpu_mesh mesh;
    mesh.vertices().resize(static_cast<std::size_t>(verts_per_face) * faces.size());
    const auto positions = mesh.vertices().enable_positions();
    const auto normals   = mesh.vertices().enable_normals();
    const auto texcoords = mesh.vertices().enable_texcoords0();
    const auto tangents  = mesh.vertices().enable_tangents();
    mesh.indices().reserve(static_cast<std::size_t>(n) * n * 2 * 3 * faces.size());

    for (std::size_t face_index = 0; face_index < faces.size(); ++face_index) {
        const face_desc&    face    = faces[face_index];
        const glm::vec3     tangent = glm::normalize(face.u_axis);
        const std::uint32_t base    = static_cast<std::uint32_t>(face_index) * verts_per_face;

        for (std::uint32_t j = 0; j <= n; ++j) {
            for (std::uint32_t i = 0; i <= n; ++i) {
                const float         u     = static_cast<float>(i) / static_cast<float>(n);
                const float         v     = static_cast<float>(j) / static_cast<float>(n);
                const std::uint32_t index = base + j * (n + 1) + i;
                positions[index]          = face.origin + face.u_axis * u + face.v_axis * v;
                normals[index]            = face.normal;
                texcoords[index]          = glm::vec2{u, v};
                tangents[index]           = glm::vec4{tangent, 1.0f};
            }
        }

        for (std::uint32_t j = 0; j < n; ++j) {
            for (std::uint32_t i = 0; i < n; ++i) {
                const std::uint32_t v00 = base + j * (n + 1) + i;
                const std::uint32_t v10 = base + j * (n + 1) + (i + 1);
                const std::uint32_t v11 = base + (j + 1) * (n + 1) + (i + 1);
                const std::uint32_t v01 = base + (j + 1) * (n + 1) + i;
                mesh.indices().push_triangle(v00, v10, v11);
                mesh.indices().push_triangle(v00, v11, v01);
            }
        }
    }

    return mesh;
}

auto cpu_mesh::make_box_frame(float size, float bar_thickness) -> cpu_mesh {
    const float half = size * 0.5f;
    const float bar  = bar_thickness * 0.5f;

    // One box per cube edge, centered on that edge, thin (2*bar) in the two axes perpendicular to
    // it and full-length (2*half) along it — e.g. the four edges running along X sit at every
    // (y, z) corner combination, spanning the full X extent. Leaving gaps at the corners (where
    // two bars would otherwise need mitering) isn't worth the complexity for a debug visualization
    // — the bars already overlap there since each runs the cube's full edge length.
    struct edge_box {
        glm::vec3 center;
        glm::vec3 half_extent;
    };
    std::array<edge_box, 12> edges{};
    std::size_t              edge_index = 0;
    for (const float y : {-half, half}) {
        for (const float z : {-half, half})
            edges[edge_index++] = {{0.0f, y, z}, {half, bar, bar}};
    }
    for (const float x : {-half, half}) {
        for (const float z : {-half, half})
            edges[edge_index++] = {{x, 0.0f, z}, {bar, half, bar}};
    }
    for (const float x : {-half, half}) {
        for (const float y : {-half, half})
            edges[edge_index++] = {{x, y, 0.0f}, {bar, bar, half}};
    }

    // Same per-face (origin, u_axis, v_axis, normal) scheme as make_cube, just re-derived per edge
    // box below rather than shared — see make_cube's own comment for why this ordering is CCW-
    // from-outside.
    struct face_desc {
        glm::vec3 origin;
        glm::vec3 u_axis;
        glm::vec3 v_axis;
        glm::vec3 normal;
    };

    constexpr std::uint32_t verts_per_face  = 4;
    constexpr std::uint32_t faces_per_edge  = 6;
    const std::uint32_t     total_verts     = static_cast<std::uint32_t>(edges.size()) * faces_per_edge * verts_per_face;

    cpu_mesh mesh;
    mesh.vertices().resize(total_verts);
    const auto positions = mesh.vertices().enable_positions();
    const auto normals    = mesh.vertices().enable_normals();
    const auto texcoords  = mesh.vertices().enable_texcoords0();
    const auto tangents   = mesh.vertices().enable_tangents();
    mesh.indices().reserve(static_cast<std::size_t>(edges.size()) * faces_per_edge * 2 * 3);

    std::uint32_t base = 0;
    for (const edge_box& edge : edges) {
        const glm::vec3& c = edge.center;
        const glm::vec3& h = edge.half_extent;

        const std::array<face_desc, 6> faces{
            face_desc{c + glm::vec3{h.x, -h.y, -h.z},  {0.0f, 2.0f * h.y, 0.0f}, {0.0f, 0.0f, 2.0f * h.z}, {1.0f, 0.0f, 0.0f} }, // +X
            face_desc{c + glm::vec3{-h.x, -h.y, -h.z}, {0.0f, 0.0f, 2.0f * h.z}, {0.0f, 2.0f * h.y, 0.0f}, {-1.0f, 0.0f, 0.0f}}, // -X
            face_desc{c + glm::vec3{-h.x, h.y, -h.z},  {0.0f, 0.0f, 2.0f * h.z}, {2.0f * h.x, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f} }, // +Y
            face_desc{c + glm::vec3{-h.x, -h.y, -h.z}, {2.0f * h.x, 0.0f, 0.0f}, {0.0f, 0.0f, 2.0f * h.z}, {0.0f, -1.0f, 0.0f}}, // -Y
            face_desc{c + glm::vec3{-h.x, -h.y, h.z},  {2.0f * h.x, 0.0f, 0.0f}, {0.0f, 2.0f * h.y, 0.0f}, {0.0f, 0.0f, 1.0f} }, // +Z
            face_desc{c + glm::vec3{-h.x, -h.y, -h.z}, {0.0f, 2.0f * h.y, 0.0f}, {2.0f * h.x, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}}, // -Z
        };

        for (const face_desc& face : faces) {
            const glm::vec3 tangent = glm::normalize(face.u_axis);
            for (std::uint32_t j = 0; j <= 1; ++j) {
                for (std::uint32_t i = 0; i <= 1; ++i) {
                    const std::uint32_t index = base + j * 2 + i;
                    positions[index]          = face.origin + face.u_axis * static_cast<float>(i) + face.v_axis * static_cast<float>(j);
                    normals[index]            = face.normal;
                    texcoords[index]          = glm::vec2{static_cast<float>(i), static_cast<float>(j)};
                    tangents[index]           = glm::vec4{tangent, 1.0f};
                }
            }
            mesh.indices().push_triangle(base + 0, base + 1, base + 3);
            mesh.indices().push_triangle(base + 0, base + 3, base + 2);
            base += verts_per_face;
        }
    }

    return mesh;
}

auto cpu_mesh::make_cylinder(float radius, float length, std::uint32_t circular_subdivision, std::uint32_t radial_subdivision)
    -> cpu_mesh {
    const std::uint32_t s           = std::max<std::uint32_t>(3, circular_subdivision); // segments around
    const std::uint32_t l           = std::max<std::uint32_t>(1, radial_subdivision);   // segments along length
    const float         half_length = length * 0.5f;

    const std::uint32_t side_verts  = (l + 1) * (s + 1);
    const std::uint32_t cap_verts   = 1 + s; // 1 center + s rim, per cap
    const std::uint32_t total_verts = side_verts + 2 * cap_verts;

    cpu_mesh mesh;
    mesh.vertices().resize(total_verts);
    const auto positions = mesh.vertices().enable_positions();
    const auto normals   = mesh.vertices().enable_normals();
    const auto texcoords = mesh.vertices().enable_texcoords0();
    const auto tangents  = mesh.vertices().enable_tangents();
    mesh.indices().reserve((static_cast<std::size_t>(l) * s * 2 + static_cast<std::size_t>(s) * 2) * 3);

    // Side wall: (l+1) rings x (s+1) columns, seam column duplicated for a clean UV wrap.
    for (std::uint32_t k = 0; k <= l; ++k) {
        const float y = -half_length + length * (static_cast<float>(k) / static_cast<float>(l));
        for (std::uint32_t i = 0; i <= s; ++i) {
            const float         theta = static_cast<float>(i) / static_cast<float>(s) * 2.0f * k_pi;
            const float         c     = std::cos(theta);
            const float         sn    = std::sin(theta);
            const std::uint32_t index = k * (s + 1) + i;
            positions[index]          = glm::vec3{radius * c, y, radius * sn};
            normals[index]            = glm::vec3{c, 0.0f, sn};
            texcoords[index]          = glm::vec2{static_cast<float>(i) / static_cast<float>(s), static_cast<float>(k) / static_cast<float>(l)};
            tangents[index]           = glm::vec4{-sn, 0.0f, c, 1.0f};
        }
    }
    // cross(tangent, +Y) = -normal here (unlike the cube's per-face basis), so the winding is the
    // mirror of make_cube's — verified by hand against the same CCW-from-outside target.
    for (std::uint32_t k = 0; k < l; ++k) {
        for (std::uint32_t i = 0; i < s; ++i) {
            const std::uint32_t a = k * (s + 1) + i;
            const std::uint32_t b = k * (s + 1) + i + 1;
            const std::uint32_t c = (k + 1) * (s + 1) + i + 1;
            const std::uint32_t d = (k + 1) * (s + 1) + i;
            mesh.indices().push_triangle(a, d, c);
            mesh.indices().push_triangle(a, c, b);
        }
    }

    // Caps: a center vertex + its own rim (own normal, so not shared with the side wall),
    // fan-triangulated. Top/bottom use opposite fan winding — the correct, well-known result for
    // a pair of opposing disks.
    const std::uint32_t top_base    = side_verts;
    const std::uint32_t bottom_base = side_verts + cap_verts;

    const auto build_cap = [&](std::uint32_t base, float y, float normal_y) {
        positions[base] = glm::vec3{0.0f, y, 0.0f};
        normals[base]   = glm::vec3{0.0f, normal_y, 0.0f};
        texcoords[base] = glm::vec2{0.5f, 0.5f};
        tangents[base]  = glm::vec4{1.0f, 0.0f, 0.0f, 1.0f};

        for (std::uint32_t i = 0; i < s; ++i) {
            const float         theta = static_cast<float>(i) / static_cast<float>(s) * 2.0f * k_pi;
            const float         c     = std::cos(theta);
            const float         sn    = std::sin(theta);
            const std::uint32_t index = base + 1 + i;
            positions[index]          = glm::vec3{radius * c, y, radius * sn};
            normals[index]            = glm::vec3{0.0f, normal_y, 0.0f};
            texcoords[index]          = glm::vec2{0.5f + 0.5f * c, 0.5f + 0.5f * sn};
            tangents[index]           = glm::vec4{1.0f, 0.0f, 0.0f, 1.0f};
        }
    };
    build_cap(top_base, half_length, 1.0f);
    build_cap(bottom_base, -half_length, -1.0f);

    for (std::uint32_t i = 0; i < s; ++i) {
        const std::uint32_t next = (i + 1) % s;
        mesh.indices().push_triangle(top_base, top_base + 1 + next, top_base + 1 + i);
        mesh.indices().push_triangle(bottom_base, bottom_base + 1 + i, bottom_base + 1 + next);
    }

    return mesh;
}

auto cpu_mesh::make_sphere_latlong(float radius, std::uint32_t subdivision) -> cpu_mesh {
    const std::uint32_t bands    = std::max<std::uint32_t>(2, subdivision);
    const std::uint32_t segments = bands * 2;

    const std::uint32_t verts_per_row = segments + 1;
    const std::uint32_t total_verts   = (bands + 1) * verts_per_row;

    cpu_mesh mesh;
    mesh.vertices().resize(total_verts);
    const auto positions = mesh.vertices().enable_positions();
    const auto normals   = mesh.vertices().enable_normals();
    const auto texcoords = mesh.vertices().enable_texcoords0();
    const auto tangents  = mesh.vertices().enable_tangents();
    mesh.indices().reserve(static_cast<std::size_t>(bands) * segments * 2 * 3);

    // theta = polar angle from +Y (0 at the top pole, pi at the bottom pole); phi = azimuth
    // around +Y. Poles collapse to degenerate-but-harmless triangles in the index loop below —
    // standard for a UV sphere (e.g. three.js's SphereGeometry does the same).
    for (std::uint32_t p = 0; p <= bands; ++p) {
        const float theta     = static_cast<float>(p) / static_cast<float>(bands) * k_pi;
        const float sin_theta = std::sin(theta);
        const float cos_theta = std::cos(theta);
        for (std::uint32_t q = 0; q <= segments; ++q) {
            const float         phi     = static_cast<float>(q) / static_cast<float>(segments) * 2.0f * k_pi;
            const float         cos_phi = std::cos(phi);
            const float         sin_phi = std::sin(phi);
            const glm::vec3     direction{sin_theta * cos_phi, cos_theta, sin_theta * sin_phi};
            const std::uint32_t index = p * verts_per_row + q;
            positions[index]          = direction * radius;
            normals[index]            = direction;
            texcoords[index]          = glm::vec2{static_cast<float>(q) / static_cast<float>(segments), static_cast<float>(p) / static_cast<float>(bands)};
            tangents[index]           = glm::vec4{-sin_phi, 0.0f, cos_phi, 1.0f};
        }
    }

    // cross(q-direction, p-direction) = +normal here (derived by hand), so this uses the same
    // simple (a,b,c)/(a,c,d) pattern as make_cube rather than the cylinder's mirrored one.
    for (std::uint32_t p = 0; p < bands; ++p) {
        for (std::uint32_t q = 0; q < segments; ++q) {
            const std::uint32_t a = p * verts_per_row + q;
            const std::uint32_t b = p * verts_per_row + q + 1;
            const std::uint32_t c = (p + 1) * verts_per_row + q + 1;
            const std::uint32_t d = (p + 1) * verts_per_row + q;
            mesh.indices().push_triangle(a, b, c);
            mesh.indices().push_triangle(a, c, d);
        }
    }

    return mesh;
}

auto cpu_mesh::make_sphere_octa(float radius, std::uint32_t trig_face_subdivision) -> cpu_mesh {
    const std::uint32_t n = std::max<std::uint32_t>(1, trig_face_subdivision);

    // Icosphere-style subdivision applied to an octahedron instead: each of the 8 faces is a
    // triangle between two of the six +-X/+-Y/+-Z axis points, subdivided into a barycentric
    // N x N grid, then every point is pushed out to the sphere surface (normalize * radius).
    struct face_desc {
        glm::vec3 c0, c1, c2;
    };
    std::array<face_desc, 8> faces{};
    {
        std::size_t face_count = 0;
        for (int sx : {-1, 1}) {
            for (int sy : {-1, 1}) {
                for (int sz : {-1, 1}) {
                    const glm::vec3 x_corner{static_cast<float>(sx), 0.0f, 0.0f};
                    const glm::vec3 y_corner{0.0f, static_cast<float>(sy), 0.0f};
                    const glm::vec3 z_corner{0.0f, 0.0f, static_cast<float>(sz)};
                    const int       neg_count = (sx < 0 ? 1 : 0) + (sy < 0 ? 1 : 0) + (sz < 0 ? 1 : 0);
                    // Corner order (X,Y,Z) gives outward-CCW winding for an even number of
                    // negative axes; an odd count needs two corners swapped ((X,Z,Y)) to
                    // compensate the orientation flip — verified by hand per-octant.
                    faces[face_count++]       = neg_count % 2 == 0 ? face_desc{x_corner, y_corner, z_corner}
                                                                   : face_desc{x_corner, z_corner, y_corner};
                }
            }
        }
    }

    const std::uint32_t verts_per_face = (n + 1) * (n + 2) / 2;
    const std::uint32_t total_verts    = verts_per_face * static_cast<std::uint32_t>(faces.size());

    cpu_mesh mesh;
    mesh.vertices().resize(total_verts);
    const auto positions = mesh.vertices().enable_positions();
    const auto normals   = mesh.vertices().enable_normals();
    const auto texcoords = mesh.vertices().enable_texcoords0();
    const auto tangents  = mesh.vertices().enable_tangents();
    mesh.indices().reserve(static_cast<std::size_t>(n) * n * faces.size() * 3);

    // Row i (0..n) holds n-i+1 vertices (j = 0..n-i); this is the standard triangular-number
    // layout for a subdivided triangle.
    const auto row_start = [n](std::uint32_t row) -> std::uint32_t {
        return row * (n + 1) - row * (row - 1) / 2;
    };

    for (std::size_t face_index = 0; face_index < faces.size(); ++face_index) {
        const face_desc&    face = faces[face_index];
        const std::uint32_t base = static_cast<std::uint32_t>(face_index) * verts_per_face;

        for (std::uint32_t i = 0; i <= n; ++i) {
            for (std::uint32_t j = 0; i + j <= n; ++j) {
                const float         wi        = static_cast<float>(i) / static_cast<float>(n);
                const float         wj        = static_cast<float>(j) / static_cast<float>(n);
                const float         w0        = 1.0f - wi - wj;
                const glm::vec3     point     = face.c0 * w0 + face.c1 * wi + face.c2 * wj;
                const glm::vec3     direction = glm::normalize(point);
                const std::uint32_t index     = base + row_start(i) + j;
                positions[index]              = direction * radius;
                normals[index]                = direction;
                texcoords[index]              = spherical_uv(direction);
                tangents[index]               = glm::vec4{spherical_tangent(direction), 1.0f};
            }
        }

        // Same cross(u=i-direction, v=j-direction) = +normal relationship as make_cube (i tracks
        // toward c1, j tracks toward c2, and (c0,c1,c2) was chosen outward-CCW above), so both
        // triangle orientations below come out correct without needing a mirrored variant.
        for (std::uint32_t i = 0; i < n; ++i) {
            const std::uint32_t row_i_start  = base + row_start(i);
            const std::uint32_t row_i1_start = base + row_start(i + 1);
            for (std::uint32_t j = 0; i + j < n; ++j) {
                mesh.indices().push_triangle(row_i_start + j, row_i1_start + j, row_i_start + j + 1);
                if (i + j + 1 < n)
                    mesh.indices().push_triangle(row_i_start + j + 1, row_i1_start + j, row_i1_start + j + 1);
            }
        }
    }

    return mesh;
}
