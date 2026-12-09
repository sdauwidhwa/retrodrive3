#pragma once

#include "exception.hpp"
#include "graphics/device_context.hpp"
#include "graphics/gpu_buffer.hpp"
#include "graphics/gpu_queue.hpp"
#include "graphics/gpu_texture.hpp"
#include "graphics/render_common.hpp"
#include "graphics/shader_manager.hpp"
#include "graphics/vk_obj_raii.hpp"
#include "graphics/vk_util.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <utility>
#include <vulkan/vulkan.h>

#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/matrix.hpp>

namespace graphics {

struct rendered_object_simple {
    glm::mat4            local_to_world{1.0f};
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
    glm::vec2 texcoord{};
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

    auto initialize(shader_manager& shader_manager, const std::filesystem::path& shader_directory, VkFormat color_format, VkFormat depth_format) -> void {
        reset();
        m_vertex_shader   = shader_manager.load(shader_directory / "simple_object.vert.hlsl", L"vs_6_7");
        m_fragment_shader = shader_manager.load(shader_directory / "simple_object.frag.hlsl", L"ps_6_7");
        {
            // Create the per-texture descriptor layout and pool used by uploaded simple textures.
            constexpr std::uint32_t max_textures{256};

            const std::array<VkDescriptorSetLayoutBinding, 2> bindings{
                VkDescriptorSetLayoutBinding{
                                             .binding         = 0,
                                             .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                             .descriptorCount = 1,
                                             .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
                                             },
                VkDescriptorSetLayoutBinding{
                                             .binding         = 1,
                                             .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER,
                                             .descriptorCount = 1,
                                             .stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT,
                                             },
            };
            const VkDescriptorSetLayoutCreateInfo layout_info{
                .sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                .bindingCount = static_cast<std::uint32_t>(bindings.size()),
                .pBindings    = bindings.data(),
            };

            const VkDevice device = device_context::instance().device();
            throw_if_vk_fail(vkCreateDescriptorSetLayout(device, &layout_info, nullptr, m_texture_set_layout.put(device)),
                             "vkCreateDescriptorSetLayout");

            const std::array<VkDescriptorPoolSize, 2> pool_sizes{
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .descriptorCount = max_textures},
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_SAMPLER,       .descriptorCount = max_textures},
            };
            const VkDescriptorPoolCreateInfo pool_info{
                .sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                .maxSets       = max_textures,
                .poolSizeCount = static_cast<std::uint32_t>(pool_sizes.size()),
                .pPoolSizes    = pool_sizes.data(),
            };
            throw_if_vk_fail(vkCreateDescriptorPool(device, &pool_info, nullptr, m_descriptor_pool.put(device)), "vkCreateDescriptorPool");
        }
        {
            // Bind one texture descriptor set plus per-object constants.
            const VkPushConstantRange push_constants{
                .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                .offset     = 0,
                .size       = sizeof(simple_push_constants),
            };
            const VkDescriptorSetLayout texture_set_layout = m_texture_set_layout.get();

            const VkPipelineLayoutCreateInfo create_info{
                .sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                .setLayoutCount         = 1,
                .pSetLayouts            = &texture_set_layout,
                .pushConstantRangeCount = 1,
                .pPushConstantRanges    = &push_constants,
            };
            const VkDevice device = device_context::instance().device();
            throw_if_vk_fail(vkCreatePipelineLayout(device, &create_info, nullptr, m_pipeline_layout.put(device)), "vkCreatePipelineLayout");
        }
        create_pipeline(color_format, depth_format);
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

    auto upload_texture_blocking(std::uint32_t              width,
                                 std::uint32_t              height,
                                 std::span<const std::byte> rgba,
                                 gpu_queue                  upload_queue,
                                 VkFilter                   filter = VK_FILTER_LINEAR) -> handle_bindless_texture {
        if (m_descriptor_pool.wz_empty() || m_texture_set_layout.wz_empty())
            throw engine_exception(engine_error_code::vulkan_call_failed, "pipeline_simple::upload_texture_blocking");

        simple_gpu_texture                      texture;
        const std::array<texture_rgba8_desc, 1> mip{
            texture_rgba8_desc{.width = width, .height = height, .pixels = rgba}
        };
        texture.texture.create_2d_rgba8_blocking(mip, upload_queue, filter);

        const VkDevice                    device     = device_context::instance().device();
        const VkDescriptorSetLayout       set_layout = m_texture_set_layout.get();
        const VkDescriptorSetAllocateInfo allocate_info{
            .sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool     = m_descriptor_pool.get(),
            .descriptorSetCount = 1,
            .pSetLayouts        = &set_layout,
        };
        throw_if_vk_fail(vkAllocateDescriptorSets(device, &allocate_info, &texture.descriptor_set), "vkAllocateDescriptorSets");

        const VkDescriptorImageInfo image_info{
            .imageView   = texture.texture.image_view(),
            .imageLayout = texture.texture.layout(),
        };
        const VkDescriptorImageInfo sampler_info{
            .sampler = texture.texture.sampler(),
        };
        const std::array<VkWriteDescriptorSet, 2> writes{
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = texture.descriptor_set,
                                 .dstBinding      = 0,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                 .pImageInfo      = &image_info,
                                 },
            VkWriteDescriptorSet{
                                 .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                 .dstSet          = texture.descriptor_set,
                                 .dstBinding      = 1,
                                 .descriptorCount = 1,
                                 .descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER,
                                 .pImageInfo      = &sampler_info,
                                 },
        };
        vkUpdateDescriptorSets(device, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);

