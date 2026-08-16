#pragma once
#include "pch.hpp"
#include <cstdint>
#include <future>



namespace rtd::terrain_system {

using grid_cell_density_t = uint8_t;

constexpr size_t chunk_size_in_cells     = 32;
constexpr double leaf_grid_size_in_meter = 0.25;



struct chunk_pos {
    int64_t x, y, z;

    auto operator+(const chunk_pos) const& -> chunk_pos;
    auto get_childs() -> std::array<chunk_pos, 8>;
    auto get_parent() -> chunk_pos;
};




struct chunk_pos_hasher {
    auto operator()(const chunk_pos& pos);
};


struct lod15_meta_list_junction {
};

struct lod15_meta_list_links {
    // contains all links, including those crossing chunk borders
    // but not all links, some junction pairs don't spawn a link
    // randomness by hash of junctions
};

// 27x lod15_meta_list_junction -> lod15_meta_list_links
// 27x lod15_meta_list_junction + 27x lod15_meta_list_links -> LOD15



struct chunk {
    std::atomic_int request_counter;
    bool            wz_empty;

    std::vector<grid_cell_density_t> density;
};

// a dimension (like overworld, nether, end in Minecraft)
class world {
public:
    auto request(const chunk_pos& pos, int blocking) -> std::future<void>;
    void release(const chunk_pos& pos, int blocking);
    auto get(const chunk_pos& pos) -> chunk*;



private:
    std::unordered_map<chunk_pos, chunk, chunk_pos_hasher> chunks[16];
};
}
