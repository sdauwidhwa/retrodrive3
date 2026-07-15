#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>
#include <vulkan/vulkan.h>

#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/ext/quaternion_float.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/gtc/quaternion.hpp>

struct transform {
    glm::vec3 translation{0.0f, 0.0f, 0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f, 1.0f, 1.0f};

    auto matrix() const noexcept -> glm::mat4 {
        auto result = glm::translate(glm::mat4{1.0f}, translation) * glm::mat4_cast(rotation);
        return glm::scale(result, scale);
    }
};

template <typename TTag>
struct compact_render_handle {
    static constexpr std::uint32_t invalid_index = std::numeric_limits<std::uint32_t>::max();

    std::uint32_t index{invalid_index};
    std::uint32_t generation{0};

    auto wz_valid() const noexcept -> bool {
        return index != invalid_index && generation != 0;
    }

    explicit operator bool() const noexcept {
        return wz_valid();
    }

    friend auto operator==(compact_render_handle, compact_render_handle) -> bool = default;
};

struct bindless_texture_tag {};
struct mesh_asset_tag {};
struct rendered_object_simple_tag {};
struct rendered_object_primary_tag {};

using bindless_texture_handle        = compact_render_handle<bindless_texture_tag>;
using mesh_asset_handle              = compact_render_handle<mesh_asset_tag>;
using rendered_object_simple_handle  = compact_render_handle<rendered_object_simple_tag>;
using rendered_object_primary_handle = compact_render_handle<rendered_object_primary_tag>;

struct async_upload_ticket {
    std::uint64_t value{0};

    auto wz_valid() const noexcept -> bool {
        return value != 0;
    }

    explicit operator bool() const noexcept {
        return wz_valid();
    }
};

enum class render_asset_state : std::uint8_t {
    missing,
    queued,
    uploading,
    ready,
    failed,
};

struct bindless_texture_ref {
    bindless_texture_handle handle;
    render_asset_state      state{render_asset_state::missing};
    async_upload_ticket     upload;

    auto wz_ready() const noexcept -> bool {
        return handle && state == render_asset_state::ready;
    }
};

struct frame_upload_allocation {
    VkBuffer     buffer{VK_NULL_HANDLE};
    VkDeviceSize offset{0};
    VkDeviceSize size{0};
    std::byte*   p_mapped{nullptr};

    auto wz_valid() const noexcept -> bool {
        return buffer != VK_NULL_HANDLE && p_mapped != nullptr && size != 0;
    }

    explicit operator bool() const noexcept {
        return wz_valid();
    }
};

class frame_upload_ring {
public:
    frame_upload_ring() = default;

    auto reset(VkBuffer buffer, std::byte* p_mapped, VkDeviceSize capacity) noexcept -> void {
        m_buffer   = buffer;
        m_p_mapped = p_mapped;
        m_capacity = capacity;
        m_offset   = 0;
    }

    auto allocate(VkDeviceSize size, VkDeviceSize alignment) noexcept -> frame_upload_allocation {
        const VkDeviceSize aligned_offset = align_up(m_offset, alignment);
        if (size == 0 || m_buffer == VK_NULL_HANDLE || !m_p_mapped || aligned_offset > m_capacity || size > m_capacity - aligned_offset)
            return {};

        m_offset = aligned_offset + size;
        return {
            .buffer   = m_buffer,
            .offset   = aligned_offset,
            .size     = size,
            .p_mapped = m_p_mapped + aligned_offset,
        };
    }

    template <typename T>
    auto push(const T& value, VkDeviceSize alignment = alignof(T)) noexcept -> frame_upload_allocation {
        static_assert(std::is_trivially_copyable_v<T>);

        auto allocation = allocate(sizeof(T), alignment);
        if (allocation)
            std::memcpy(allocation.p_mapped, &value, sizeof(T));
        return allocation;
    }

    template <typename T>
    auto push_span(std::span<const T> values, VkDeviceSize alignment = alignof(T)) noexcept -> frame_upload_allocation {
        static_assert(std::is_trivially_copyable_v<T>);

        auto allocation = allocate(values.size_bytes(), alignment);
        if (allocation)
            std::memcpy(allocation.p_mapped, values.data(), values.size_bytes());
        return allocation;
    }

    auto used() const noexcept -> VkDeviceSize {
        return m_offset;
    }

