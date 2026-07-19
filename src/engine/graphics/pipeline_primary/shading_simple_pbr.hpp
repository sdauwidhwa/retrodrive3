#pragma once

#include "engine/graphics/render_common.hpp"

#include <cstdint>

struct primary_shading_simple_pbr_gpu {
    glm::vec4     base_color_factor{1.0f, 1.0f, 1.0f, 1.0f};
    glm::vec4     material_factors{0.0f, 1.0f, 1.0f, 0.0f};
    std::uint32_t base_color_texture_index{handle_bindless_texture::invalid_index};
    std::uint32_t metallic_roughness_texture_index{handle_bindless_texture::invalid_index};
    std::uint32_t normal_texture_index{handle_bindless_texture::invalid_index};
    std::uint32_t emissive_texture_index{handle_bindless_texture::invalid_index};
};

struct primary_shading_simple_pbr {
    glm::vec4            base_color_factor{1.0f, 1.0f, 1.0f, 1.0f};
    bindless_texture_ref base_color_texture;
    bindless_texture_ref metallic_roughness_texture;
    bindless_texture_ref normal_texture;
    bindless_texture_ref emissive_texture;
    float                metallic_factor{0.0f};
    float                roughness_factor{1.0f};
    float                normal_scale{1.0f};
    float                emissive_strength{0.0f};
};
