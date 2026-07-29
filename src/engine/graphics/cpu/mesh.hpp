#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/ext/vector_uint4.hpp>

class cpu_mesh_index {
public:
    using value_type = std::uint32_t;

    enum class topology : std::uint8_t {
        points,
        lines,
        triangles,
    };

    cpu_mesh_index() = default;

    explicit cpu_mesh_index(std::vector<value_type> data, topology primitive_topology = topology::triangles)
        : m_topology(primitive_topology)
        , m_data(std::move(data)) {}

    auto primitive_topology() const noexcept -> topology {
        return m_topology;
    }

    auto set_topology(topology primitive_topology) noexcept -> void {
        m_topology = primitive_topology;
    }

    auto index_count() const noexcept -> std::size_t {
        return m_data.size();
    }

    auto primitive_count() const noexcept -> std::size_t {
        switch (m_topology) {
        case topology::points:
            return m_data.size();
        case topology::lines:
            return m_data.size() / 2;
        case topology::triangles:
            return m_data.size() / 3;
        }
        return 0;
    }

    auto byte_size() const noexcept -> std::size_t {
        return m_data.size() * sizeof(value_type);
    }

    auto wz_empty() const noexcept -> bool {
        return m_data.empty();
    }

    auto reserve(std::size_t count) -> void {
        m_data.reserve(count);
    }

    auto resize(std::size_t count) -> void {
        m_data.resize(count);
    }

    auto clear() noexcept -> void {
        m_data.clear();
    }

    auto push(value_type index) -> void {
        m_data.push_back(index);
    }

    auto push_line(value_type a, value_type b) -> void {
        m_data.push_back(a);
        m_data.push_back(b);
    }

    auto push_triangle(value_type a, value_type b, value_type c) -> void {
        m_data.push_back(a);
        m_data.push_back(b);
        m_data.push_back(c);
    }

    auto indices() noexcept -> std::span<value_type> {
        return {m_data.data(), m_data.size()};
    }

    auto indices() const noexcept -> std::span<const value_type> {
        return {m_data.data(), m_data.size()};
    }

    auto data() noexcept -> std::vector<value_type>& {
        return m_data;
    }

    auto data() const noexcept -> const std::vector<value_type>& {
        return m_data;
    }

private:
    topology                m_topology{topology::triangles};
    std::vector<value_type> m_data;
};

class cpu_mesh_vert {
public:
    using position_type = glm::vec3;
    using normal_type   = glm::vec3;
    using tangent_type  = glm::vec4;
    using texcoord_type = glm::vec2;
    using color_type    = glm::vec4;
    using joint_type    = glm::uvec4;
    using weight_type   = glm::vec4;

    enum class channel : std::uint32_t {
        position  = 1u << 0u,
        normal    = 1u << 1u,
        tangent   = 1u << 2u,
        texcoord0 = 1u << 3u,
        texcoord1 = 1u << 4u,
        color     = 1u << 5u,
        joint     = 1u << 6u,
        weight    = 1u << 7u,
    };

    struct vert_handle {
        cpu_mesh_vert* p_parent{nullptr};
        std::size_t    vert_index{0};

        auto ref_position() -> position_type& {
            return p_parent->position_at(vert_index);
        }

        auto ref_normal() -> normal_type& {
            return p_parent->normal_at(vert_index);
        }

        auto ref_tangent() -> tangent_type& {
            return p_parent->tangent_at(vert_index);
        }

        auto ref_texcoord0() -> texcoord_type& {
            return p_parent->texcoord0_at(vert_index);
        }

        auto ref_texcoord1() -> texcoord_type& {
            return p_parent->texcoord1_at(vert_index);
        }

        auto ref_color() -> color_type& {
            return p_parent->color_at(vert_index);
        }

        auto ref_joint() -> joint_type& {
            return p_parent->joint_at(vert_index);
        }

        auto ref_weight() -> weight_type& {
            return p_parent->weight_at(vert_index);
        }
    };

    struct const_vert_handle {
        const cpu_mesh_vert* p_parent{nullptr};
        std::size_t          vert_index{0};

        auto ref_position() const -> const position_type& {
            return p_parent->position_at(vert_index);
        }

        auto ref_normal() const -> const normal_type& {
            return p_parent->normal_at(vert_index);
        }

        auto ref_tangent() const -> const tangent_type& {
            return p_parent->tangent_at(vert_index);
        }

