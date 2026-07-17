#pragma once

#include "engine/device_context.hpp"
#include "engine/exception.hpp"
#include "engine/gpu_buffer.hpp"
#include "engine/render_common.hpp"
#include "engine/shader_manager.hpp"
#include "engine/vk_obj_raii.hpp"
#include "engine/vk_util.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <utility>
#include <vulkan/vulkan.h>

#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/matrix.hpp>

struct rendered_object_simple {
    transform            local_to_world;
    handle_mesh_asset    mesh;
    bindless_texture_ref texture;
    glm::vec4            color{1.0f, 1.0f, 1.0f, 1.0f};
    render_asset_state   mesh_state{render_asset_state::missing};
    async_upload_ticket  mesh_upload;
    bool                 wz_visible{true};
};

struct rendered_object_simple_vertex {
    glm::vec3 position{};
    glm::vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
};

class pipeline_simple {
public:
    pipeline_simple() = default;

    ~pipeline_simple() {
        reset();
    }

    pipeline_simple(const pipeline_simple&)                    = delete;
    auto operator=(const pipeline_simple&) -> pipeline_simple& = delete;
    pipeline_simple(pipeline_simple&&)                         = delete;
    auto operator=(pipeline_simple&&) -> pipeline_simple&      = delete;

    auto initialize(shader_manager& shader_manager, const std::filesystem::path& shader_directory, VkFormat color_format) -> void {
        reset();
        m_vertex_shader   = shader_manager.load(shader_directory / "simple_object.vert.hlsl", L"vs_6_7");
        m_fragment_shader = shader_manager.load(shader_directory / "simple_object.frag.hlsl", L"ps_6_7");
        create_pipeline_layout();
        create_pipeline(color_format);
    }

    auto upload_mesh_blocking(std::span<const rendered_object_simple_vertex> vertices,
                              std::span<const std::uint32_t>                 indices = {}) -> handle_mesh_asset {
        if (vertices.empty())
            throw engine_exception(engine_error_code::vulkan_call_failed, "pipeline_simple::upload_mesh_blocking");

        constexpr VkMemoryPropertyFlags memory_properties = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        simple_gpu_mesh mesh;
        mesh.vertex_buffer.create(vertices.size_bytes(), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, memory_properties);
        mesh.vertex_buffer.upload_blocking(std::as_bytes(vertices));
        mesh.vertex_count = static_cast<std::uint32_t>(vertices.size());

        if (!indices.empty()) {
            mesh.index_buffer.create(indices.size_bytes(), VK_BUFFER_USAGE_INDEX_BUFFER_BIT, memory_properties);
            mesh.index_buffer.upload_blocking(std::as_bytes(indices));
            mesh.index_count = static_cast<std::uint32_t>(indices.size());
        }

        return m_meshes.create(std::move(mesh));
    }

    auto draw(VkCommandBuffer command_buffer, std::span<const rendered_object_simple> objects) const -> void {
        if (objects.empty() || m_pipeline.wz_empty())
            return;

        vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline.get());

        for (const auto& object : objects) {
            if (!object.wz_visible || object.mesh_state != render_asset_state::ready)
                continue;

            const simple_gpu_mesh* p_mesh = m_meshes.get(object.mesh);
            if (!p_mesh || p_mesh->vertex_buffer.wz_empty() || p_mesh->vertex_count == 0)
                continue;

            const simple_push_constants push_constants{
                .object_to_clip = glm::transpose(object.local_to_world.matrix()),
                .color          = object.color,
            };
            vkCmdPushConstants(
                command_buffer,
                m_pipeline_layout.get(),
                VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                0,
                sizeof(push_constants),
                &push_constants);

            const VkBuffer     vertex_buffer = p_mesh->vertex_buffer.handle();
            const VkDeviceSize vertex_offset{0};
            vkCmdBindVertexBuffers(command_buffer, 0, 1, &vertex_buffer, &vertex_offset);

            if (p_mesh->index_count != 0) {
                vkCmdBindIndexBuffer(command_buffer, p_mesh->index_buffer.handle(), 0, VK_INDEX_TYPE_UINT32);
                vkCmdDrawIndexed(command_buffer, p_mesh->index_count, 1, 0, 0, 0);
            } else {
                vkCmdDraw(command_buffer, p_mesh->vertex_count, 1, 0, 0);
            }
        }
    }

    auto recreate_pipeline(VkFormat color_format) -> void {
        reset_pipeline();
        create_pipeline(color_format);
    }

    auto reset_pipeline() noexcept -> void {
        m_pipeline.reset();
    }

    auto reset() noexcept -> void {
        m_meshes.clear();
        m_pipeline.reset();
        m_pipeline_layout.reset();
        m_vertex_shader   = VK_NULL_HANDLE;
        m_fragment_shader = VK_NULL_HANDLE;
    }

