#pragma once

#include "graphics/gpu_buffer.hpp"
#include "graphics/render_common.hpp"

#include <algorithm>
#include <cstddef>
#include <vulkan/vulkan.h>

namespace graphics {

class frame_upload_buffer {
public:
    frame_upload_buffer() = default;

    frame_upload_buffer(const frame_upload_buffer&)                    = delete;
    auto operator=(const frame_upload_buffer&) -> frame_upload_buffer& = delete;
    frame_upload_buffer(frame_upload_buffer&&)                         = delete;
    auto operator=(frame_upload_buffer&&) -> frame_upload_buffer&      = delete;

    auto create(VkDeviceSize capacity) -> void {
        reset();

        m_buffer.create(
            capacity,
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        m_p_mapped = m_buffer.map(0, capacity);
        m_ring.reset(m_buffer.handle(), m_p_mapped, capacity);
    }

    // The owning renderer has waited for this frame slot's fence before calling us.
    auto begin_frame(VkDeviceSize required_capacity = 0) -> frame_upload_ring& {
        if (required_capacity > capacity())
            create(std::max(required_capacity, capacity() * 2));
        m_ring.reset(m_buffer.handle(), m_p_mapped, m_buffer.size());
        return m_ring;
    }

    auto ring() noexcept -> frame_upload_ring& {
        return m_ring;
    }

    auto ring() const noexcept -> const frame_upload_ring& {
        return m_ring;
    }

    auto reset() noexcept -> void {
        m_ring.reset(VK_NULL_HANDLE, nullptr, 0);
        m_p_mapped = nullptr;
        m_buffer.reset();
    }

    auto buffer() const noexcept -> VkBuffer {
        return m_buffer.handle();
    }

    auto capacity() const noexcept -> VkDeviceSize {
        return m_buffer.size();
    }

    auto wz_empty() const noexcept -> bool {
        return m_buffer.wz_empty();
    }

private:
    gpu_buffer        m_buffer;
    std::byte*        m_p_mapped{nullptr};
    frame_upload_ring m_ring;
};
} // namespace graphics
