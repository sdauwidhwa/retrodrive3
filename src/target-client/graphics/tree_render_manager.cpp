#include "graphics/tree_render_manager.hpp"

#include "gameplay/tree.hpp"
#include "graphics/asset_manager.hpp"
#include "graphics/render_scene.hpp"
#include "graphics/renderer.hpp"
#include "perf/zone_marker.hpp"

namespace graphics {

namespace {

constexpr double k_block          = 4 * k_tree_cell;
constexpr double k_drawn_distance = 2 * 8.0 * (1 << k_tree_far_lod); // Cubic, like terrain LOD bands.
constexpr double k_kept_distance  = k_drawn_distance + k_block;
constexpr double k_rescan         = k_tree_cell;
constexpr size_t k_max_in_flight  = 16;
constexpr int    k_sides          = 6;

auto block_origin(const std::array<int64_t, 3>& block) -> glm::dvec3 {
    return glm::dvec3{static_cast<double>(block[0]), static_cast<double>(block[1]), static_cast<double>(block[2])} * k_block;
}

auto cubic_distance(const std::array<int64_t, 3>& block, glm::dvec3 point) -> double {
    const auto low = block_origin(block);
    const auto d   = glm::abs(point - glm::clamp(point, low, low + k_block));
    return std::max({d.x, d.y, d.z});
}

auto upload_priority(double distance) -> int32_t { return -static_cast<int32_t>(std::clamp(distance, 0.0, 1e9)); }

auto tint_of(glm::vec3 color) -> std::array<uint8_t, 4> {
    const auto channel = [](float value) { return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f)); };
    return {channel(color.r), channel(color.g), channel(color.b), 255};
}

struct tree_mesh {
    std::vector<primary_meshing_simple_vertex> vertices;
    std::vector<uint32_t>                      indices;

    auto vertex(glm::vec3 position, glm::vec3 normal, glm::vec3 tangent, std::array<uint8_t, 4> tint) -> uint32_t {
        vertices.push_back({
            .position   = position,
            .normal     = normal,
            .tangent    = {tangent, 1},
            .tint_rgba8 = tint
        });
        return static_cast<uint32_t>(vertices.size() - 1);
    }

    // A surface of revolution through rings of (height along up, radius), from the bottom; a ring
    // of zero radius is a single point. Normals are smooth around and along the profile. A bottom
    // ring with a radius gets a flat cap if asked.
    auto lathe(glm::vec3 base, glm::vec3 up, glm::vec3 side, std::span<const std::pair<float, float>> rings, float turn, glm::vec3 color, bool wz_cap) -> void {
        const auto across = glm::cross(up, side);
        const auto tint   = tint_of(color);
        const auto radial = [&](int k) {
            const float angle = turn + glm::two_pi<float>() * static_cast<float>(k) / k_sides;
            return side * std::cos(angle) + across * std::sin(angle);
        };
        std::vector<uint32_t> first(rings.size());
        for (size_t ring = 0; ring < rings.size(); ++ring) {
            const auto& below  = rings[ring ? ring - 1 : ring];
            const auto& above  = rings[std::min(ring + 1, rings.size() - 1)];
            const float rise   = above.first - below.first;
            const float shrink = below.second - above.second;
            const auto  center = base + up * rings[ring].first;
            first[ring]        = static_cast<uint32_t>(vertices.size());
            if (rings[ring].second <= 0) {
                vertex(center, ring ? up : -up, side, tint);
                continue;
            }
            for (int k = 0; k < k_sides; ++k)
                vertex(center + radial(k) * rings[ring].second, glm::normalize(radial(k) * rise + up * shrink), glm::cross(up, radial(k)), tint);
        }
        const auto at = [&](size_t ring, int k) { return rings[ring].second <= 0 ? first[ring] : first[ring] + static_cast<uint32_t>(k % k_sides); };
        for (size_t ring = 0; ring + 1 < rings.size(); ++ring)
            for (int k = 0; k < k_sides; ++k) {
                const auto a = at(ring, k), b = at(ring, k + 1), c = at(ring + 1, k), d = at(ring + 1, k + 1);
                if (rings[ring].second > 0)
                    indices.insert(indices.end(), {a, b, d});
                if (rings[ring + 1].second > 0)
                    indices.insert(indices.end(), {a, d, c});
            }
        if (wz_cap && rings.front().second > 0) {
            const auto cap = static_cast<uint32_t>(vertices.size());
            for (int k = 0; k < k_sides; ++k)
                vertex(base + up * rings.front().first + radial(k) * rings.front().second, -up, side, tint);
            for (int k = 1; k + 1 < k_sides; ++k)
                indices.insert(indices.end(), {cap, cap + static_cast<uint32_t>(k) + 1, cap + static_cast<uint32_t>(k)});
        }
    }

