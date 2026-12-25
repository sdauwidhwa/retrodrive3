#include "target-runtime/crash_report.hpp"
#include <cpptrace/from_current.hpp>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fmt/format.h>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

// Runs itself once per kind of failure and checks the report each child leaves behind.
namespace {
int failures{};

auto check(bool ok, std::string_view what) -> void {
    if (ok)
        return;
    ++failures;
    fmt::print("FAILED: {}\n", what);
}

[[gnu::noinline]] auto fail(std::string_view kind) -> void {
    if (kind == "access") {
        volatile int* p_nowhere = nullptr;
        *p_nowhere              = 1;
    } else if (kind == "abort")
        std::abort();
    else if (kind == "terminate")
        std::terminate();
    else if (kind == "exception")
        throw std::runtime_error("thrown on purpose");
}

auto run_child(std::string_view kind) -> int {
    CPPTRACE_TRY {
        fail(kind);
    }
    CPPTRACE_CATCH(...) {
        report_current_exception();
        return 1;
    }
    return 0;
}
} // namespace

auto main(int argc, char** argv) -> int {
    if (argc == 4 && std::string_view(argv[1]) == "child") {
        install_crash_handlers("test-build");
        set_crash_report_file(argv[3]);
        return run_child(argv[2]);
    }
    const auto directory = std::filesystem::temp_directory_path() / "retrodrive_crash_report_test";
    std::filesystem::create_directories(directory);
    const auto executable = std::filesystem::path(argv[0]).filename().replace_extension().string();
    for (const std::string_view kind : {"access", "abort", "terminate", "exception"}) {
        const auto report = directory / fmt::format("{}.txt", kind);
        std::filesystem::remove(report);
#ifdef _WIN32
        // cmd.exe strips one outer pair of quotes.
        const auto command = fmt::format("\"\"{}\" child {} \"{}\" 2>NUL\"", argv[0], kind, report.string());
#else
        const auto command = fmt::format("\"{}\" child {} \"{}\" 2>/dev/null", argv[0], kind, report.string());
#endif
        const int         status = std::system(command.c_str());
        std::ifstream     file(report);
        const std::string text{std::istreambuf_iterator<char>(file), {}};
        check(status != 0, fmt::format("{} ends the process with a failure", kind));
        check(text.contains("RetroDrive crash report: ") && text.contains("build test-build\n"), fmt::format("{} writes a report header", kind));
        check(text.contains(fmt::format("  {}", executable)), fmt::format("{} names frames in the test executable", kind));
        if (failures)
            fmt::print("{} report:\n{}\n", kind, text);
    }
    std::filesystem::remove_all(directory);
    if (failures == 0)
        fmt::print("crash_report: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
