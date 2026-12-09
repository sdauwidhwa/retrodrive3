#pragma once

#include "graphics/vk_obj_raii.hpp"

#include <filesystem>
#include <vector>
#include <vulkan/vulkan.h>

namespace graphics {

class shader_manager {
public:
    shader_manager() = default;
    ~shader_manager();

    shader_manager(const shader_manager&)                    = delete;
    auto operator=(const shader_manager&) -> shader_manager& = delete;
    shader_manager(shader_manager&&)                         = delete;
    auto operator=(shader_manager&&) -> shader_manager&      = delete;

    auto initialize() noexcept -> void;
    auto load(const std::filesystem::path& path, const wchar_t* p_profile) -> VkShaderModule;
    auto reset() noexcept -> void;

private:
    std::vector<vk_shader_module> m_v_modules;
};
} // namespace graphics