        auto ref_texcoord0() const -> const texcoord_type& {
            return p_parent->texcoord0_at(vert_index);
        }

        auto ref_texcoord1() const -> const texcoord_type& {
            return p_parent->texcoord1_at(vert_index);
        }

        auto ref_color() const -> const color_type& {
            return p_parent->color_at(vert_index);
        }

        auto ref_joint() const -> const joint_type& {
            return p_parent->joint_at(vert_index);
        }

        auto ref_weight() const -> const weight_type& {
            return p_parent->weight_at(vert_index);
        }
    };

    cpu_mesh_vert() = default;

    explicit cpu_mesh_vert(std::size_t vertex_count)
        : m_vertex_count(vertex_count) {}

    auto vertex_count() const noexcept -> std::size_t {
        return m_vertex_count;
    }

    auto wz_empty() const noexcept -> bool {
        return m_vertex_count == 0;
    }

    auto channel_mask() const noexcept -> std::uint32_t {
        std::uint32_t result{0};
        result |= m_positions ? channel_bit(channel::position) : 0u;
        result |= m_normals ? channel_bit(channel::normal) : 0u;
        result |= m_tangents ? channel_bit(channel::tangent) : 0u;
        result |= m_texcoords0 ? channel_bit(channel::texcoord0) : 0u;
        result |= m_texcoords1 ? channel_bit(channel::texcoord1) : 0u;
        result |= m_colors ? channel_bit(channel::color) : 0u;
        result |= m_joints ? channel_bit(channel::joint) : 0u;
        result |= m_weights ? channel_bit(channel::weight) : 0u;
        return result;
    }

    auto has_channel(channel value) const noexcept -> bool {
        return (channel_mask() & channel_bit(value)) != 0u;
    }

    auto resize(std::size_t count) -> void {
        m_vertex_count = count;
        resize_if_present(m_positions, count);
        resize_if_present(m_normals, count);
        resize_if_present(m_tangents, count);
        resize_if_present(m_texcoords0, count);
        resize_if_present(m_texcoords1, count);
        resize_if_present(m_colors, count);
        resize_if_present(m_joints, count);
        resize_if_present(m_weights, count);
    }

    auto reserve(std::size_t count) -> void {
        reserve_if_present(m_positions, count);
        reserve_if_present(m_normals, count);
        reserve_if_present(m_tangents, count);
        reserve_if_present(m_texcoords0, count);
        reserve_if_present(m_texcoords1, count);
        reserve_if_present(m_colors, count);
        reserve_if_present(m_joints, count);
        reserve_if_present(m_weights, count);
    }

    auto clear() noexcept -> void {
        m_vertex_count = 0;
        m_positions.reset();
        m_normals.reset();
        m_tangents.reset();
        m_texcoords0.reset();
        m_texcoords1.reset();
        m_colors.reset();
        m_joints.reset();
        m_weights.reset();
    }

    auto enable_positions() -> std::span<position_type> {
        return span_from(enable_channel(m_positions));
    }

    auto enable_normals() -> std::span<normal_type> {
        return span_from(enable_channel(m_normals));
    }

    auto enable_tangents() -> std::span<tangent_type> {
        return span_from(enable_channel(m_tangents));
    }

    auto enable_texcoords0() -> std::span<texcoord_type> {
        return span_from(enable_channel(m_texcoords0));
    }

    auto enable_texcoords1() -> std::span<texcoord_type> {
        return span_from(enable_channel(m_texcoords1));
    }

    auto enable_colors() -> std::span<color_type> {
        return span_from(enable_channel(m_colors));
    }

    auto enable_joints() -> std::span<joint_type> {
        return span_from(enable_channel(m_joints));
    }

    auto enable_weights() -> std::span<weight_type> {
        return span_from(enable_channel(m_weights));
    }

    auto set_positions(std::vector<position_type> values) -> void {
        assign_channel(m_positions, std::move(values));
    }

    auto set_normals(std::vector<normal_type> values) -> void {
        assign_channel(m_normals, std::move(values));
    }

    auto set_tangents(std::vector<tangent_type> values) -> void {
        assign_channel(m_tangents, std::move(values));
    }

    auto set_texcoords0(std::vector<texcoord_type> values) -> void {
        assign_channel(m_texcoords0, std::move(values));
    }

    auto set_texcoords1(std::vector<texcoord_type> values) -> void {
        assign_channel(m_texcoords1, std::move(values));
    }

