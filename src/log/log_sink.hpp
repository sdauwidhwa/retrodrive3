#pragma once

#include <cstdio>
#include <filesystem>
#include "log/log_item.hpp"

// Owns the calling thread's log file handle — one instance per thread, lazily constructed on
// first use via instance(). Every write (see write_line) flushes immediately: a log line must
// survive a process crash moments later, so it can never sit in a buffer waiting to be flushed
// on some later call that might not come.
class log_sink {
public:
    static auto instance() noexcept -> log_sink&;

    // Writes `bytes` followed by a newline and flushes immediately. A no-op if this thread's file
    // failed to open — a logging failure must never become a new failure, so this never throws
    // and never retries loudly.
    auto write_line(log_level level, log_domain domain, std::string_view message) noexcept -> void;

    log_sink(const log_sink&)                    = delete;
    auto operator=(const log_sink&) -> log_sink& = delete;

private:
    log_sink() noexcept;
    ~log_sink();

    std::FILE* m_p_file{nullptr};
};

// Sets the directory log_sink's per-thread files open into. As with set_perf_dump_directory, call
// this once during single-threaded startup before any other thread could plausibly log — no
// synchronization guards it beyond that ordering. Defaults to a "logs" directory under the
// current working directory if never called.
auto set_log_directory(std::filesystem::path directory) noexcept -> void;
