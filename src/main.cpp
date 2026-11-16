#include "app.hpp"
#include "gameplay/client_state.hpp"
#include "gameplay/game_state.hpp"
#include "graphics/terrain_mesh.hpp"
#include "graphics/terrain_render_manager.hpp"
#include "perf/capture.hpp"
#include "perf/timeline.hpp"
#include "utils/defer.hpp"

#include <cpptrace/cpptrace.hpp>
#include <cpptrace/formatting.hpp>
#include <cpptrace/from_current.hpp>
#include <cstdlib>


namespace {

auto print_current_exception_trace() noexcept -> void {
    try {
        const cpptrace::stacktrace trace = cpptrace::from_current_exception();
        if (!trace.empty()) {
            cpptrace::get_default_formatter().print(stderr, trace, false);
        } else {
            std::fputs("Stack trace unavailable.\n", stderr);
        }
    } catch (...) {
        // A crash reporter must not replace the original failure with one of its own. This also
        // covers deliberately stripped Release builds where symbol resolution may have little
        // information to work with.
        std::fputs("Stack trace resolution failed.\n", stderr);
    }
}

auto print_current_exception_message() noexcept -> void {
    try {
        throw;
    } catch (const std::exception& error) {
        std::fputs("RetroDrive failed: ", stderr);
        std::fputs(error.what(), stderr);
        std::fputc('\n', stderr);
    } catch (...) {
        std::fputs("RetroDrive failed with an unknown exception.\n", stderr);
    }
}

} // namespace

auto main(int argc, const char** argv) -> int {
    // Covers std::terminate(), including exceptions that escape a background worker. The outer
    // CPPTRACE_TRY/CATCH below additionally preserves the throw site for normally propagated
    // exceptions instead of reporting only this top-level handler.
    cpptrace::register_terminate_handler();

    if (std::getenv("RETRODRIVE_TERRAIN_MESH_BENCHMARK") != nullptr) {
        terrain_render::run_mesh_benchmark(0xC0FFEE1234ULL);
        return 0;
    }

    if (std::getenv("RETRODRIVE_PROFILE_TIMELINE_SELFCHECK") != nullptr) {
        run_perf_timeline_self_check();
        return 0;
    }

    if (std::getenv("RETRODRIVE_PROFILE_SELFCHECK") != nullptr) {
        run_perf_self_check();
        return 0;
    }

    // Debug hook, not a real launch mode: exercises client interest ownership and terrain_system's
    // generation/cache/open-space-sampling machinery (see terrain.hpp) and logs the results, then
    // exits before any window/renderer is touched so it works with no display. Temporary, for
    // verifying that machinery while it has no other caller yet -- see run_debug_self_check's doc
    // comment for exactly what it checks.
    const bool profile_terrain_check = std::getenv("RETRODRIVE_PROFILE_TERRAIN_SELFCHECK") != nullptr;
    if (std::getenv("RETRODRIVE_TERRAIN_SELFCHECK") != nullptr || profile_terrain_check) {
        if (profile_terrain_check && !start_perf_capture({.max_events_per_thread = terrain_system::k_chunk_size_in_cells == 16 ? 262144u : 65536u}))
            throw std::runtime_error("terrain self-check capture failed to start");
        run_client_state_self_check(0xC0FFEE1234ULL);
        terrain_system::run_debug_self_check(0xC0FFEE1234ULL);
        // build_terrain_mesh is pure CPU (no Vulkan calls), so this is just as safe to run with no
        // display -- see its own doc comment for why it is a separate self-check from the one
        // above rather than folded into it.
        terrain_render::run_debug_self_check(0xC0FFEE1234ULL);
        // Same reasoning again: terrain_render_manager's streaming/dependency-gate logic is pure
        // CPU data-plane code (chunk_id/world/should_render, no renderer), so it gets its own
        // display-free self-check too rather than being folded into either of the above.
        terrain_render::run_streaming_self_check(0xC0FFEE1234ULL);
        if (profile_terrain_check) {
            const auto result = stop_perf_capture();
            if (!result.success)
                throw std::runtime_error("terrain self-check capture could not be written");
            fmt::print("Terrain capture: {}\nAccumulated table: {}\nPer-thread table: {}\nDropped events: {}\n",
                       result.trace_path.string(),
                       result.table_path.string(),
                       result.thread_table_path.string(),
                       result.dropped_events);
        }
        return 0;
    }

    int exit_code = 0;
    CPPTRACE_TRY {
        application& app = application::initialize(argc, argv);

        defer defer1([] {
            application::shutdown();
        });


        app.run();
    }
    CPPTRACE_CATCH(...) {
        print_current_exception_message();
        print_current_exception_trace();
        exit_code = 1;
    }

    return exit_code;
}
