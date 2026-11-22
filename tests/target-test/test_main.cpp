#include "gameplay/terrain.hpp"
#include "log/log_sink.hpp"
#include "perf/capture.hpp"
#include "runtime/headless.hpp"
#include "test_paths.hpp"
#if RETRODRIVE_CLIENT
#include "gameplay/client_state.hpp"
#include "graphics/terrain_mesh.hpp"
#include "graphics/terrain_render_manager.hpp"
#include "perf/timeline.hpp"
#endif
#include <cstdlib>
#include <fmt/format.h>

auto run_session_self_check() -> void;
auto run_launch_self_check() -> void;
auto run_network_self_check() -> void;
auto run_vessel_self_check() -> void;
auto run_terrain_checkpoint_self_check() -> void;

auto main(int argc, const char** argv) -> int {
    try {
        if (argc > 1 && (std::string_view{argv[1]} == "--build-id" || std::string_view{argv[1]} == "--headless-simulate" || std::string_view{argv[1]} == "--help")) {
            auto configuration = parse_launch_arguments(argc, argv);
            if (const auto result = run_shared_launch(configuration))
                return *result;
        }
        const std::string_view   mode = argc > 1 ? argv[1] : "--session";
        std::vector<const char*> path_arguments{argv[0]};
        for (int i = 2; i < argc; ++i) {
            if (std::string_view{argv[i]} == "--output-directory") {
                if (++i >= argc)
                    throw std::invalid_argument("--output-directory requires a path");
                test_output_root = argv[i];
            } else
                path_arguments.push_back(argv[i]);
        }
        auto configuration = parse_launch_arguments(static_cast<int>(path_arguments.size()), path_arguments.data());
        if (configuration.mode != launch_mode::menu)
            throw std::invalid_argument("test mode accepts path options only");
        configuration.paths.fill_default();
        set_log_directory(configuration.paths.logs.front());
        test_output_root = std::filesystem::absolute(test_output_root);
        std::filesystem::create_directories(test_output_root);
#if RETRODRIVE_CLIENT
        if (mode == "--vessel-presentation") {
            run_vessel_presentation_self_check(configuration.paths.assets.front());
            return 0;
        }
        if (mode == "--mesh-benchmark" || std::getenv("RETRODRIVE_TERRAIN_MESH_BENCHMARK")) {
            terrain_render::run_mesh_benchmark(0xC0FFEE1234ULL);
            return 0;
        }
        if (mode == "--timeline" || std::getenv("RETRODRIVE_PROFILE_TIMELINE_SELFCHECK")) {
            run_perf_timeline_self_check();
            return 0;
        }
#endif
        if (mode == "--profiler" || std::getenv("RETRODRIVE_PROFILE_SELFCHECK")) {
            run_perf_self_check();
            return 0;
        }
        const bool profile = std::getenv("RETRODRIVE_PROFILE_TERRAIN_SELFCHECK") != nullptr;
        if (mode == "--terrain" || profile || std::getenv("RETRODRIVE_TERRAIN_SELFCHECK")) {
            set_perf_dump_directory(test_output_path("terrain_capture"));
            if (profile && !start_perf_capture({.max_events_per_thread = 65536u}))
                throw std::runtime_error("terrain capture failed to start");
#if RETRODRIVE_CLIENT
            run_client_state_self_check(0xC0FFEE1234ULL);
#endif
            terrain_system::run_debug_self_check(0xC0FFEE1234ULL);
#if RETRODRIVE_CLIENT
            terrain_render::run_debug_self_check(0xC0FFEE1234ULL);
            terrain_render::run_streaming_self_check(0xC0FFEE1234ULL);
#endif
            if (profile) {
                const auto result = stop_perf_capture();
                if (!result.success)
                    throw std::runtime_error("terrain capture failed to write");
                fmt::print("Terrain capture: {}\nAccumulated table: {}\nPer-thread table: {}\nDropped events: {}\n", result.trace_path.string(), result.table_path.string(), result.thread_table_path.string(), result.dropped_events);
            }
            return 0;
        }
        if (mode == "--launch") {
            run_launch_self_check();
            return 0;
        }
        if (mode == "--network") {
            run_network_self_check();
            return 0;
        }
        if (mode == "--vessels") {
            run_vessel_self_check();
            return 0;
        }
        if (mode == "--terrain-checkpoint") {
            run_terrain_checkpoint_self_check();
            return 0;
        }
        if (mode == "--session") {
            run_session_self_check();
            return 0;
        }
        throw std::invalid_argument("unknown test mode");
    } catch (const std::exception& error) {
        fmt::print(stderr, "RetroDrive test failed: {}\n", error.what());
        return 1;
    }
}