    auto add(const tree& value, glm::dvec3 origin) -> void {
        const auto&      species = tree_species_of(value.species);
        const auto       up      = glm::normalize(value.up);
        const auto       side    = glm::normalize(glm::cross(up, std::abs(up.x) < 0.9f ? glm::vec3{1, 0, 0} : glm::vec3{0, 1, 0}));
        const auto       base    = glm::vec3{value.base - origin};
        const float      height  = value.height;
        const float      crown   = static_cast<float>(species.canopy_base) * height;
        const float      radius  = tree_canopy_radius(value);
        const float      turn    = static_cast<float>(value.id.index) * 2.39996f;
        const float      shade   = 0.9f + 0.2f * static_cast<float>((value.id.index * 37u) % 11u) / 10.0f;
        const std::array trunk{
            std::pair{0.0f,                            value.trunk_radius       },
            std::pair{crown + 0.3f * (height - crown), value.trunk_radius * 0.7f}
        };
        lathe(base, up, side, trunk, turn, species.trunk_color * shade, false);
        if (species.canopy == tree_canopy_shape::cone) {
            const std::array rings{
                std::pair{crown,  radius},
                std::pair{height, 0.0f  }
            };
            lathe(base, up, side, rings, turn, species.canopy_color * shade, true);
        } else {
            const float      span = height - crown;
            const std::array rings{
                std::pair{crown,                0.0f          },
                std::pair{crown + 0.25f * span, radius        },
                std::pair{crown + 0.7f * span,  0.85f * radius},
                std::pair{height,               0.0f          }
            };
            lathe(base, up, side, rings, turn, species.canopy_color * shade, false);
        }
    }
};

auto block_of(tree_id id) -> std::array<int64_t, 3> {
    const auto block = glm::floor((tree_cell_origin(id.cell) + k_tree_cell / 2) / k_block);
    return {static_cast<int64_t>(block.x), static_cast<int64_t>(block.y), static_cast<int64_t>(block.z)};
}

auto build_block(uint64_t seed, const std::array<int64_t, 3>& block, const std::set<tree_id>& felled) -> tree_mesh {
    perf_zone_cpu    zone("trees:block_mesh");
    const glm::dvec3 origin = block_origin(block);
    tree_mesh        mesh;
    const auto       first = tree_cell_of(origin + k_tree_cell / 2);
    for (int64_t z = 0; z < 4; ++z)
        for (int64_t y = 0; y < 4; ++y)
            for (int64_t x = 0; x < 4; ++x)
                for (const auto& value : trees_in_cell(seed, {first.x + x, first.y + y, first.z + z}))
                    if (!felled.contains(value.id))
                        mesh.add(value, origin);
    return mesh;
}
}

