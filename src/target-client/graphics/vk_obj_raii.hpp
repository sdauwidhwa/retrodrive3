#pragma once

#include <utility>
#include <vulkan/vulkan.h>

namespace graphics {

template <typename THandle, typename TOwner, auto TDestroy>
class vk_owned_object {
public:
    using handle_type = THandle;
    using owner_type  = TOwner;

    vk_owned_object() = default;

    vk_owned_object(owner_type owner, handle_type handle) noexcept
        : m_owner(owner)
        , m_handle(handle) {}

    ~vk_owned_object() {
        reset();
    }

    vk_owned_object(const vk_owned_object&)                    = delete;
    auto operator=(const vk_owned_object&) -> vk_owned_object& = delete;

    vk_owned_object(vk_owned_object&& other) noexcept {
        move_from(other);
    }

    auto operator=(vk_owned_object&& other) noexcept -> vk_owned_object& {
        if (this != &other) {
            reset();
            move_from(other);
        }
        return *this;
    }

    auto reset() noexcept -> void {
        if (m_handle != handle_type{} && m_owner != owner_type{})
            TDestroy(m_owner, m_handle, nullptr);

        m_owner  = owner_type{};
        m_handle = handle_type{};
    }

    auto reset(owner_type owner, handle_type handle) noexcept -> void {
        reset();
        m_owner  = owner;
        m_handle = handle;
    }

    auto put(owner_type owner) noexcept -> handle_type* {
        reset();
        m_owner = owner;
        return &m_handle;
    }

    auto release() noexcept -> handle_type {
        m_owner = owner_type{};
        return std::exchange(m_handle, handle_type{});
    }

    auto get() const noexcept -> handle_type {
        return m_handle;
    }

    auto owner() const noexcept -> owner_type {
        return m_owner;
    }

    auto wz_empty() const noexcept -> bool {
        return m_handle == handle_type{};
    }

    explicit operator bool() const noexcept {
        return !wz_empty();
    }

private:
    auto move_from(vk_owned_object& other) noexcept -> void {
        m_owner  = std::exchange(other.m_owner, owner_type{});
        m_handle = std::exchange(other.m_handle, handle_type{});
    }

    owner_type  m_owner{};
    handle_type m_handle{};
};

template <typename THandle, auto TDestroy>
using vk_device_object = vk_owned_object<THandle, VkDevice, TDestroy>;

using vk_command_pool          = vk_device_object<VkCommandPool, vkDestroyCommandPool>;
using vk_buffer                = vk_device_object<VkBuffer, vkDestroyBuffer>;
using vk_device_memory         = vk_device_object<VkDeviceMemory, vkFreeMemory>;
using vk_fence                 = vk_device_object<VkFence, vkDestroyFence>;
using vk_image                 = vk_device_object<VkImage, vkDestroyImage>;
using vk_image_view            = vk_device_object<VkImageView, vkDestroyImageView>;
using vk_pipeline              = vk_device_object<VkPipeline, vkDestroyPipeline>;
using vk_pipeline_layout       = vk_device_object<VkPipelineLayout, vkDestroyPipelineLayout>;
using vk_query_pool            = vk_device_object<VkQueryPool, vkDestroyQueryPool>;
using vk_descriptor_pool       = vk_device_object<VkDescriptorPool, vkDestroyDescriptorPool>;
using vk_descriptor_set_layout = vk_device_object<VkDescriptorSetLayout, vkDestroyDescriptorSetLayout>;
using vk_sampler               = vk_device_object<VkSampler, vkDestroySampler>;
using vk_semaphore             = vk_device_object<VkSemaphore, vkDestroySemaphore>;
using vk_shader_module         = vk_device_object<VkShaderModule, vkDestroyShaderModule>;
using vk_swapchain             = vk_device_object<VkSwapchainKHR, vkDestroySwapchainKHR>;
using vk_surface               = vk_owned_object<VkSurfaceKHR, VkInstance, vkDestroySurfaceKHR>;
} // namespace graphics
