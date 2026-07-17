#pragma once

#include "engine/render_common.hpp"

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
