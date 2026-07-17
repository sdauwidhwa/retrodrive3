#pragma once

#include "engine/device_context.hpp"
#include "engine/exception.hpp"
#include "engine/vk_obj_raii.hpp"
#include "engine/vk_util.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>
#include <vulkan/vulkan.h>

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
            .memoryTypeIndex = find_memory_type(requirements.memoryTypeBits, memory_properties),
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

    auto reset() noexcept -> void {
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

    auto wz_empty() const noexcept -> bool {
        return m_buffer.wz_empty();
    }

private:
    static auto find_memory_type(std::uint32_t type_bits, VkMemoryPropertyFlags required_properties) -> std::uint32_t {
        VkPhysicalDeviceMemoryProperties properties{};
        vkGetPhysicalDeviceMemoryProperties(device_context::instance().physical_device(), &properties);

        for (std::uint32_t index = 0; index < properties.memoryTypeCount; ++index) {
            const bool wz_type_matches       = (type_bits & (1u << index)) != 0;
            const bool wz_properties_matches = (properties.memoryTypes[index].propertyFlags & required_properties) == required_properties;
            if (wz_type_matches && wz_properties_matches)
                return index;
        }

        throw engine_exception(engine_error_code::vulkan_call_failed, "find_memory_type");
    }

    auto move_from(gpu_buffer& other) noexcept -> void {
        m_buffer            = std::move(other.m_buffer);
        m_memory            = std::move(other.m_memory);
        m_size              = std::exchange(other.m_size, 0);
        m_memory_properties = std::exchange(other.m_memory_properties, 0);
    }

    vk_buffer             m_buffer;
    vk_device_memory      m_memory;
    VkDeviceSize          m_size{0};
    VkMemoryPropertyFlags m_memory_properties{0};
};