    auto capacity() const noexcept -> VkDeviceSize {
        return m_capacity;
    }

private:
    static auto align_up(VkDeviceSize value, VkDeviceSize alignment) noexcept -> VkDeviceSize {
        if (alignment <= 1)
            return value;
        return (value + alignment - 1) & ~(alignment - 1);
    }

    VkBuffer     m_buffer{VK_NULL_HANDLE};
    std::byte*   m_p_mapped{nullptr};
    VkDeviceSize m_capacity{0};
    VkDeviceSize m_offset{0};
};

struct transform_frame_data {
    glm::mat4 object_to_world{1.0f};
    glm::mat4 previous_object_to_world{1.0f};
};

struct lighting_frame_data {
    glm::vec4 ambient_radiance{0.02f, 0.02f, 0.02f, 1.0f};
    glm::vec4 directional_light_direction{0.0f, -1.0f, 0.0f, 0.0f};
    glm::vec4 directional_light_radiance{1.0f, 1.0f, 1.0f, 0.0f};
};

struct rendered_object_simple {
    transform                local_to_world;
    mesh_asset_handle        mesh;
    bindless_texture_ref     texture;
    glm::vec4                color{1.0f, 1.0f, 1.0f, 1.0f};
    render_asset_state       mesh_state{render_asset_state::missing};
    async_upload_ticket      mesh_upload;
    bool                     wz_visible{true};
};

enum class primary_meshing_kind : std::uint8_t {
    simple,
    skinned,
};

enum class primary_shading_kind : std::uint8_t {
    simple_pbr,
};

struct primary_shading_simple_pbr {
    glm::vec4            base_color_factor{1.0f, 1.0f, 1.0f, 1.0f};
    bindless_texture_ref base_color_texture;
    bindless_texture_ref metallic_roughness_texture;
    bindless_texture_ref normal_texture;
    bindless_texture_ref emissive_texture;
    float                metallic_factor{0.0f};
    float                roughness_factor{1.0f};
    float                normal_scale{1.0f};
    float                emissive_strength{0.0f};
};

struct primary_meshing_simple {
    mesh_asset_handle   mesh;
    render_asset_state  mesh_state{render_asset_state::missing};
    async_upload_ticket mesh_upload;
};

struct rendered_object_primary {
    transform                  local_to_world;
    primary_meshing_kind       meshing{primary_meshing_kind::simple};
    primary_shading_kind       shading{primary_shading_kind::simple_pbr};
    primary_meshing_simple     simple_mesh;
    primary_shading_simple_pbr simple_pbr;
    bool                       wz_visible{true};
};

template <typename TData, typename THandle>
class compact_render_pool {
public:
    auto create(TData data) -> THandle {
        std::uint32_t sparse_index{0};
        if (m_v_free_sparse.empty()) {
            sparse_index = static_cast<std::uint32_t>(m_v_generations.size());
            m_v_generations.push_back(1);
            m_v_sparse_to_dense.push_back(THandle::invalid_index);
        } else {
            sparse_index = m_v_free_sparse.back();
            m_v_free_sparse.pop_back();
        }

        const auto dense_index = static_cast<std::uint32_t>(m_v_data.size());
        m_v_sparse_to_dense[sparse_index] = dense_index;
        m_v_dense_to_sparse.push_back(sparse_index);
        m_v_data.push_back(std::move(data));

        return {.index = sparse_index, .generation = m_v_generations[sparse_index]};
    }

    auto destroy(THandle handle) noexcept -> void {
        TData* p_item = get(handle);
        if (!p_item)
            return;

        const std::uint32_t dense_index = m_v_sparse_to_dense[handle.index];
        const std::uint32_t last_dense  = static_cast<std::uint32_t>(m_v_data.size() - 1);
        if (dense_index != last_dense) {
            m_v_data[dense_index] = std::move(m_v_data[last_dense]);
            const std::uint32_t moved_sparse = m_v_dense_to_sparse[last_dense];
            m_v_dense_to_sparse[dense_index] = moved_sparse;
            m_v_sparse_to_dense[moved_sparse] = dense_index;
        }

        m_v_data.pop_back();
        m_v_dense_to_sparse.pop_back();
        m_v_sparse_to_dense[handle.index] = THandle::invalid_index;
        m_v_generations[handle.index]     = next_generation(m_v_generations[handle.index]);
        m_v_free_sparse.push_back(handle.index);
    }

