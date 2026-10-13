#include "app.hpp"
#include "gameplay/game_state.hpp"
#include "graphics/terrain_mesh.hpp"
#include "graphics/terrain_render_manager.hpp"
#include "utils/defer.hpp"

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

    // Debug hook, not a real launch mode: exercises terrain_system's coarse-chunk cache/
    // propagation/open-space-sampling machinery (see game_state.hpp) and logs the results, then
    // exits before any window/renderer is touched so it works with no display. Temporary, for
    // verifying that machinery while it has no other caller yet -- see run_debug_self_check's doc
    // comment for exactly what it checks.
    if (std::getenv("RETRODRIVE_TERRAIN_SELFCHECK") != nullptr) {
        terrain_system::run_debug_self_check(0xC0FFEE1234ULL);
        // build_terrain_mesh is pure CPU (no Vulkan calls), so this is just as safe to run with no
        // display -- see its own doc comment for why it is a separate self-check from the one
        // above rather than folded into it.
        terrain_render::run_debug_self_check(0xC0FFEE1234ULL);
        // Same reasoning again: terrain_render_manager's streaming/dependency-gate logic is pure
        // CPU data-plane code (chunk_id/world/should_render, no renderer), so it gets its own
        // display-free self-check too rather than being folded into either of the above.
        terrain_render::run_streaming_self_check(0xC0FFEE1234ULL);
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
