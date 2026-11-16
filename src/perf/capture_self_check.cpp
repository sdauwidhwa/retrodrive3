#include "core/thread_pool.hpp"
#include "log/log.hpp"
#include "perf/zone_marker.hpp"
#include "test_paths.hpp"

#include <condition_variable>
#include <future>

namespace {
using namespace std::chrono_literals;
auto require(bool condition, const char* message) -> void {
    if (!condition)
        throw std::runtime_error(message);
}
auto marked_child() -> void {
    perf_zone_cpu child("quote\" slash\\ newline\n tab\t control\x01");
    std::this_thread::sleep_for(100us);
}
auto unmarked_helper() -> void { marked_child(); }
auto same_path_worker() -> void {
    perf_zone_cpu zone("shared_path");
    std::this_thread::sleep_for(100us);
}
} // namespace

auto run_perf_self_check() -> void {
    require(!active_perf_capture_id(), "profiler should start disabled");
    require(!stop_perf_capture().was_running, "stopping inactive profiler changed state");
    require(!start_perf_capture({.max_events_per_thread = 0}), "zero capture capacity was accepted");
    const auto output = test_output_path("perf_selfcheck");
    set_perf_dump_directory(output);
    set_perf_thread_name("selfcheck main");
    {
        perf_zone_cpu disabled("disabled_before_capture");
    }
    std::vector<std::pair<const char*, perf_capture_result>> captures;
    require(start_perf_capture(), "capture start failed");
    const auto first_id = active_perf_capture_id();
    require(!start_perf_capture() && active_perf_capture_id() == first_id, "repeated start cleared an active capture");
    {
        perf_execution_scope frame(perf_execution_kind::frame);
        perf_zone_cpu        root("root", std::source_location::current(), {.lod = 3, .chunk_x = 1, .chunk_y = 2, .chunk_z = 3, .revision = 42});
        unmarked_helper();
        unmarked_helper();
        {
            perf_zone_cpu alias("alias_parent");
            unmarked_helper();
        }
        {
            perf_zone_cpu alias("alias_parent");
            unmarked_helper();
        }
        {
            std::jthread first(same_path_worker);
            std::jthread second(same_path_worker);
        }
        try {
            perf_execution_scope tick(perf_execution_kind::tick);
            perf_zone_cpu        throwing("throwing");
            throw std::runtime_error("test unwind");
        } catch (const std::runtime_error&) {
        }
        require(t_perf_context.kind == perf_execution_kind::frame, "exception unwind did not restore execution context");
        {
            perf_zone_cpu after("after_unwind");
        }
        std::promise<void> started;
        auto               started_future = started.get_future();
        std::promise<void> release;
        const auto         release_future = release.get_future().share();
        std::promise<void> finished;
        auto               finished_future = finished.get_future();
        thread_pool        workers{std::size_t{1}, 0, 0};
        workers.submit([&] {
            started.set_value();
            perf_zone_cpu waiting("test_gate_wait", std::source_location::current(), {}, zone_kind::cpu_wait);
            release_future.wait_for(2s);
        },
                       0,
                       "blocked_task");
        require(started_future.wait_for(5s) == std::future_status::ready, "worker did not start");
        workers.submit([&] {
            perf_zone_cpu child("task_child");
            finished.set_value();
        },
                       0,
                       "queued_task");
        std::this_thread::sleep_for(2ms);
        release.set_value();
        require(finished_future.wait_for(5s) == std::future_status::ready, "queued task did not run");
        workers.shutdown(); // export must retain buffers after a worker thread exits
        const auto now = std::chrono::steady_clock::now();
        record_perf_event({.name = "gpu:test", .start = now - 1us, .end = now, .kind = zone_kind::gpu, .context = t_perf_context}, first_id);
        record_perf_event({.name = "stale_gpu", .start = now - 1us, .end = now, .kind = zone_kind::gpu}, first_id + 1000);
    }
    captures.emplace_back("normal", stop_perf_capture());
    require(captures.back().second.success && captures.back().second.event_count >= 12 &&
                captures.back().second.dropped_events == 0,
            "normal capture incomplete");
    const auto normal_snapshot = latest_perf_capture_snapshot();
    require(normal_snapshot && normal_snapshot->capture_id == first_id &&
                normal_snapshot->event_count == captures.back().second.event_count && normal_snapshot->reports_written,
            "native snapshot was not published");
    const auto saved_thread_events = normal_snapshot->threads[0].events.size();
    require(!stop_perf_capture().was_running, "repeated stop wrote another capture");
    {
        perf_zone_cpu disabled("disabled_after_capture");
    }

    std::mutex                  gate_mutex;
    std::condition_variable_any gate;
    bool                        released = false;
    std::promise<void>          spanning_started;
    auto                        spanning_future = spanning_started.get_future();
    std::jthread                spanning([&](std::stop_token token) {
        set_perf_thread_name("spanning worker");
        perf_zone_cpu outer("spanning_worker");
        spanning_started.set_value();
        std::unique_lock lock(gate_mutex);
        gate.wait(lock, token, [&] { return released; });
    });
    require(spanning_future.wait_for(5s) == std::future_status::ready, "spanning worker did not start");
    require(start_perf_capture(), "boundary capture failed to start");
    captures.emplace_back("boundary_one", stop_perf_capture());
    require(captures.back().second.success && captures.back().second.event_count == 1,
            "global start/stop omitted a scope already running on another thread");
    require(start_perf_capture(), "restart failed while an old scope remained active");
    {
        perf_zone_cpu child("restart_main");
    }
    captures.emplace_back("boundary_two", stop_perf_capture());
    require(captures.back().second.success && captures.back().second.event_count == 2,
            "capture restart leaked old events or lost a spanning scope");
    require(normal_snapshot->capture_id == first_id && normal_snapshot->threads[0].events.size() == saved_thread_events,
            "native snapshot changed when producer buffers were reused");
    {
        std::scoped_lock lock(gate_mutex);
        released = true;
    }
    gate.notify_all();
    spanning.join();

    require(start_perf_capture({.max_events_per_thread = 4}), "bounded capture failed to start");
    {
        perf_zone_cpu parent("overflow_parent");
        for (int i = 0; i < 10; ++i) {
            perf_zone_cpu child("overflow_child");
        }
    }
    captures.emplace_back("overflow", stop_perf_capture());
    require(captures.back().second.success && captures.back().second.event_count == 4 &&
                captures.back().second.dropped_events == 7,
            "capture capacity or loss accounting failed");
    require(start_perf_capture(), "empty restart failed");
    captures.emplace_back("empty", stop_perf_capture());
    require(captures.back().second.success && captures.back().second.event_count == 0 &&
                captures.back().second.dropped_events == 0,
            "restart retained events or drops");

    {
        std::ofstream blocker(output / "not_a_directory", std::ios::trunc);
        blocker << "test";
    }
    set_perf_dump_directory(output / "not_a_directory/child");
    require(start_perf_capture(), "capture should defer file creation until stop");
    const auto failed_write = stop_perf_capture();
    require(failed_write.was_running && !failed_write.success && !active_perf_capture_id(),
            "write failure left the profiler running or reported success");
    const auto memory_only = latest_perf_capture_snapshot();
    require(memory_only && memory_only->capture_id == failed_write.capture_id && !memory_only->reports_written,
            "disk export failure prevented native snapshot inspection");
    set_perf_dump_directory(output);

    std::promise<void> producer_started;
    auto               producer_future = producer_started.get_future();
    std::jthread       producer([&](std::stop_token token) {
        set_perf_thread_name("stress worker");
        perf_zone_cpu outer("stress_worker");
        producer_started.set_value();
        while (!token.stop_requested()) {
            perf_zone_cpu inner("stress_child");
        }
    });
    require(producer_future.wait_for(5s) == std::future_status::ready, "stress worker did not start");
    for (int iteration = 0; iteration < 8; ++iteration) {
        require(start_perf_capture({.max_events_per_thread = 64}), "concurrent restart failed");
        std::this_thread::sleep_for(1ms);
        auto stopped = stop_perf_capture();
        require(stopped.success && stopped.event_count > 0 && stopped.event_count <= 64,
                "concurrent stop failed to freeze a bounded buffer");
    }
    producer.request_stop();
    producer.join();
    require(!active_perf_capture_id(), "profiler remained enabled after final stop");

    std::ofstream manifest(output / "manifest.csv", std::ios::trunc);
    manifest << "case,trace,table,thread_table,events,dropped\n";
    for (const auto& [name, capture] : captures)
        manifest << fmt::format("{},\"{}\",\"{}\",\"{}\",{},{}\n", name, capture.trace_path.generic_string(), capture.table_path.generic_string(), capture.thread_table_path.generic_string(), capture.event_count, capture.dropped_events);
    manifest.close();
    require(manifest.good(), "profiler test manifest could not be written");
    log_info("profiler self-check: global start/stop, nesting, contexts, queues, thread exit, boundary clipping, restart, overflow, and concurrent capture passed");
}