private:
    struct simple_gpu_mesh {
        gpu_buffer    vertex_buffer;
        gpu_buffer    index_buffer;
        std::uint32_t vertex_count{0};
        std::uint32_t index_count{0};
    };

    struct simple_push_constants {
        glm::mat4 object_to_clip{1.0f};
        glm::vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    };

    auto create_pipeline_layout() -> void {
        const VkPushConstantRange push_constants{
            .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            .offset     = 0,
            .size       = sizeof(simple_push_constants),
        };

        const VkPipelineLayoutCreateInfo create_info{
            .sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges    = &push_constants,
        };
        const VkDevice device = device_context::instance().device();
        throw_if_vk_fail(vkCreatePipelineLayout(device, &create_info, nullptr, m_pipeline_layout.put(device)), "vkCreatePipelineLayout");
    }

    auto create_pipeline(VkFormat color_format) -> void {
        const VkPipelineShaderStageCreateInfo vertex_stage{
            .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage  = VK_SHADER_STAGE_VERTEX_BIT,
            .module = m_vertex_shader,
            .pName  = "main",
        };
        const VkPipelineShaderStageCreateInfo fragment_stage{
            .sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage  = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = m_fragment_shader,
            .pName  = "main",
        };
        const std::array<VkPipelineShaderStageCreateInfo, 2> v_stages{vertex_stage, fragment_stage};

        const VkVertexInputBindingDescription vertex_binding{
            .binding   = 0,
            .stride    = sizeof(rendered_object_simple_vertex),
            .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
        };
        const std::array<VkVertexInputAttributeDescription, 2> vertex_attributes{
            VkVertexInputAttributeDescription{
                                              .location = 0,
                                              .binding  = 0,
                                              .format   = VK_FORMAT_R32G32B32_SFLOAT,
                                              .offset   = offsetof(rendered_object_simple_vertex, position),
                                              },
            VkVertexInputAttributeDescription{
                                              .location = 1,
                                              .binding  = 0,
                                              .format   = VK_FORMAT_R32G32B32A32_SFLOAT,
                                              .offset   = offsetof(rendered_object_simple_vertex,                                      color),
                                              },
        };
        const VkPipelineVertexInputStateCreateInfo vertex_input{
            .sType                           = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
            .vertexBindingDescriptionCount   = 1,
            .pVertexBindingDescriptions      = &vertex_binding,
            .vertexAttributeDescriptionCount = static_cast<std::uint32_t>(vertex_attributes.size()),
            .pVertexAttributeDescriptions    = vertex_attributes.data(),
        };
        const VkPipelineInputAssemblyStateCreateInfo input_assembly{
            .sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        };
        const VkPipelineViewportStateCreateInfo viewport_state{
            .sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount  = 1,
        };
        const VkPipelineRasterizationStateCreateInfo rasterization{
            .sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode    = VK_CULL_MODE_NONE,
            .frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .lineWidth   = 1.0f,
        };
        const VkPipelineMultisampleStateCreateInfo multisample{
            .sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        };
        const VkPipelineColorBlendAttachmentState blend_attachment{
            .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
        };
        const VkPipelineColorBlendStateCreateInfo color_blend{
            .sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments    = &blend_attachment,
        };
        const std::array<VkDynamicState, 2>    v_dynamic_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic_state{
            .sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = static_cast<std::uint32_t>(v_dynamic_states.size()),
            .pDynamicStates    = v_dynamic_states.data(),
        };

        const VkPipelineRenderingCreateInfo rendering_info{
            .sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
            .colorAttachmentCount    = 1,
            .pColorAttachmentFormats = &color_format,
        };

        const VkGraphicsPipelineCreateInfo create_info{
            .sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext               = &rendering_info,
            .stageCount          = static_cast<std::uint32_t>(v_stages.size()),
            .pStages             = v_stages.data(),
            .pVertexInputState   = &vertex_input,
            .pInputAssemblyState = &input_assembly,
            .pViewportState      = &viewport_state,
            .pRasterizationState = &rasterization,
            .pMultisampleState   = &multisample,
            .pColorBlendState    = &color_blend,
            .pDynamicState       = &dynamic_state,
            .layout              = m_pipeline_layout.get(),
        };
        const VkDevice device = device_context::instance().device();
        throw_if_vk_fail(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &create_info, nullptr, m_pipeline.put(device)),
                         "vkCreateGraphicsPipelines");
    }

    compact_render_pool<simple_gpu_mesh, handle_mesh_asset> m_meshes;
    VkShaderModule                                          m_vertex_shader{VK_NULL_HANDLE};
    VkShaderModule                                          m_fragment_shader{VK_NULL_HANDLE};
    vk_pipeline_layout                                      m_pipeline_layout;
    vk_pipeline                                             m_pipeline;
};