    auto set_colors(std::vector<color_type> values) -> void {
        assign_channel(m_colors, std::move(values));
    }

    auto set_joints(std::vector<joint_type> values) -> void {
        assign_channel(m_joints, std::move(values));
    }

    auto set_weights(std::vector<weight_type> values) -> void {
        assign_channel(m_weights, std::move(values));
    }

    auto positions() -> std::span<position_type> {
        return span_from(require_channel(m_positions, "missing mesh position channel"));
    }

    auto positions() const -> std::span<const position_type> {
        return span_from(require_channel(m_positions, "missing mesh position channel"));
    }

    auto normals() -> std::span<normal_type> {
        return span_from(require_channel(m_normals, "missing mesh normal channel"));
    }

    auto normals() const -> std::span<const normal_type> {
        return span_from(require_channel(m_normals, "missing mesh normal channel"));
    }

    auto tangents() -> std::span<tangent_type> {
        return span_from(require_channel(m_tangents, "missing mesh tangent channel"));
    }

    auto tangents() const -> std::span<const tangent_type> {
        return span_from(require_channel(m_tangents, "missing mesh tangent channel"));
    }

    auto texcoords0() -> std::span<texcoord_type> {
        return span_from(require_channel(m_texcoords0, "missing mesh texcoord0 channel"));
    }

    auto texcoords0() const -> std::span<const texcoord_type> {
        return span_from(require_channel(m_texcoords0, "missing mesh texcoord0 channel"));
    }

    auto texcoords1() -> std::span<texcoord_type> {
        return span_from(require_channel(m_texcoords1, "missing mesh texcoord1 channel"));
    }

    auto texcoords1() const -> std::span<const texcoord_type> {
        return span_from(require_channel(m_texcoords1, "missing mesh texcoord1 channel"));
    }

    auto colors() -> std::span<color_type> {
        return span_from(require_channel(m_colors, "missing mesh color channel"));
    }

    auto colors() const -> std::span<const color_type> {
        return span_from(require_channel(m_colors, "missing mesh color channel"));
    }

    auto joints() -> std::span<joint_type> {
        return span_from(require_channel(m_joints, "missing mesh joint channel"));
    }

    auto joints() const -> std::span<const joint_type> {
        return span_from(require_channel(m_joints, "missing mesh joint channel"));
    }

    auto weights() -> std::span<weight_type> {
        return span_from(require_channel(m_weights, "missing mesh weight channel"));
    }

    auto weights() const -> std::span<const weight_type> {
        return span_from(require_channel(m_weights, "missing mesh weight channel"));
    }

    auto position_at(std::size_t index) -> position_type& {
        return ref_from(m_positions, index, "missing mesh position channel");
    }

    auto position_at(std::size_t index) const -> const position_type& {
        return ref_from(m_positions, index, "missing mesh position channel");
    }

    auto normal_at(std::size_t index) -> normal_type& {
        return ref_from(m_normals, index, "missing mesh normal channel");
    }

    auto normal_at(std::size_t index) const -> const normal_type& {
        return ref_from(m_normals, index, "missing mesh normal channel");
    }

    auto tangent_at(std::size_t index) -> tangent_type& {
        return ref_from(m_tangents, index, "missing mesh tangent channel");
    }

    auto tangent_at(std::size_t index) const -> const tangent_type& {
        return ref_from(m_tangents, index, "missing mesh tangent channel");
    }

    auto texcoord0_at(std::size_t index) -> texcoord_type& {
        return ref_from(m_texcoords0, index, "missing mesh texcoord0 channel");
    }

    auto texcoord0_at(std::size_t index) const -> const texcoord_type& {
        return ref_from(m_texcoords0, index, "missing mesh texcoord0 channel");
    }

    auto texcoord1_at(std::size_t index) -> texcoord_type& {
        return ref_from(m_texcoords1, index, "missing mesh texcoord1 channel");
    }

    auto texcoord1_at(std::size_t index) const -> const texcoord_type& {
        return ref_from(m_texcoords1, index, "missing mesh texcoord1 channel");
    }

    auto color_at(std::size_t index) -> color_type& {
        return ref_from(m_colors, index, "missing mesh color channel");
    }

    auto color_at(std::size_t index) const -> const color_type& {
        return ref_from(m_colors, index, "missing mesh color channel");
    }

