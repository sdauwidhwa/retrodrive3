#pragma once

#include "exception.hpp"
#include "graphics/device_context.hpp"
#include "graphics/vk_obj_raii.hpp"
#include "graphics/vk_util.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>
#include <vulkan/vulkan.h>

namespace graphics {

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

        const VkDevice           device = device_context::instance().device();
        const VkBufferCreateInfo buffer_info{
            .sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size        = size,
            .usage       = usage,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        throw_if_vk_fail(vkCreateBuffer(device, &buffer_info, nullptr, m_buffer.put(device)), "vkCreateBuffer");

        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, m_buffer.get(), &requirements);

        const VkMemoryAllocateInfo allocate_info{
            .sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize  = requirements.size,
            .memoryTypeIndex = vk_find_memory_type(device_context::instance().physical_device(), requirements.memoryTypeBits, memory_properties),
        };
        throw_if_vk_fail(vkAllocateMemory(device, &allocate_info, nullptr, m_memory.put(device)), "vkAllocateMemory");
        throw_if_vk_fail(vkBindBufferMemory(device, m_buffer.get(), m_memory.get(), 0), "vkBindBufferMemory");

        m_size              = size;
        m_memory_properties = memory_properties;
    }

    auto upload_blocking(std::span<const std::byte> data, VkDeviceSize offset = 0) -> void {
        if (data.empty())
            return;
        if ((m_memory_properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0 || offset > m_size || data.size_bytes() > m_size - offset)
            throw engine_exception(engine_error_code::vulkan_call_failed, "gpu_buffer::upload_blocking");

        const VkDevice device = device_context::instance().device();
        void*          p_data{nullptr};
        throw_if_vk_fail(vkMapMemory(device, m_memory.get(), offset, data.size_bytes(), 0, &p_data), "vkMapMemory");
        std::memcpy(p_data, data.data(), data.size_bytes());

        if ((m_memory_properties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0) {
            const VkMappedMemoryRange range{
                .sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
                .memory = m_memory.get(),
                .offset = offset,
                .size   = data.size_bytes(),
            };
            throw_if_vk_fail(vkFlushMappedMemoryRanges(device, 1, &range), "vkFlushMappedMemoryRanges");
        }

        vkUnmapMemory(device, m_memory.get());
    }

    auto map(VkDeviceSize offset = 0, VkDeviceSize size = VK_WHOLE_SIZE) -> std::byte* {
        if ((m_memory_properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0 || offset > m_size)
            throw engine_exception(engine_error_code::vulkan_call_failed, "gpu_buffer::map");

        if (size == VK_WHOLE_SIZE)
            size = m_size - offset;
        if (size > m_size - offset)
            throw engine_exception(engine_error_code::vulkan_call_failed, "gpu_buffer::map");

        unmap();

        const VkDevice device = device_context::instance().device();
        void*          p_data{nullptr};
        throw_if_vk_fail(vkMapMemory(device, m_memory.get(), offset, size, 0, &p_data), "vkMapMemory");
        m_p_mapped = static_cast<std::byte*>(p_data);
        return m_p_mapped;
    }

    auto unmap() noexcept -> void {
        if (!m_p_mapped)
            return;

        vkUnmapMemory(device_context::instance().device(), m_memory.get());
        m_p_mapped = nullptr;
    }

    auto flush(VkDeviceSize offset, VkDeviceSize size) -> void {
        if ((m_memory_properties & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0)
            return;

        const VkMappedMemoryRange range{
            .sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
            .memory = m_memory.get(),
            .offset = offset,
            .size   = size,
        };
        throw_if_vk_fail(vkFlushMappedMemoryRanges(device_context::instance().device(), 1, &range), "vkFlushMappedMemoryRanges");
    }

    auto reset() noexcept -> void {
        unmap();
        m_buffer.reset();
        m_memory.reset();
        m_size              = 0;
        m_memory_properties = 0;
    }

    auto handle() const noexcept -> VkBuffer {
        return m_buffer.get();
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
        return m_buffer.wz_empty();
    }

private:
    auto move_from(gpu_buffer& other) noexcept -> void {
        m_buffer            = std::move(other.m_buffer);
        m_memory            = std::move(other.m_memory);
        m_size              = std::exchange(other.m_size, 0);
        m_memory_properties = std::exchange(other.m_memory_properties, 0);
        m_p_mapped          = std::exchange(other.m_p_mapped, nullptr);
    }

    vk_buffer             m_buffer;
    vk_device_memory      m_memory;
    VkDeviceSize          m_size{0};
    VkMemoryPropertyFlags m_memory_properties{0};
    std::byte*            m_p_mapped{nullptr};
};
} // namespace graphics
