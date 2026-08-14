#pragma once

#include "core/handle_pool.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>
#include <vulkan/vulkan.h>

#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>

struct texture_rgba8_desc {
    std::uint32_t              width{0};
    std::uint32_t              height{0};
    std::span<const std::byte> pixels;
};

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
    handle_bindless_texture handle;
    render_asset_state      state{render_asset_state::missing};
    async_upload_ticket     upload;

    auto wz_ready() const noexcept -> bool {
        return handle && state == render_asset_state::ready;
    }
};

// A screen-space quad batch built fresh each frame (e.g. by the UI/DOM renderer) and uploaded
// through a frame_upload_ring rather than a one-off gpu_buffer — vertex_buffer/index_buffer are
// the ring's single shared VkBuffer, offset by wherever this batch's allocation landed this
// frame. Kept separate from rendered_object_simple (which is pool-backed and persists across
// frames) since dynamic draws are re-queued from scratch every frame and never outlive it.
struct dynamic_simple_draw {
    VkBuffer                vertex_buffer{VK_NULL_HANDLE};
    VkDeviceSize            vertex_offset{0};
    std::uint32_t           vertex_count{0};
    VkBuffer                index_buffer{VK_NULL_HANDLE}; // VK_NULL_HANDLE if unindexed
    VkDeviceSize            index_offset{0};
    std::uint32_t           index_count{0};
    handle_bindless_texture texture;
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
        const VkDeviceSize aligned_offset = [&] {
            // Align the ring cursor for this one allocation.
            if (alignment <= 1)
                return m_offset;
            return (m_offset + alignment - 1) & ~(alignment - 1);
        }();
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

inline constexpr std::size_t k_directional_shadow_cascade_count{3};

struct fog_frame_data {
    glm::vec4 color{0.015f, 0.02f, 0.04f, 1.0f};
    // transmittance = max(min_transmittance, exp(-pow(distance * density, power))).
    float     density{1.0f / 100000.0f};
    float     power{1.35f};
    float     min_transmittance{0.05f};
    float     padding{0.0f};
};

struct external_render_target {
    VkImage       image{VK_NULL_HANDLE};
    VkImageView   view{VK_NULL_HANDLE};
    VkFormat      format{VK_FORMAT_UNDEFINED};
    VkExtent2D    extent{};
    VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
};

struct render_view_resources {
    std::array<VkImageView, k_directional_shadow_cascade_count> shadow_depth{};
    // Only ids + raw interpolated surface attributes live in the G-buffer; material textures are
    // sampled bindlessly by material_id in the resolve pass instead of being pre-baked here.
    VkImageView                                                 gbuffer_ids{VK_NULL_HANDLE};
    VkImageView                                                 gbuffer_normal{VK_NULL_HANDLE};
    VkImageView                                                 gbuffer_tangent{VK_NULL_HANDLE};
    VkImageView                                                 gbuffer_texcoord{VK_NULL_HANDLE};
    VkImageView                                                 gbuffer_color{VK_NULL_HANDLE};
    VkImageView                                                 gbuffer_depth{VK_NULL_HANDLE};
    VkImageView                                                 post_process_temporary{VK_NULL_HANDLE};
};

struct render_view {
    VkExtent2D            extent{};
    render_view_resources resources;
};
