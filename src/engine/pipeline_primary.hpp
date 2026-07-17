#pragma once

#include "engine/pipeline_primary/mesh_simple.hpp"
#include "engine/pipeline_primary/shading_simple_pbr.hpp"
#include "engine/render_common.hpp"

#include <cstdint>

enum class primary_meshing_kind : std::uint8_t {
    simple,
    skinned,
};

enum class primary_shading_kind : std::uint8_t {
    simple_pbr,
};

struct rendered_object_primary {
    transform                  local_to_world;
    primary_meshing_kind       meshing{primary_meshing_kind::simple};
    primary_shading_kind       shading{primary_shading_kind::simple_pbr};
    primary_meshing_simple     simple_mesh;
    primary_shading_simple_pbr simple_pbr;
    bool                       wz_visible{true};
};
