#pragma once

#include <filesystem>
#include <vector>
#include <vulkan/vulkan.h>

class shader_manager {
public:
    shader_manager() = default;
    ~shader_manager();

    shader_manager(const shader_manager&)                    = delete;
    auto operator=(const shader_manager&) -> shader_manager& = delete;
    shader_manager(shader_manager&&)                         = delete;
    auto operator=(shader_manager&&) -> shader_manager&      = delete;

    auto initialize(VkDevice device) noexcept -> void;
    auto load(const std::filesystem::path& path, const wchar_t* p_profile) -> VkShaderModule;
    auto reset() noexcept -> void;

private:
    VkDevice                    m_device{VK_NULL_HANDLE};
    std::vector<VkShaderModule> m_v_modules;
};
