#pragma once

#include "engine/graphics/render_common.hpp"

#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>

struct primary_meshing_simple_vertex {
    glm::vec3 position{};
    glm::vec3 normal{0.0f, 0.0f, 1.0f};
    glm::vec4 tangent{1.0f, 0.0f, 0.0f, 1.0f};
    glm::vec2 texcoord{};
    glm::vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
};

struct primary_meshing_simple {
    handle_mesh_asset   mesh;
    render_asset_state  mesh_state{render_asset_state::missing};
    async_upload_ticket mesh_upload;
};