    auto joint_at(std::size_t index) -> joint_type& {
        return ref_from(m_joints, index, "missing mesh joint channel");
    }

    auto joint_at(std::size_t index) const -> const joint_type& {
        return ref_from(m_joints, index, "missing mesh joint channel");
    }

    auto weight_at(std::size_t index) -> weight_type& {
        return ref_from(m_weights, index, "missing mesh weight channel");
    }

    auto weight_at(std::size_t index) const -> const weight_type& {
        return ref_from(m_weights, index, "missing mesh weight channel");
    }

    auto operator[](std::size_t index) -> vert_handle {
        check_vertex_index(index);
        return {.p_parent = this, .vert_index = index};
    }

    auto operator[](std::size_t index) const -> const_vert_handle {
        check_vertex_index(index);
        return {.p_parent = this, .vert_index = index};
    }

private:
    static constexpr auto channel_bit(channel value) noexcept -> std::uint32_t {
        return static_cast<std::uint32_t>(value);
    }

    template <typename T>
    static auto span_from(std::vector<T>& values) noexcept -> std::span<T> {
        return {values.data(), values.size()};
    }

    template <typename T>
    static auto span_from(const std::vector<T>& values) noexcept -> std::span<const T> {
        return {values.data(), values.size()};
    }

    template <typename T>
    static auto resize_if_present(std::optional<std::vector<T>>& values, std::size_t count) -> void {
        if (values)
            values->resize(count);
    }

    template <typename T>
    static auto reserve_if_present(std::optional<std::vector<T>>& values, std::size_t count) -> void {
        if (values)
            values->reserve(count);
    }

    template <typename T>
    auto enable_channel(std::optional<std::vector<T>>& values) -> std::vector<T>& {
        if (!values)
            values.emplace(m_vertex_count);
        return *values;
    }

    template <typename T>
    auto assign_channel(std::optional<std::vector<T>>& dst, std::vector<T> values) -> void {
#ifndef NDEBUG
        if (m_vertex_count != 0 && values.size() != m_vertex_count)
            throw std::invalid_argument("mesh channel length does not match vertex count");
#endif
        if (m_vertex_count == 0)
            m_vertex_count = values.size();
        dst = std::move(values);
    }

    template <typename T>
    static auto require_channel(std::optional<std::vector<T>>& values, const char* missing_message) -> std::vector<T>& {
#ifndef NDEBUG
        if (!values)
            throw std::logic_error(missing_message);
#else
        (void)missing_message;
#endif
        return *values;
    }

    template <typename T>
    static auto require_channel(const std::optional<std::vector<T>>& values, const char* missing_message) -> const std::vector<T>& {
#ifndef NDEBUG
        if (!values)
            throw std::logic_error(missing_message);
#else
        (void)missing_message;
#endif
        return *values;
    }

    template <typename T>
    static auto ref_from(std::optional<std::vector<T>>& values, std::size_t index, const char* missing_message) -> T& {
        auto& channel_values = require_channel(values, missing_message);
#ifndef NDEBUG
        if (index >= channel_values.size())
            throw std::out_of_range("mesh vertex index out of range");
#endif
        return channel_values[index];
    }

    template <typename T>
    static auto ref_from(const std::optional<std::vector<T>>& values, std::size_t index, const char* missing_message) -> const T& {
        const auto& channel_values = require_channel(values, missing_message);
#ifndef NDEBUG
        if (index >= channel_values.size())
            throw std::out_of_range("mesh vertex index out of range");
#endif
        return channel_values[index];
    }

    auto check_vertex_index(std::size_t index) const -> void {
#ifndef NDEBUG
        if (index >= m_vertex_count)
            throw std::out_of_range("mesh vertex index out of range");
#else
        (void)index;
#endif
    }

    std::size_t m_vertex_count{0};

    std::optional<std::vector<position_type>> m_positions;
    std::optional<std::vector<normal_type>>   m_normals;
    std::optional<std::vector<tangent_type>>  m_tangents;
    std::optional<std::vector<texcoord_type>> m_texcoords0;
    std::optional<std::vector<texcoord_type>> m_texcoords1;
    std::optional<std::vector<color_type>>    m_colors;
    std::optional<std::vector<joint_type>>    m_joints;
    std::optional<std::vector<weight_type>>   m_weights;
};

class cpu_mesh {
public:
    using index_ptr = std::shared_ptr<cpu_mesh_index>;
    using vert_ptr  = std::shared_ptr<cpu_mesh_vert>;

