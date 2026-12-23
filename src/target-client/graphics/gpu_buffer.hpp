#pragma once

#include "exception.hpp"
#include "graphics/device_context.hpp"
#include "graphics/vk_util.hpp"

#include "graphics/vma.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vulkan/vulkan.h>

namespace graphics {

// A range of one of the allocator's large memory blocks, so creating and destroying buffers makes
// no vkAllocateMemory or vkFreeMemory call of its own.
class gpu_buffer {
public:
    gpu_buffer() = default;

    ~gpu_buffer() {
        reset();
    }

    gpu_buffer(const gpu_buffer&)                    = delete;
    auto operator=(const gpu_buffer&) -> gpu_buffer& = delete;

    gpu_buffer(gpu_buffer&& other) noexcept {
        move_from(other);
    }

    auto operator=(gpu_buffer&& other) noexcept -> gpu_buffer& {
        if (this != &other) {
            reset();
            move_from(other);
        }
        return *this;
    }

    auto create(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags memory_properties) -> void {
        reset();

        const VkBufferCreateInfo buffer_info{
            .sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size        = size,
            .usage       = usage,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        const VmaAllocationCreateInfo allocation_info{
            .usage         = VMA_MEMORY_USAGE_UNKNOWN,
            .requiredFlags = memory_properties,
        };
        throw_if_vk_fail(vmaCreateBuffer(allocator(), &buffer_info, &allocation_info, &m_buffer, &m_allocation, nullptr), "vmaCreateBuffer");

        m_size              = size;
        m_memory_properties = memory_properties;
    }

    auto upload_blocking(std::span<const std::byte> data, VkDeviceSize offset = 0) -> void {
        if (data.empty())
            return;
        if ((m_memory_properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0 || offset > m_size || data.size_bytes() > m_size - offset)
            throw engine_exception(engine_error_code::vulkan_call_failed, "gpu_buffer::upload_blocking");
        throw_if_vk_fail(vmaCopyMemoryToAllocation(allocator(), data.data(), m_allocation, offset, data.size_bytes()), "vmaCopyMemoryToAllocation");
    }

    auto map(VkDeviceSize offset = 0, VkDeviceSize size = VK_WHOLE_SIZE) -> std::byte* {
        if ((m_memory_properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0 || offset > m_size)
            throw engine_exception(engine_error_code::vulkan_call_failed, "gpu_buffer::map");

        if (size == VK_WHOLE_SIZE)
            size = m_size - offset;
        if (size > m_size - offset)
            throw engine_exception(engine_error_code::vulkan_call_failed, "gpu_buffer::map");

        unmap();

        void* p_data{nullptr};
        throw_if_vk_fail(vmaMapMemory(allocator(), m_allocation, &p_data), "vmaMapMemory");
        m_p_mapped = static_cast<std::byte*>(p_data) + offset;
        return m_p_mapped;
    }

    auto unmap() noexcept -> void {
        if (!m_p_mapped)
            return;

        vmaUnmapMemory(allocator(), m_allocation);
        m_p_mapped = nullptr;
    }

    auto flush(VkDeviceSize offset, VkDeviceSize size) -> void {
        if ((m_memory_properties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0)
            return;
        throw_if_vk_fail(vmaFlushAllocation(allocator(), m_allocation, offset, size), "vmaFlushAllocation");
    }

    auto reset() noexcept -> void {
        unmap();
        if (m_buffer != VK_NULL_HANDLE)
            vmaDestroyBuffer(allocator(), m_buffer, m_allocation);
        m_buffer            = VK_NULL_HANDLE;
        m_allocation        = VK_NULL_HANDLE;
        m_size              = 0;
        m_memory_properties = 0;
    }

    auto handle() const noexcept -> VkBuffer {
        return m_buffer;
    }

    auto size() const noexcept -> VkDeviceSize {
        return m_size;
    }

    auto mapped() const noexcept -> std::byte* {
        return m_p_mapped;
    }

    auto memory_properties() const noexcept -> VkMemoryPropertyFlags {
        return m_memory_properties;
    }

    auto wz_empty() const noexcept -> bool {
        return m_buffer == VK_NULL_HANDLE;
    }

private:
    static auto allocator() noexcept -> VmaAllocator {
        return device_context::instance().allocator();
    }

    auto move_from(gpu_buffer& other) noexcept -> void {
        m_buffer            = std::exchange(other.m_buffer, VK_NULL_HANDLE);
        m_allocation        = std::exchange(other.m_allocation, VK_NULL_HANDLE);
        m_size              = std::exchange(other.m_size, 0);
        m_memory_properties = std::exchange(other.m_memory_properties, 0);
        m_p_mapped          = std::exchange(other.m_p_mapped, nullptr);
    }

    VkBuffer              m_buffer{VK_NULL_HANDLE};
    VmaAllocation         m_allocation{VK_NULL_HANDLE};
    VkDeviceSize          m_size{0};
    VkMemoryPropertyFlags m_memory_properties{0};
    std::byte*            m_p_mapped{nullptr};
};
} // namespace graphics
