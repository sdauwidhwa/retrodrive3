#include "core/thread_pool.hpp"
#include "graphics/cpu/mesh.hpp"
#include "graphics/terrain_mesh.hpp"
#include "perf/capture.hpp"

#include <fmt/format.h>
#include <fstream>
#include <future>

namespace terrain_render {

auto run_mesh_benchmark(uint64_t seed) -> void {
    // Reference addresses describe 32-cell regions. Smaller chunks tile exactly the same world
    // regions at the same LOD/cell spacing, rather than benchmarking a smaller volume.
    constexpr std::array reference_ids{
        terrain_system::chunk_id{.lod = 11, .z = 2048,   .y = 4096,   .x = -8192 },
        terrain_system::chunk_id{.lod = 12, .z = -8192,  .y = 8192,   .x = -12288},
        terrain_system::chunk_id{.lod = 13, .z = 24576,  .y = 16384,  .x = -16384},
        terrain_system::chunk_id{.lod = 14, .z = -32768, .y = -32768, .x = -32768}
    };
    struct region {
        int                             lod;
        bool                            mixed{};
        std::vector<terrain_mesh_input> chunks;
    };
    constexpr int       ratio = 32 / static_cast<int>(terrain_system::k_chunk_size_in_cells);
    std::vector<region> regions;
    for (const auto reference : reference_ids) {
        region value{.lod = reference.lod};
        for (int z = 0; z < ratio; ++z)
            for (int y = 0; y < ratio; ++y)
                for (int x = 0; x < ratio; ++x) {
                    const int64_t                  span = int64_t{1} << reference.lod;
                    const terrain_system::chunk_id id{.lod = reference.lod, .z = reference.z * ratio + z * span, .y = reference.y * ratio + y * span, .x = reference.x * ratio + x * span};
                    value.chunks.push_back({.self_id = id, .self = terrain_system::generate_terrain_chunk(seed, id, {}, 0)});
                }
        regions.push_back(std::move(value));
    }
    auto transition    = regions.back();
    transition.mixed   = true;
    const auto minimum = transition.chunks.front().self_id;
    for (auto& input : transition.chunks) {
        const auto                   origin = terrain_system::chunk_origin_in_meters(input.self_id);
        const auto                   span   = terrain_system::chunk_span_in_meters(input.self_id.lod);
        terrain_system::chunk_id_set claimed;
        for (int axes = 1; axes <= 3; ++axes)
            for (int z = -1; z <= 0; ++z)
                for (int y = -1; y <= 0; ++y)
                    for (int x = -1; x <= 0; ++x) {
                        if ((x != 0) + (y != 0) + (z != 0) != axes ||
                            (x && input.self_id.x != minimum.x) || (y && input.self_id.y != minimum.y) || (z && input.self_id.z != minimum.z))
                            continue;
                        const glm::dvec3 probe    = origin + glm::dvec3{x ? -1.0 : span * 0.5, y ? -1.0 : span * 0.5, z ? -1.0 : span * 0.5};
                        const auto       neighbor = terrain_system::locate(probe, 15).id;
                        if (!claimed.insert(neighbor).second)
                            continue;
                        input.boundary_neighbors.push_back({
                            .id                = neighbor,
                            .snapshot          = terrain_system::generate_terrain_chunk(seed, neighbor, {},
                                         0),
                            .contact_direction = {static_cast<int8_t>(x), static_cast<int8_t>(y), static_cast<int8_t>(z)}
                        });
                    }
    }
    regions.push_back(std::move(transition));

    set_perf_thread_name("mesh_benchmark");
    set_perf_dump_directory("terrain_mesh_benchmark");
    if (!start_perf_capture())
        throw std::runtime_error("mesh benchmark capture failed to start");
    std::ofstream table("terrain_mesh_regions.csv");
    const char*   columns = "algorithm,chunk_cells,lod,mixed,chunks,vertices,triangles,region_mean_ms,chunk_mean_ms,chunk_max_ms\n";
    table << columns;
    fmt::print("Fixed world regions, matched cell spacing; generation/uploads excluded.\n{}", columns);
    std::vector<terrain_mesh_input> parallel_inputs;
    std::vector<size_t>             expected_counts;
    for (const auto algorithm : {terrain_mesh_algorithm::cubic, terrain_mesh_algorithm::smooth}) {
        for (const auto& region : regions) {
            constexpr int repeats = 5;
            double        total = 0, maximum = 0;
            size_t        vertices = 0, triangles = 0;
            for (int run = 0; run < repeats; ++run) {
                size_t run_vertices = 0, run_triangles = 0;
                for (const auto& input : region.chunks) {
                    const auto   begin    = std::chrono::steady_clock::now();
                    const auto   mesh     = build_terrain_mesh(input, input.self_id.lod, algorithm);
                    const double elapsed  = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
                    total                += elapsed;
                    maximum               = std::max(maximum, elapsed);
                    run_vertices         += mesh.vertices().vertex_count();
                    run_triangles        += mesh.indices().primitive_count();
                    if (run == 0 && algorithm == terrain_mesh_algorithm::smooth) {
                        parallel_inputs.push_back(input);
                        expected_counts.push_back(mesh.indices().primitive_count());
                    }
                }
                if (run && (vertices != run_vertices || triangles != run_triangles))
                    throw std::runtime_error("mesh benchmark produced inconsistent geometry counts");
                vertices  = run_vertices;
                triangles = run_triangles;
            }
            const auto row = fmt::format("{},{},{},{},{},{},{},{:.6f},{:.6f},{:.6f}\n", algorithm == terrain_mesh_algorithm::cubic ? "cubic" : "smooth", terrain_system::k_chunk_size_in_cells, region.lod, region.mixed ? 1 : 0, region.chunks.size(), vertices, triangles, total / repeats, total / (repeats * region.chunks.size()), maximum);
            table << row;
            fmt::print("{}", row);
        }
    }
    table.close();
    if (!table.good())
        throw std::runtime_error("mesh benchmark table could not be written");
    fmt::print("Parallel smooth meshing, 64 reference regions.\nworkers,tasks,wall_ms,triangles\n");
    for (const size_t worker_count : {size_t{1}, size_t{4}, std::max(size_t{4}, std::min(size_t{32}, static_cast<size_t>(std::thread::hardware_concurrency())))}) {
        thread_pool                      workers(worker_count);
        std::vector<std::future<size_t>> results;
        const size_t                     task_count = 64 * ratio * ratio * ratio;
        const auto                       begin      = std::chrono::steady_clock::now();
        for (size_t task = 0; task < task_count; ++task) {
            auto result = std::make_shared<std::promise<size_t>>();
            results.push_back(result->get_future());
            workers.submit([&, task, result] {
                try {
                    const auto& input = parallel_inputs[task % parallel_inputs.size()];
                    const auto  mesh  = build_terrain_mesh(input, input.self_id.lod, terrain_mesh_algorithm::smooth);
                    result->set_value(mesh.indices().primitive_count());
                } catch (...) {
                    result->set_exception(std::current_exception());
                }
            },
                           0,
                           "benchmark:parallel_mesh");
        }
        size_t triangles = 0, expected = 0;
        for (size_t task = 0; task < results.size(); ++task) {
            triangles += results[task].get();
            expected  += expected_counts[task % expected_counts.size()];
        }
        const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        workers.shutdown();
        if (triangles != expected)
            throw std::runtime_error("parallel mesh benchmark differs from serial geometry counts");
        fmt::print("{},{},{:.3f},{}\n", worker_count, results.size(), elapsed, triangles);
    }
    const auto result = stop_perf_capture();
    if (!result.success || result.dropped_events)
        throw std::runtime_error("mesh benchmark capture was incomplete");
    fmt::print("Stage breakdown: {}\n", result.table_path.string());
}

} // namespace terrain_render
