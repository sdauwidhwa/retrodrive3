#pragma once

#include "engine/graphics/pipeline_primary/mesh_simple.hpp"

#include <cstdint>
#include <filesystem>
#include <vector>

#include <glm/ext/vector_float3.hpp>
#include <glm/gtc/quaternion.hpp>

struct cpu_gltf_node_transform {
    glm::vec3 translation{0.0f, 0.0f, 0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

struct cpu_gltf_material {
    std::filesystem::path base_color_image;
};

struct cpu_gltf_primitive {
    std::vector<primary_meshing_simple_vertex> vertices;
    std::vector<std::uint32_t>                 indices;
    int                                        material{-1};
    cpu_gltf_node_transform                    node_transform;
};

struct cpu_gltf_scene {
    std::filesystem::path           directory;
    std::vector<cpu_gltf_material>  materials;
    std::vector<cpu_gltf_primitive> primitives;
};

auto load_gltf_scene(const std::filesystem::path& manifest_path) -> cpu_gltf_scene;
