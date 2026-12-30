#pragma once

#include "core/task_group.hpp"
#include "core/thread_pool.hpp"
#include "gameplay/tree.hpp"
#include "graphics/render_common.hpp"

#include <array>
#include <glm/ext/vector_double3.hpp>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>

namespace graphics {

class renderer;
class render_scene;

// Trees near the camera (docs/natural_resources.md#trees), one merged mesh per block of tree cells, placed
// and built in runtime jobs. Drawing is soft interest: a block shows when its runtime job finishes,
// and nothing here reaches the simulation. A block rebuilt for felled trees keeps showing its old
// mesh until the new one is uploaded.
class tree_render_manager {
public:
    auto update(renderer& engine, render_scene& scene, thread_pool& workers, uint64_t seed, glm::dvec3 camera, std::shared_ptr<const std::set<tree_id>> felled) -> void;
    auto close(renderer& engine, render_scene& scene) noexcept -> void;

private:
    using block_id = std::array<int64_t, 3>;
    enum class block_phase : uint8_t { building,
                                       uploading,
                                       shown,
                                       empty };
    struct block_entry {
        block_phase                    phase{block_phase::building};
        async_upload_ticket            ticket;
        handle_mesh_asset              mesh;
        handle_rendered_object_primary render;
    };
    struct built_block {
        block_id                                 block{};
        async_upload_ticket                      ticket;
        bool                                     wz_empty{};
        std::shared_ptr<const std::set<tree_id>> felled; // As built.
    };

    auto release(renderer& engine, render_scene& scene, block_entry& entry) noexcept -> void;
    auto submit(renderer& engine, thread_pool& workers, uint64_t seed, block_id block, double distance) -> bool;

    std::map<block_id, block_entry>            m_blocks;
    std::vector<block_id>                      m_queue;   // Nearest last.
    std::set<block_id>                         m_rebuild; // Built blocks whose felled trees changed.
    std::shared_ptr<const std::set<tree_id>>   m_felled = std::make_shared<const std::set<tree_id>>();
    std::optional<glm::dvec3>                  m_scan_center;
    size_t                                     m_in_flight{};
    std::optional<handle_primary_pbr_material> m_material;
    std::mutex                                 m_built_mutex;
    std::vector<built_block>                   m_built; // Guarded by m_built_mutex.
    task_group                                 m_jobs;
};

} // namespace graphics