auto tree_render_manager::update(renderer& engine, render_scene& scene, thread_pool& workers, uint64_t seed, glm::dvec3 camera, std::shared_ptr<const std::set<tree_id>> felled) -> void {
    perf_zone_cpu zone("trees:update");
    if (!m_material)
        m_material = asset_manager(engine).upload_solid_material({1.0f, 1.0f, 1.0f, 1.0f}, 0.0f, 0.85f);
    if (felled && felled != m_felled) {
        std::vector<tree_id> changed;
        std::ranges::set_symmetric_difference(*felled, *m_felled, std::back_inserter(changed));
        for (const auto id : changed)
            if (const auto block = block_of(id); m_blocks.contains(block))
                m_rebuild.insert(block);
        m_felled = std::move(felled);
    }

    if (!m_scan_center || glm::distance(*m_scan_center, camera) > k_rescan) {
        m_scan_center = camera;
        for (auto it = m_blocks.begin(); it != m_blocks.end();) {
            if (cubic_distance(it->first, camera) <= k_kept_distance) {
                ++it;
                continue;
            }
            release(engine, scene, it->second);
            it = m_blocks.erase(it);
        }
        const auto                               low = glm::floor((camera - k_drawn_distance) / k_block), high = glm::floor((camera + k_drawn_distance) / k_block);
        std::vector<std::pair<double, block_id>> wanted;
        for (double z = low.z; z <= high.z; ++z)
            for (double y = low.y; y <= high.y; ++y)
                for (double x = low.x; x <= high.x; ++x) {
                    const block_id block{static_cast<int64_t>(x), static_cast<int64_t>(y), static_cast<int64_t>(z)};
                    if (const double distance = cubic_distance(block, camera); distance <= k_drawn_distance && !m_blocks.contains(block))
                        wanted.push_back({distance, block});
                }
        std::ranges::sort(wanted, std::greater{});
        m_queue.clear();
        for (const auto& [distance, block] : wanted)
            m_queue.push_back(block);
    }

    std::vector<built_block> built;
    {
        std::scoped_lock lock(m_built_mutex);
        built.swap(m_built);
    }
    for (const auto& result : built) {
        --m_in_flight;
        const auto found = m_blocks.find(result.block);
        if (found == m_blocks.end() || found->second.phase != block_phase::building) {
            if (result.ticket)
                engine.cancel_primary_mesh_upload(result.ticket);
            continue;
        }
        if (result.felled != m_felled)
            m_rebuild.insert(result.block);
        if (result.wz_empty) {
            release(engine, scene, found->second);
            found->second.phase = block_phase::empty;
        } else if (!result.ticket) {
            release(engine, scene, found->second);
            m_blocks.erase(found);
            m_queue.push_back(result.block);
        } else {
            found->second.phase  = block_phase::uploading;
            found->second.ticket = result.ticket;
        }
    }

    for (auto it = m_blocks.begin(); it != m_blocks.end();) {
        auto& entry = it->second;
        if (entry.phase != block_phase::uploading) {
            ++it;
            continue;
        }
        const auto state = engine.poll_primary_mesh_upload(entry.ticket).state;
        if (state == render_asset_state::queued || state == render_asset_state::uploading) {
            ++it;
            continue;
        }
        const auto upload = engine.take_primary_mesh_upload_result(entry.ticket);
        entry.ticket      = {};
        release(engine, scene, entry);
        if (upload.state != render_asset_state::ready || !upload.mesh) {
            if (upload.mesh)
                engine.destroy_primary_mesh(upload.mesh);
            m_queue.push_back(it->first);
            it = m_blocks.erase(it);
            continue;
        }
        entry.mesh   = upload.mesh;
        entry.render = scene.create_primary({
            .world_anchor    = block_origin(it->first),
            .local_to_anchor = glm::mat4{1.0f},
            .meshing         = primary_meshing_kind::simple,
            .shading         = primary_shading_kind::simple_pbr,
            .simple_mesh     = {.mesh = upload.mesh, .mesh_state = render_asset_state::ready},
            .simple_pbr      = {.material = {.handle = *m_material, .state = render_asset_state::ready}},
        });
        entry.phase  = block_phase::shown;
        ++it;
    }

    for (auto it = m_rebuild.begin(); m_in_flight < k_max_in_flight && it != m_rebuild.end();) {
        const auto found = m_blocks.find(*it);
        if (found == m_blocks.end()) {
            it = m_rebuild.erase(it);
            continue;
        }
        if (found->second.phase != block_phase::shown && found->second.phase != block_phase::empty) {
            ++it;
            continue;
        }
        const auto phase    = found->second.phase;
        found->second.phase = block_phase::building;
        if (!submit(engine, workers, seed, *it, cubic_distance(*it, camera))) {
            found->second.phase = phase;
            break;
        }
        it = m_rebuild.erase(it);
    }
    while (m_in_flight < k_max_in_flight && !m_queue.empty()) {
        const auto block = m_queue.back();
        m_queue.pop_back();
        const double distance = cubic_distance(block, camera);
        if (m_blocks.contains(block) || distance > k_drawn_distance)
            continue;
        m_blocks[block] = {};
        if (!submit(engine, workers, seed, block, distance)) {
            m_blocks.erase(block);
            break;
        }
    }
}

auto tree_render_manager::submit(renderer& engine, thread_pool& workers, uint64_t seed, block_id block, double distance) -> bool {
    ++m_in_flight;
    const bool wz_submitted = m_jobs.submit(workers, [this, &engine, seed, block, felled = m_felled, priority = upload_priority(distance)] {
            auto        mesh = build_block(seed, block, *felled);
            built_block result{.block = block, .wz_empty = mesh.vertices.empty(), .felled = felled};
            if (!result.wz_empty)
                result.ticket = engine.queue_primary_mesh_upload(std::move(mesh.vertices), std::move(mesh.indices), {}, priority);
            std::scoped_lock lock(m_built_mutex);
            m_built.push_back(result); }, 14, "trees:block_task");
    if (!wz_submitted)
        --m_in_flight;
    return wz_submitted;
}

auto tree_render_manager::release(renderer& engine, render_scene& scene, block_entry& entry) noexcept -> void {
    if (entry.ticket)
        engine.cancel_primary_mesh_upload(entry.ticket);
    if (auto* p_object = scene.get(entry.render)) {
        p_object->wz_visible = false;
        scene.destroy(entry.render);
    }
    if (entry.mesh)
        engine.destroy_primary_mesh(entry.mesh);
    entry = {};
}

auto tree_render_manager::close(renderer& engine, render_scene& scene) noexcept -> void {
    m_jobs.cancel_and_wait();
    for (const auto& result : m_built)
        if (result.ticket)
            engine.cancel_primary_mesh_upload(result.ticket);
    m_built.clear();
    for (auto& [block, entry] : m_blocks)
        release(engine, scene, entry);
    m_blocks.clear();
    m_queue.clear();
    m_rebuild.clear();
    m_felled = std::make_shared<const std::set<tree_id>>();
    m_scan_center.reset();
    m_in_flight = 0;
}

} // namespace graphics