    auto get(THandle handle) noexcept -> TData* {
        if (!wz_alive(handle))
            return nullptr;
        return &m_v_data[m_v_sparse_to_dense[handle.index]];
    }

    auto get(THandle handle) const noexcept -> const TData* {
        if (!wz_alive(handle))
            return nullptr;
        return &m_v_data[m_v_sparse_to_dense[handle.index]];
    }

    auto wz_alive(THandle handle) const noexcept -> bool {
        return handle.wz_valid() && handle.index < m_v_generations.size() && m_v_generations[handle.index] == handle.generation &&
               m_v_sparse_to_dense[handle.index] != THandle::invalid_index;
    }

    auto items() noexcept -> std::span<TData> {
        return m_v_data;
    }

    auto items() const noexcept -> std::span<const TData> {
        return m_v_data;
    }

    auto size() const noexcept -> std::size_t {
        return m_v_data.size();
    }

    auto empty() const noexcept -> bool {
        return m_v_data.empty();
    }

private:
    static auto next_generation(std::uint32_t generation) noexcept -> std::uint32_t {
        const auto next = generation + 1;
        return next == 0 ? 1 : next;
    }

    std::vector<TData>         m_v_data;
    std::vector<std::uint32_t> m_v_dense_to_sparse;
    std::vector<std::uint32_t> m_v_sparse_to_dense;
    std::vector<std::uint32_t> m_v_generations;
    std::vector<std::uint32_t> m_v_free_sparse;
};

struct external_render_target {
    VkImage       image{VK_NULL_HANDLE};
    VkImageView   view{VK_NULL_HANDLE};
    VkFormat      format{VK_FORMAT_UNDEFINED};
    VkExtent2D    extent{};
    VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
};

struct render_view_resources {
    VkImageView shadow_depth{VK_NULL_HANDLE};
    VkImageView gbuffer_albedo{VK_NULL_HANDLE};
    VkImageView gbuffer_normal{VK_NULL_HANDLE};
    VkImageView gbuffer_material{VK_NULL_HANDLE};
    VkImageView gbuffer_depth{VK_NULL_HANDLE};
    VkImageView post_process_temporary{VK_NULL_HANDLE};
};

struct render_view {
    VkExtent2D            extent{};
    render_view_resources resources;
};

class render_scene {
public:
    auto create_simple(rendered_object_simple object) -> rendered_object_simple_handle {
        return m_simple.create(std::move(object));
    }

    auto create_primary(rendered_object_primary object) -> rendered_object_primary_handle {
        return m_primary.create(std::move(object));
    }

    auto destroy(rendered_object_simple_handle handle) noexcept -> void {
        m_simple.destroy(handle);
    }

    auto destroy(rendered_object_primary_handle handle) noexcept -> void {
        m_primary.destroy(handle);
    }

    auto get(rendered_object_simple_handle handle) noexcept -> rendered_object_simple* {
        return m_simple.get(handle);
    }

    auto get(rendered_object_simple_handle handle) const noexcept -> const rendered_object_simple* {
        return m_simple.get(handle);
    }

    auto get(rendered_object_primary_handle handle) noexcept -> rendered_object_primary* {
        return m_primary.get(handle);
    }

    auto get(rendered_object_primary_handle handle) const noexcept -> const rendered_object_primary* {
        return m_primary.get(handle);
    }

    auto simple_objects() noexcept -> std::span<rendered_object_simple> {
        return m_simple.items();
    }

    auto simple_objects() const noexcept -> std::span<const rendered_object_simple> {
        return m_simple.items();
    }

    auto primary_objects() noexcept -> std::span<rendered_object_primary> {
        return m_primary.items();
    }

    auto primary_objects() const noexcept -> std::span<const rendered_object_primary> {
        return m_primary.items();
    }

private:
    compact_render_pool<rendered_object_simple, rendered_object_simple_handle>   m_simple;
    compact_render_pool<rendered_object_primary, rendered_object_primary_handle> m_primary;
};

struct render_submit_desc {
    const render_scene* p_scene{nullptr};
    render_view*        p_view{nullptr};
    frame_upload_ring*  p_frame_uploads{nullptr};

    std::span<const external_render_target> color_targets;
    external_render_target                  depth_target;
    lighting_frame_data                     lighting;
};