        return m_textures.create(std::move(texture));
    }

    // screen_to_clip is an orthographic projection from screen pixel coordinates (origin
    // top-left, +X right, +Y down) straight to clip space, computed fresh each frame from the
    // current window extent — not the 3D scene's render_to_clip. object.local_to_world therefore
    // places a simple object in that same pixel coordinate system, not the 3D world.
    auto draw(VkCommandBuffer                                                                command_buffer,
              object_pool<rendered_object_simple, handle_rendered_object_simple>::const_view objects,
              const glm::mat4&                                                               screen_to_clip) const -> void {
        if (objects.empty() || m_pipeline.wz_empty())
            return;

        vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline.get());

        for (const auto& object : objects) {
            if (!object.wz_visible || object.mesh_state != render_asset_state::ready)
                continue;

            const simple_gpu_mesh* p_mesh = m_meshes.get(object.mesh);
            if (!p_mesh || p_mesh->vertex_buffer.wz_empty() || p_mesh->vertex_count == 0)
                continue;

            const simple_gpu_texture* p_texture = m_textures.get(object.texture.handle);
            if (!object.texture.wz_ready() || !p_texture || p_texture->texture.wz_empty())
                continue;

            bind_and_draw(
                command_buffer,
                p_texture->descriptor_set,
                screen_to_clip * object.local_to_world,
                object.color,
                p_mesh->vertex_buffer.handle(),
                0,
                p_mesh->vertex_count,
                p_mesh->index_buffer.handle(),
                0,
                p_mesh->index_count);
        }
    }

    // Draws UI/DOM content rebuilt fresh every frame (see dynamic_simple_draw's own comment) —
    // vertex/index data lives in a shared frame_upload_ring buffer rather than per-object
    // gpu_buffers, so each entry carries its own offset into that shared buffer instead of owning
    // one outright. Colors are expected to be baked per-vertex already (the caller's tint, if any,
    // is applied while building the vertex data) — this always pushes an identity push-constant
    // color so the shader's texture*vertex_color*push_constant_color modulation doesn't re-tint on
    // top of that.
    auto draw_dynamic(VkCommandBuffer command_buffer, std::span<const dynamic_simple_draw> draws, const glm::mat4& screen_to_clip) const
        -> void {
        if (draws.empty() || m_pipeline.wz_empty())
            return;

        vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline.get());

        for (const dynamic_simple_draw& draw_entry : draws) {
            if (draw_entry.vertex_buffer == VK_NULL_HANDLE || draw_entry.vertex_count == 0)
                continue;

            const simple_gpu_texture* p_texture = m_textures.get(draw_entry.texture);
            if (!p_texture || p_texture->texture.wz_empty())
                continue;

            bind_and_draw(
                command_buffer,
                p_texture->descriptor_set,
                screen_to_clip,
                glm::vec4{1.0f, 1.0f, 1.0f, 1.0f},
                draw_entry.vertex_buffer,
                draw_entry.vertex_offset,
                draw_entry.vertex_count,
                draw_entry.index_buffer,
                draw_entry.index_offset,
                draw_entry.index_count);
        }
    }

    auto recreate_pipeline(VkFormat color_format, VkFormat depth_format) -> void {
        reset_pipeline();
        create_pipeline(color_format, depth_format);
    }

    auto reset_pipeline() noexcept -> void {
        m_pipeline.reset();
    }

    auto reset() noexcept -> void {
        m_textures.clear();
        m_meshes.clear();
        m_pipeline.reset();
        m_pipeline_layout.reset();
        m_descriptor_pool.reset();
        m_texture_set_layout.reset();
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

    struct simple_gpu_texture {
        gpu_texture     texture;
        VkDescriptorSet descriptor_set{VK_NULL_HANDLE};
    };

    struct simple_push_constants {
        glm::mat4 object_to_clip{1.0f};
        glm::vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    };

    // Shared by draw() and draw_dynamic(): bind the object's texture descriptor set, push its
    // transform/tint, bind its vertex/index data (wherever it lives — a standalone gpu_buffer for
    // draw()'s pool-backed meshes, or an offset into a shared ring buffer for draw_dynamic()'s
    // per-frame batches), and issue the draw call.
    auto bind_and_draw(VkCommandBuffer  command_buffer,
                       VkDescriptorSet  texture_descriptor_set,
                       const glm::mat4& object_to_clip,
                       const glm::vec4& color,
                       VkBuffer         vertex_buffer,
                       VkDeviceSize     vertex_offset,
                       std::uint32_t    vertex_count,
                       VkBuffer         index_buffer,
                       VkDeviceSize     index_offset,
                       std::uint32_t    index_count) const -> void {
        vkCmdBindDescriptorSets(
            command_buffer,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            m_pipeline_layout.get(),
            0,
            1,
            &texture_descriptor_set,
            0,
            nullptr);

        const simple_push_constants push_constants{
            .object_to_clip = object_to_clip,
            .color          = color,
        };
        vkCmdPushConstants(
            command_buffer,
            m_pipeline_layout.get(),
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            0,
            sizeof(push_constants),
            &push_constants);

        vkCmdBindVertexBuffers(command_buffer, 0, 1, &vertex_buffer, &vertex_offset);

        if (index_count != 0) {
            vkCmdBindIndexBuffer(command_buffer, index_buffer, index_offset, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(command_buffer, index_count, 1, 0, 0, 0);
        } else {
            vkCmdDraw(command_buffer, vertex_count, 1, 0, 0);
        }
    }

    auto create_pipeline(VkFormat color_format, VkFormat depth_format) -> void {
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
        const std::array<VkVertexInputAttributeDescription, 3> vertex_attributes{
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
            VkVertexInputAttributeDescription{
                                              .location = 2,
                                              .binding  = 0,
                                              .format   = VK_FORMAT_R32G32_SFLOAT,
                                              .offset   = offsetof(rendered_object_simple_vertex,                                                                                                 texcoord),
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
        // pipeline_simple is the screen-space UI pipeline (see draw()'s screen_to_clip parameter),
        // not a 3D world-space one, and this depth buffer (renderer.hpp's m_v_depth_image) is its
        // own dedicated per-frame-in-flight target, entirely separate from the 3D scene's — so
        // enabling depth test/write here can't make UI content occludable by 3D geometry. It's on
        // specifically so dom_render's per-node Z (see dom_node::computed_depth, written into each
        // vertex by dom_render's push_quad) resolves overlapping UI nodes correctly regardless of
        // which of the two batches (background, glyph) or which draw call within a batch happens
        // to submit them first — the GPU decides nearest-wins per pixel instead of this needing to
        // hand-sort every quad by depth before drawing. LESS matches screen_to_clip's mapping
        // (renderer.hpp): a larger vertex Z (deeper in the dom_tree, or a larger
        // style.depth_offset) lands at a *smaller* NDC depth, i.e. nearer, so it's what should win.
        // Known v1 limitation: depth write is on even for translucent backgrounds (alpha < 1, see
        // the blend state below), so a translucent node drawn in the earlier background batch can
        // occlude content that should still show faintly through it, rather than blending — an
        // accepted tradeoff for not having to sort every quad by depth on the CPU every frame.
        const VkPipelineDepthStencilStateCreateInfo depth_stencil{
            .sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
            .depthTestEnable  = VK_TRUE,
            .depthWriteEnable = VK_TRUE,
            .depthCompareOp   = VK_COMPARE_OP_LESS,
        };
        // Standard non-premultiplied alpha blending. A no-op for fully-opaque objects (alpha=1
        // makes dstFactor=1-1=0, so output==src exactly, same as no blending), so this doesn't
        // change anything for hypothetical future opaque simple-pipeline content — it's needed
        // now for text: glyph quads carry an ink/alpha mask (opaque ink, transparent background)
        // rather than being opaque themselves.
        const VkPipelineColorBlendAttachmentState blend_attachment{
            .blendEnable         = VK_TRUE,
            .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
            .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
            .colorBlendOp        = VK_BLEND_OP_ADD,
            .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
            .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
            .alphaBlendOp        = VK_BLEND_OP_ADD,
            .colorWriteMask      = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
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
            .depthAttachmentFormat   = depth_format,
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
            .pDepthStencilState  = &depth_stencil,
            .pColorBlendState    = &color_blend,
            .pDynamicState       = &dynamic_state,
            .layout              = m_pipeline_layout.get(),
        };
        const VkDevice device = device_context::instance().device();
        throw_if_vk_fail(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &create_info, nullptr, m_pipeline.put(device)),
                         "vkCreateGraphicsPipelines");
    }

    object_pool<simple_gpu_mesh, handle_mesh_asset>          m_meshes;
    object_pool<simple_gpu_texture, handle_bindless_texture> m_textures;
    VkShaderModule                                           m_vertex_shader{VK_NULL_HANDLE};
    VkShaderModule                                           m_fragment_shader{VK_NULL_HANDLE};
    vk_descriptor_set_layout                                 m_texture_set_layout;
    vk_descriptor_pool                                       m_descriptor_pool;
    vk_pipeline_layout                                       m_pipeline_layout;
    vk_pipeline                                              m_pipeline;
};
} // namespace graphics
