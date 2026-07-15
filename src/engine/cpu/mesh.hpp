#pragma once

#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float4.hpp>
#include <optional>
#include <vector>

class cpu_mesh_index {
};


class cpu_mesh_vert {
    // TODO: implement this
    // also help me think of any more channels possible.
    // different mesh could have different data
    // vert and index are separated
    // there are morphs based on same index and topology uses different vertex data.

    std::optional<std::vector<glm::vec4>> color;
    std::optional<std::vector<glm::vec3>> pos;
    std::optional<std::vector<glm::vec2>> tex;
    std::optional<std::vector<glm::vec4>> norm;


    struct vert_handle {
        cpu_mesh_vert* p_parent;
        size_t         vert_index;

        auto ref_color() -> glm::vec4 {
            // debug build: throws when mesh does not have that channel
            // release build: does not check
            return p_parent->color.value()[vert_index];
        };
    };
};

class cpu_mesh {
};