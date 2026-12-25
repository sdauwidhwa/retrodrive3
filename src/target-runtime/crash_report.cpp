#include "crash_report.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cpptrace/cpptrace.hpp>
#include <cpptrace/formatting.hpp>
#include <cpptrace/from_current.hpp>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <exception>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <execinfo.h>
#include <fcntl.h>
#include <ucontext.h>
#include <unistd.h>
#endif

namespace {
std::string_view  g_build_id;
std::atomic<bool> g_wz_reported{false};
#ifdef _WIN32
std::array<wchar_t, 32768> g_report_path{};
HANDLE                     g_report_file = INVALID_HANDLE_VALUE;
#else
std::array<char, CPPTRACE_PATH_MAX + 1> g_report_path{};
int                                     g_report_file = -1;
alignas(16) std::array<std::byte, 64 * 1024> g_signal_stack{};
#endif

// From here on, what signal handlers call allocates nothing, takes no locks and avoids stdio.
auto write_report(std::string_view text) noexcept -> void {
#ifdef _WIN32
    DWORD written = 0;
    if (HANDLE error = GetStdHandle(STD_ERROR_HANDLE); error && error != INVALID_HANDLE_VALUE)
        WriteFile(error, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    if (g_report_file == INVALID_HANDLE_VALUE && g_report_path[0])
        g_report_file = CreateFileW(g_report_path.data(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_report_file != INVALID_HANDLE_VALUE)
        WriteFile(g_report_file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
#else
    (void)!::write(STDERR_FILENO, text.data(), text.size());
    if (g_report_file < 0 && g_report_path[0])
        g_report_file = ::open(g_report_path.data(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (g_report_file >= 0)
        (void)!::write(g_report_file, text.data(), text.size());
#endif
}
auto write_hex(std::uint64_t value) noexcept -> void {
    std::array<char, 18> text{};
    size_t               start = text.size();
    do {
        text[--start]   = "0123456789abcdef"[value & 15];
        value         >>= 4;
    } while (value != 0);
    text[--start] = 'x';
    text[--start] = '0';
    write_report({text.data() + start, text.size() - start});
}
auto write_header(std::string_view reason) noexcept -> void {
    write_report("RetroDrive crash report: ");
    write_report(reason);
    write_report("\nbuild ");
    write_report(g_build_id);
    write_report("\n");
}
// The faulting instruction itself, unlike the frames, which are return addresses.
auto write_location(std::string_view prefix, std::string_view object_path, std::uint64_t address) noexcept -> void {
    const auto separator = object_path.find_last_of("/\\");
    const auto name      = separator == std::string_view::npos ? object_path : object_path.substr(separator + 1);
    write_report(prefix);
    write_report(name.empty() ? "?" : name);
    write_report(" ");
    write_hex(address);
    write_report("\n");
}
auto write_frame(std::string_view object_path, std::uint64_t address) noexcept -> void { write_location("  ", object_path, address); }
auto write_object_trace(const cpptrace::object_trace& trace) noexcept -> void {
    for (const auto& frame : trace.frames)
        write_frame(frame.object_path, frame.object_address);
}
auto write_current_stack(size_t skip) noexcept -> void {
    try {
        write_object_trace(cpptrace::generate_object_trace(skip + 1));
    } catch (...) {
        write_report("  stack unavailable\n");
    }
}

[[noreturn]] auto on_terminate() noexcept -> void {
    g_wz_reported = true;
    write_header("std::terminate");
    if (const auto exception = std::current_exception()) {
        try {
            std::rethrow_exception(exception);
        } catch (const std::exception& error) {
            write_report("exception: ");
            write_report(error.what());
            write_report("\n");
        } catch (...) {
            write_report("exception of unknown type\n");
        }
    }
    write_current_stack(1);
    std::abort();
}

#ifdef _WIN32
auto WINAPI on_unhandled_exception(EXCEPTION_POINTERS* exception) -> LONG {
    g_wz_reported = true;
    write_header("unhandled exception");
    write_report("code ");
    write_hex(exception->ExceptionRecord->ExceptionCode);
    write_report("\n");
    try {
        const cpptrace::raw_trace fault{{reinterpret_cast<cpptrace::frame_ptr>(exception->ExceptionRecord->ExceptionAddress)}};
        const auto                objects = fault.resolve_object_trace();
        write_location("fault ", objects.frames.at(0).object_path, objects.frames.at(0).object_address);
    } catch (...) {
    }
    write_current_stack(0);
    return EXCEPTION_EXECUTE_HANDLER;
}
auto on_abort(int) -> void {
    if (g_wz_reported.exchange(true))
        return;
    write_header("abort");
    write_current_stack(0);
}
#else
auto signal_name(int signal) noexcept -> std::string_view {
    switch (signal) {
    case SIGSEGV:
        return "SIGSEGV, invalid memory access";
    case SIGBUS:
        return "SIGBUS, invalid memory access";
    case SIGILL:
        return "SIGILL, illegal instruction";
    case SIGFPE:
        return "SIGFPE, arithmetic error";
    case SIGABRT:
        return "SIGABRT, abort";
    default:
        return "signal";
    }
}
// backtrace was warmed up at installation, so it no longer loads libgcc_s or allocates here.
auto on_signal(int signal, siginfo_t*, void* p_context) -> void {
    if (!g_wz_reported.exchange(true)) {
        write_header(signal_name(signal));
        if (signal != SIGABRT) {
            cpptrace::safe_object_frame fault;
            cpptrace::get_safe_object_frame(static_cast<cpptrace::frame_ptr>(static_cast<ucontext_t*>(p_context)->uc_mcontext.gregs[REG_RIP]), &fault);
            write_location("fault ", fault.object_path, fault.address_relative_to_object_start);
        }
        std::array<void*, 128> v_frames{};
        const int              count = backtrace(v_frames.data(), static_cast<int>(v_frames.size()));
        for (int index = 0; index < count; ++index) {
            cpptrace::safe_object_frame frame;
            cpptrace::get_safe_object_frame(reinterpret_cast<cpptrace::frame_ptr>(v_frames[index]), &frame);
            write_frame(frame.object_path, frame.address_relative_to_object_start);
        }
    }
    ::signal(signal, SIG_DFL);
    ::raise(signal);
}
#endif
} // namespace

auto install_crash_handlers(std::string_view build_id) -> void {
    g_build_id = build_id;
    std::set_terminate(on_terminate);
#ifdef _WIN32
    SetUnhandledExceptionFilter(on_unhandled_exception);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    std::signal(SIGABRT, on_abort);
    ULONG guarantee = 64 * 1024;
    SetThreadStackGuarantee(&guarantee);
#else
    std::array<void*, 1> v_warm_up{};
    backtrace(v_warm_up.data(), 1);
    cpptrace::safe_object_frame frame;
    cpptrace::get_safe_object_frame(reinterpret_cast<cpptrace::frame_ptr>(v_warm_up[0]), &frame);
    const stack_t stack{.ss_sp = g_signal_stack.data(), .ss_flags = 0, .ss_size = g_signal_stack.size()};
    sigaltstack(&stack, nullptr);
    struct sigaction action{};
    action.sa_sigaction = on_signal;
    action.sa_flags     = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    sigemptyset(&action.sa_mask);
    for (const int signal : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT})
        sigaction(signal, &action, nullptr);
#endif
}

auto set_crash_report_file(const std::filesystem::path& path) -> void {
    const auto& native = path.native();
    if (native.size() >= g_report_path.size())
        return;
    std::ranges::copy(native, g_report_path.begin());
    g_report_path[native.size()] = 0;
}

auto report_current_exception() noexcept -> void {
    write_header("exception");
    try {
        write_object_trace(cpptrace::raw_trace_from_current_exception().resolve_object_trace());
    } catch (...) {
        write_report("  stack unavailable\n");
    }
    // Where debug information gives source lines, as on a developer's machine, the frames are named
    // here too. Without it, names come from exported symbols only and mislead.
    try {
        const auto& trace = cpptrace::from_current_exception();
        if (std::ranges::any_of(trace.frames, [](const auto& frame) { return frame.line.value_or(0) != 0; }))
            cpptrace::get_default_formatter().print(stderr, trace, false);
    } catch (...) {
    }
}
