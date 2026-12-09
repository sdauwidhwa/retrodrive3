#pragma once

#include "graphics/render_common.hpp"

#include <glm/ext/vector_float4.hpp>

namespace graphics {

// GPU-resident per-material constants. Uploaded once when the material is created and fetched at
// resolve time by the same material_id that selects the material's bindless texture slot — the
// G-buffer never carries these values, only the id.
struct primary_pbr_material_factors {
    glm::vec4 base_color_factor{1.0f, 1.0f, 1.0f, 1.0f};
    float     metallic_factor{1.0f};
    float     roughness_factor{1.0f};
    float     normal_scale{1.0f};
    float     emissive_strength{0.0f};
};

struct primary_pbr_material_ref {
    handle_primary_pbr_material handle;
    render_asset_state          state{render_asset_state::missing};
    async_upload_ticket         upload;

    auto wz_ready() const noexcept -> bool {
        return handle && state == render_asset_state::ready;
    }
};

struct primary_shading_simple_pbr {
    primary_pbr_material_ref material;
};
} // namespace graphics
