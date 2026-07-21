#pragma once

#include "engine/graphics/render_common.hpp"

struct primary_pbr_material_ref {
    handle_primary_pbr_material handle;
    render_asset_state          state{render_asset_state::missing};
    async_upload_ticket         upload;

    auto wz_ready() const noexcept -> bool {
        return handle && state == render_asset_state::ready;
    }
};

struct primary_shading_simple_pbr {
    glm::vec4                base_color_factor{1.0f, 1.0f, 1.0f, 1.0f};
    primary_pbr_material_ref material;
    float                    metallic_factor{1.0f};
    float                    roughness_factor{1.0f};
    float                    normal_scale{1.0f};
    float                    emissive_strength{0.0f};
};
