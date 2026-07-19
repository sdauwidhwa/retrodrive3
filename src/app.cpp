#include "app.hpp"
#include "engine/graphics/renderer.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>
#include <glm/gtc/quaternion.hpp>

namespace {

using smoke_clock = std::chrono::steady_clock;

auto create_smoke_scene(renderer& engine, render_scene& scene) -> void {
    const glm::vec4 white{1.0f, 1.0f, 1.0f, 1.0f};
    const auto      vertex = [white](float x, float y, float z, float nx, float ny, float nz, float u, float v) -> primary_meshing_simple_vertex {
        return {.position = {x, y, z}, .normal = {nx, ny, nz}, .texcoord = {u, v}, .color = white};
    };

    const std::array<primary_meshing_simple_vertex, 24> vertices{
        vertex(-0.5f, -0.5f, 0.5f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f),
        vertex(0.5f, -0.5f, 0.5f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f),
        vertex(0.5f, 0.5f, 0.5f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f),
        vertex(-0.5f, 0.5f, 0.5f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f),
        vertex(0.5f, -0.5f, -0.5f, 0.0f, 0.0f, -1.0f, 0.0f, 1.0f),
        vertex(-0.5f, -0.5f, -0.5f, 0.0f, 0.0f, -1.0f, 1.0f, 1.0f),
        vertex(-0.5f, 0.5f, -0.5f, 0.0f, 0.0f, -1.0f, 1.0f, 0.0f),
        vertex(0.5f, 0.5f, -0.5f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f),
        vertex(-0.5f, -0.5f, -0.5f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f),
        vertex(-0.5f, -0.5f, 0.5f, -1.0f, 0.0f, 0.0f, 1.0f, 1.0f),
        vertex(-0.5f, 0.5f, 0.5f, -1.0f, 0.0f, 0.0f, 1.0f, 0.0f),
        vertex(-0.5f, 0.5f, -0.5f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f),
        vertex(0.5f, -0.5f, 0.5f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f),
        vertex(0.5f, -0.5f, -0.5f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f),
        vertex(0.5f, 0.5f, -0.5f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f),
        vertex(0.5f, 0.5f, 0.5f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f),
        vertex(-0.5f, 0.5f, 0.5f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f),
        vertex(0.5f, 0.5f, 0.5f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f),
        vertex(0.5f, 0.5f, -0.5f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f),
        vertex(-0.5f, 0.5f, -0.5f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f),
        vertex(-0.5f, -0.5f, -0.5f, 0.0f, -1.0f, 0.0f, 0.0f, 1.0f),
        vertex(0.5f, -0.5f, -0.5f, 0.0f, -1.0f, 0.0f, 1.0f, 1.0f),
        vertex(0.5f, -0.5f, 0.5f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f),
        vertex(-0.5f, -0.5f, 0.5f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f),
    };
    const std::array<std::uint32_t, 36> indices{
        0,  1,  2,  0,  2,  3,
        4,  5,  6,  4,  6,  7,
        8,  9,  10, 8,  10, 11,
        12, 13, 14, 12, 14, 15,
        16, 17, 18, 16, 18, 19,
        20, 21, 22, 20, 22, 23,
    };

    constexpr std::uint32_t texture_size{64};
    std::array<std::byte, texture_size * texture_size * 4> pixels{};
    for (std::uint32_t y = 0; y < texture_size; ++y) {
        for (std::uint32_t x = 0; x < texture_size; ++x) {
            const bool          wz_primary = ((x / 8u) + (y / 8u)) % 2u == 0u;
            const std::uint8_t  red        = wz_primary ? 238u : 24u;
            const std::uint8_t  green      = wz_primary ? 244u : 68u;
            const std::uint8_t  blue       = wz_primary ? 214u : 138u;
            const std::uint32_t offset     = (y * texture_size + x) * 4u;
            pixels[offset + 0]             = std::byte{static_cast<unsigned char>(red)};
            pixels[offset + 1]             = std::byte{static_cast<unsigned char>(green)};
            pixels[offset + 2]             = std::byte{static_cast<unsigned char>(blue)};
            pixels[offset + 3]             = std::byte{static_cast<unsigned char>(255u)};
        }
    }

    const handle_mesh_asset       mesh    = engine.upload_primary_mesh_blocking(vertices, indices);
    const handle_bindless_texture texture = engine.upload_primary_texture_blocking(
        texture_size,
        texture_size,
        std::span<const std::byte>{pixels.data(), pixels.size()});

    scene.clear();
    const std::array<glm::vec4, 7> colors{
        glm::vec4{1.00f, 0.92f, 0.72f, 1.0f},
        glm::vec4{0.78f, 1.00f, 0.86f, 1.0f},
        glm::vec4{0.82f, 0.88f, 1.00f, 1.0f},
        glm::vec4{1.00f, 0.78f, 0.72f, 1.0f},
        glm::vec4{0.88f, 0.82f, 1.00f, 1.0f},
        glm::vec4{0.72f, 0.96f, 1.00f, 1.0f},
        glm::vec4{1.00f, 1.00f, 1.00f, 1.0f},
    };
    for (const glm::vec4& color : colors) {
        rendered_object_primary object;
        object.simple_mesh.mesh                  = mesh;
        object.simple_mesh.mesh_state            = render_asset_state::ready;
        object.simple_pbr.base_color_texture.handle = texture;
        object.simple_pbr.base_color_texture.state  = render_asset_state::ready;
        object.simple_pbr.base_color_factor      = color;
        object.simple_pbr.metallic_factor        = 0.0f;
        object.simple_pbr.roughness_factor       = 0.58f;
        scene.create_primary(object);
    }
}

auto update_smoke_scene(render_scene& scene, smoke_clock::time_point start_time) -> void {
    const auto elapsed = std::chrono::duration<float>(smoke_clock::now() - start_time).count();
    auto       objects = scene.primary_objects();
    for (std::size_t index = 0; index < objects.size(); ++index) {
        auto&       object = objects[index];
        const float i      = static_cast<float>(index);
        const float lane   = static_cast<float>(index % 4u) - 1.5f;
        const float row    = static_cast<float>(index / 4u) - 0.45f;

        object.local_to_world.translation = {
            lane * 1.45f,
            row * 1.65f + std::sin(elapsed * 1.35f + i) * 0.16f,
            std::sin(elapsed * 0.75f + i * 0.7f) * 0.75f,
        };
        object.local_to_world.rotation =
            glm::angleAxis(elapsed * (0.72f + i * 0.08f) + i, glm::vec3{0.0f, 1.0f, 0.0f}) *
            glm::angleAxis(elapsed * (0.45f + i * 0.05f), glm::vec3{1.0f, 0.0f, 0.0f});
        object.local_to_world.scale = glm::vec3{0.72f};
    }
}

auto smoke_world_to_clip(VkExtent2D extent) -> glm::mat4 {
    const float aspect = extent.height == 0 ? 1.0f : static_cast<float>(extent.width) / static_cast<float>(extent.height);
    glm::mat4   projection = glm::perspective(1.0471975512f, aspect, 0.1f, 100.0f);
    projection[1][1] *= -1.0f;

    const glm::mat4 view = glm::lookAt(glm::vec3{0.0f, 0.6f, 6.2f}, glm::vec3{0.0f, 0.0f, 0.0f}, glm::vec3{0.0f, 1.0f, 0.0f});
    return projection * view;
}

} // namespace

static application singleton_instace;

auto application::instance() -> application& {
    return singleton_instace;
}

void application::run() {
    renderer engine;
    engine.initialize(1280, 720, "RetroDrive - Smoke Test");

    render_scene scene;
    create_smoke_scene(engine, scene);
    const auto start_time = smoke_clock::now();

    while (!engine.wz_should_close()) {
        engine.poll_events();
        update_smoke_scene(scene, start_time);

        const render_submit_desc submit{
            .p_scene       = &scene,
            .lighting      = {.ambient_radiance = {0.06f, 0.07f, 0.08f, 1.0f},
                              .directional_light_direction = {-0.35f, -0.8f, -0.45f, 0.0f},
                              .directional_light_radiance = {1.15f, 1.08f, 0.96f, 0.0f}},
            .world_to_clip = smoke_world_to_clip(engine.extent()),
        };
        engine.render_submit(submit);
    }

    engine.wait_idle();
}