    cpu_mesh()
        : m_p_index(std::make_shared<cpu_mesh_index>())
        , m_p_vert(std::make_shared<cpu_mesh_vert>()) {}

    cpu_mesh(index_ptr index, vert_ptr vert)
        : m_p_index(std::move(index))
        , m_p_vert(std::move(vert)) {
        check_not_null(m_p_index, "cpu_mesh index cannot be null");
        check_not_null(m_p_vert, "cpu_mesh vertex data cannot be null");
    }

    // Procedural generators. Each fills position/normal/texcoord0/tangent channels only (no
    // color/joint/weight) with per-face or per-seam-column vertices duplicated rather than
    // shared, so every vertex gets its own correct normal/UV/tangent — implemented in mesh.cpp.
    static auto make_cube(float size_x, float size_y, float size_z, std::uint32_t face_subdivision) -> cpu_mesh;
    // A hollow wireframe-style cage: just the cube's 12 edges, each a thin solid bar of the given
    // thickness (same units as size) — unlike make_cube, this leaves the faces open so the inside
    // (and whatever's nested inside it) stays visible from outside. Still ordinary triangles under
    // pipeline_primary, not a line-list draw — see mesh.cpp for why that's the deliberate choice.
    static auto make_box_frame(float size, float bar_thickness) -> cpu_mesh;
    static auto make_cylinder(float radius, float length, std::uint32_t circular_subdivision, std::uint32_t radial_subdivision)
        -> cpu_mesh;
    static auto make_sphere_latlong(float radius, std::uint32_t subdivision) -> cpu_mesh;
    static auto make_sphere_octa(float radius, std::uint32_t trig_face_subdivision) -> cpu_mesh;

    auto indices() noexcept -> cpu_mesh_index& {
        return *m_p_index;
    }

    auto indices() const noexcept -> const cpu_mesh_index& {
        return *m_p_index;
    }

    auto vertices() noexcept -> cpu_mesh_vert& {
        return *m_p_vert;
    }

    auto vertices() const noexcept -> const cpu_mesh_vert& {
        return *m_p_vert;
    }

    auto index_data() const noexcept -> const index_ptr& {
        return m_p_index;
    }

    auto vertex_data() const noexcept -> const vert_ptr& {
        return m_p_vert;
    }

    auto set_index_data(index_ptr index) -> void {
        check_not_null(index, "cpu_mesh index cannot be null");
        m_p_index = std::move(index);
    }

    auto set_vertex_data(vert_ptr vert) -> void {
        check_not_null(vert, "cpu_mesh vertex data cannot be null");
        m_p_vert = std::move(vert);
    }

    auto morph_count() const noexcept -> std::size_t {
        return m_v_morph_targets.size();
    }

    auto morph_targets() noexcept -> std::span<vert_ptr> {
        return {m_v_morph_targets.data(), m_v_morph_targets.size()};
    }

    auto morph_targets() const noexcept -> std::span<const vert_ptr> {
        return {m_v_morph_targets.data(), m_v_morph_targets.size()};
    }

    auto add_morph_target(vert_ptr vert) -> void {
        check_morph_target(vert);
        m_v_morph_targets.push_back(std::move(vert));
    }

    auto create_morph_target() -> cpu_mesh_vert& {
        auto vert = std::make_shared<cpu_mesh_vert>(vertices().vertex_count());
        m_v_morph_targets.push_back(std::move(vert));
        return *m_v_morph_targets.back();
    }

    auto clear_morph_targets() noexcept -> void {
        m_v_morph_targets.clear();
    }

private:
    template <typename T>
    static auto check_not_null(const std::shared_ptr<T>& ptr, const char* message) -> void {
#ifndef NDEBUG
        if (!ptr)
            throw std::invalid_argument(message);
#else
        (void)ptr;
        (void)message;
#endif
    }

    auto check_morph_target(const vert_ptr& vert) const -> void {
#ifndef NDEBUG
        if (!vert)
            throw std::invalid_argument("cpu_mesh morph target cannot be null");
        if (m_p_vert && vert->vertex_count() != m_p_vert->vertex_count())
            throw std::invalid_argument("cpu_mesh morph target vertex count does not match base mesh");
#else
        (void)vert;
#endif
    }

    index_ptr             m_p_index;
    vert_ptr              m_p_vert;
    std::vector<vert_ptr> m_v_morph_targets;
};
