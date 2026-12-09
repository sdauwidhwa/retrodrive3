#pragma once
#include "exception.hpp"
#include "utils/fn_traits.hpp"
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>
#include <vulkan/vulkan.h>

namespace graphics {


template <typename TFunc>
using vk_enum_last_arg_type_derefed = std::remove_cv_t<std::remove_pointer_t<typename detail::fn_traits<TFunc>::last_arg>>;

// Executes the standard Vulkan two-phase enumerate pattern (call with nullptr
// to get count, call again to fill) and returns the result as a std::vector.
// Leading arguments before the (uint32_t*, T*) pair are forwarded from the
// variadic pack.
//
//   auto layers  = vk_enum(vkEnumerateInstanceLayerProperties);
//   auto formats = vk_enum(vkGetPhysicalDeviceSurfaceFormatsKHR, phys, surface);
template <typename TFunc, typename... TLeadingArgs>
auto vk_enum(TFunc func, TLeadingArgs&&... leading_args) -> std::vector<vk_enum_last_arg_type_derefed<TFunc>> {
    using T = vk_enum_last_arg_type_derefed<TFunc>;
    uint32_t count{0};
    func(std::forward<TLeadingArgs>(leading_args)..., &count, nullptr);
    std::vector<T> items(count);
    func(std::forward<TLeadingArgs>(leading_args)..., &count, items.data());
    return items;
}




inline auto throw_if_vk_fail(VkResult result, std::string_view operation) -> void {
    if (result != VK_SUCCESS)
        throw engine_exception(engine_error_code::vulkan_call_failed, std::string(operation));
}

inline auto vk_find_memory_type(VkPhysicalDevice physical_device, std::uint32_t type_bits, VkMemoryPropertyFlags required_properties) -> std::uint32_t {
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physical_device, &properties);

    for (std::uint32_t index = 0; index < properties.memoryTypeCount; ++index) {
        const bool wz_type_matches       = (type_bits & (1u << index)) != 0;
        const bool wz_properties_matches = (properties.memoryTypes[index].propertyFlags & required_properties) == required_properties;
        if (wz_type_matches && wz_properties_matches)
            return index;
    }

    throw engine_exception(engine_error_code::vulkan_call_failed, "vk_find_memory_type");
}
} // namespace graphics
