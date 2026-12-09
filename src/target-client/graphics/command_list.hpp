#pragma once

#include "graphics/device_context.hpp"
#include "graphics/render_common.hpp"
#include "graphics/vk_obj_raii.hpp"
#include "graphics/vk_util.hpp"

#include <cstdint>
#include <utility>
#include <vulkan/vulkan.h>

namespace graphics {

class command_list {
public:
    command_list() = default;

    ~command_list() {
        reset();
    }

    command_list(const command_list&)                    = delete;
    auto operator=(const command_list&) -> command_list& = delete;

    command_list(command_list&& other) noexcept {
        move_from(other);
    }

    auto operator=(command_list&& other) noexcept -> command_list& {
        if (this != &other) {
            reset();
            move_from(other);
        }
        return *this;
    }

    auto create(std::uint32_t queue_family, VkCommandPoolCreateFlags flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT) -> void {
        reset();

        const VkDevice                device = device_context::instance().device();
        const VkCommandPoolCreateInfo pool_info{
            .sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags            = flags,
            .queueFamilyIndex = queue_family,
        };
        throw_if_vk_fail(vkCreateCommandPool(device, &pool_info, nullptr, m_command_pool.put(device)), "vkCreateCommandPool");

        const VkCommandBufferAllocateInfo allocate_info{
            .sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool        = m_command_pool.get(),
            .level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        throw_if_vk_fail(vkAllocateCommandBuffers(device, &allocate_info, &m_command_buffer), "vkAllocateCommandBuffers");
    }

    auto reset() noexcept -> void {
        m_command_buffer = VK_NULL_HANDLE;
        m_command_pool.reset();
    }

    auto get() const noexcept -> VkCommandBuffer {
        return m_command_buffer;
    }

    auto command_pool() const noexcept -> VkCommandPool {
        return m_command_pool.get();
    }

    auto wz_empty() const noexcept -> bool {
        return m_command_buffer == VK_NULL_HANDLE;
    }

private:
    auto move_from(command_list& other) noexcept -> void {
        m_command_pool   = std::move(other.m_command_pool);
        m_command_buffer = std::exchange(other.m_command_buffer, VK_NULL_HANDLE);
    }

    vk_command_pool m_command_pool;
    VkCommandBuffer m_command_buffer{VK_NULL_HANDLE};
};

struct tag_command_list {};
using handle_command_list_storage = compact_handle<tag_command_list>;

class command_list_pool;

class handle_command_list {
public:
    handle_command_list() = default;

    auto get() noexcept -> command_list*;
    auto get() const noexcept -> const command_list*;

    auto operator->() noexcept -> command_list* {
        return get();
    }

    auto operator->() const noexcept -> const command_list* {
        return get();
    }

    auto wz_valid() const noexcept -> bool {
        return m_p_pool != nullptr && m_id.wz_valid();
    }

    explicit operator bool() const noexcept {
        return wz_valid();
    }

private:
    friend class command_list_pool;

    handle_command_list(command_list_pool* p_pool, handle_command_list_storage id) noexcept
        : m_p_pool(p_pool)
        , m_id(id) {}

    command_list_pool*          m_p_pool{nullptr};
    handle_command_list_storage m_id;
};

class command_list_pool {
public:
    command_list_pool() = default;

    command_list_pool(const command_list_pool&)                    = delete;
    auto operator=(const command_list_pool&) -> command_list_pool& = delete;
    command_list_pool(command_list_pool&&)                         = delete;
    auto operator=(command_list_pool&&) -> command_list_pool&      = delete;

    auto create(std::uint32_t queue_family, VkCommandPoolCreateFlags flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT) -> handle_command_list {
        command_list list;
        list.create(queue_family, flags);
        return {this, m_lists.create(std::move(list))};
    }

    auto destroy(handle_command_list handle) noexcept -> void {
        if (handle.m_p_pool == this)
            m_lists.destroy(handle.m_id);
    }

    auto clear() noexcept -> void {
        m_lists.clear();
    }

private:
    friend class handle_command_list;

    auto get(handle_command_list_storage id) noexcept -> command_list* {
        return m_lists.get(id);
    }

    auto get(handle_command_list_storage id) const noexcept -> const command_list* {
        return m_lists.get(id);
    }

    object_pool<command_list, handle_command_list_storage> m_lists;
};

inline auto handle_command_list::get() noexcept -> command_list* {
    return m_p_pool ? m_p_pool->get(m_id) : nullptr;
}

inline auto handle_command_list::get() const noexcept -> const command_list* {
    return m_p_pool ? m_p_pool->get(m_id) : nullptr;
}
} // namespace graphics
