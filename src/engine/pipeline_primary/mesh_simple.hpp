#pragma once

#include "engine/render_common.hpp"

struct primary_meshing_simple {
    handle_mesh_asset   mesh;
    render_asset_state  mesh_state{render_asset_state::missing};
    async_upload_ticket mesh_upload;
};
