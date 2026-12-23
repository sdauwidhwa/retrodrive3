#if RETRODRIVE_CLIENT
#include "app.hpp"
#endif
#include "exception.hpp"
#include "gameplay/game_content.hpp"
#include "log/log.hpp"
#include "log/log_sink.hpp"
#include "perf/zone_marker.hpp"
#include "runtime/headless.hpp"
#include "utils/defer.hpp"

#include <cpptrace/cpptrace.hpp>
#include <cpptrace/formatting.hpp>
#include <cpptrace/from_current.hpp>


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
    } catch (const engine_exception& error) {
        log_fatal("{} {}", error.what(), error.detail());
        std::fprintf(stderr, "RetroDrive failed: %s", error.what());
        if (!error.detail().empty())
            std::fprintf(stderr, " (%.*s)", static_cast<int>(error.detail().size()), error.detail().data());
        std::fputc('\n', stderr);
    } catch (const std::exception& error) {
        log_fatal("{}", error.what());
        std::fputs("RetroDrive failed: ", stderr);
        std::fputs(error.what(), stderr);
        std::fputc('\n', stderr);
    } catch (...) {
        log_fatal("RetroDrive failed with an unknown exception");
        std::fputs("RetroDrive failed with an unknown exception.\n", stderr);
    }
}

} // namespace

auto main(int argc, const char** argv) -> int {
    // Covers std::terminate(), including exceptions that escape a background worker. The outer
    // CPPTRACE_TRY/CATCH below additionally preserves the throw site for normally propagated
    // exceptions instead of reporting only this top-level handler.
    cpptrace::register_terminate_handler();

    int exit_code = 0;
    CPPTRACE_TRY {
        auto  configuration = parse_launch_arguments(argc, argv);
        defer finish_capture([] { stop_and_log_perf_capture(); });
        if (configuration.mode != launch_mode::help && configuration.mode != launch_mode::build_id) {
            configuration.paths.fill_default();
            const auto&     logs = configuration.paths.logs.front();
            std::error_code ignored;
            std::filesystem::create_directories(logs, ignored);
            set_log_directory(logs);
            set_perf_dump_directory(logs);
            set_perf_thread_name("main");
            if (configuration.options.perf_capture && !start_perf_capture())
                log_info("profiling start failed");
            log_info("RetroDrive starting up (logs/perf directory: {})", logs.string());
            set_game_data_directories(configuration.paths.data);
        }
        perf_zone_cpu runtime_zone("runtime");
        if (const auto result = run_shared_launch(configuration)) {
            exit_code = *result;
        } else {
#if RETRODRIVE_CLIENT
            application& app = application::initialize(std::move(configuration));
            defer        shutdown([] {
                perf_zone_cpu zone("application:shutdown");
                application::shutdown();
            });
            app.run();
#else
            throw engine_exception(engine_error_code::application_client_unavailable, "menu presentation is excluded from this build; use --help or a headless launch mode");
#endif
        }
    }
    CPPTRACE_CATCH(...) {
        print_current_exception_message();
        print_current_exception_trace();
        exit_code = 1;
    }

    return exit_code;
}
