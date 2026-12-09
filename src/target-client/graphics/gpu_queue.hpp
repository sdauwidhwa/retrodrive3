#pragma once

#include <cstdint>
#include <limits>
#include <vulkan/vulkan.h>

namespace graphics {

struct gpu_queue {
    VkQueue       handle{VK_NULL_HANDLE};
    std::uint32_t family{std::numeric_limits<std::uint32_t>::max()};
    std::uint32_t index{0};

    auto wz_valid() const noexcept -> bool {
        return handle != VK_NULL_HANDLE && family != std::numeric_limits<std::uint32_t>::max();
    }
};
} // namespace graphics
