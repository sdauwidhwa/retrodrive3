#include "perf/capture.hpp"
#include "core/thread_index.hpp"
#include "log/log.hpp"
#include "utils/platform_specific.hpp"

#include <atomic>
#include <map>
#include <mutex>
#include <tuple>
#include <unordered_set>

namespace {
std::atomic<std::uint64_t> g_active_capture{0};
std::atomic<std::int64_t>  g_capture_start_ns{0};
std::atomic<std::size_t>   g_event_capacity{16384};
std::atomic<std::uint64_t> g_allocation_failures{0};
thread_local const char*   t_thread_name = "thread";

auto clock_ns(perf_clock::time_point time) noexcept -> std::int64_t {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
}
auto capture_start() noexcept -> perf_clock::time_point {
    return perf_clock::time_point{std::chrono::nanoseconds{g_capture_start_ns.load(std::memory_order_relaxed)}};
}
auto execution_name(perf_execution_kind kind) noexcept -> const char* {
    switch (kind) {
    case perf_execution_kind::frame:
        return "frame";
    case perf_execution_kind::tick:
        return "tick";
    case perf_execution_kind::async_task:
        return "async_task";
    default:
        return "other";
    }
}
auto kind_name(zone_kind kind) noexcept -> const char* {
    switch (kind) {
    case zone_kind::cpu_wait:
        return "wait";
    case zone_kind::gpu:
        return "gpu";
    case zone_kind::task_queue:
        return "task_queue";
    default:
        return "cpu";
    }
}
auto write_json_string(std::ostream& stream, std::string_view value) -> void {
    constexpr char hex[] = "0123456789abcdef";
    stream.put('"');
    for (const unsigned char character : value) {
        if (character == '"' || character == '\\') {
            stream.put('\\');
            stream.put(static_cast<char>(character));
        } else if (character < 0x20) {
            stream << "\\u00" << hex[character >> 4] << hex[character & 0xf];
        } else {
            stream.put(static_cast<char>(character));
        }
    }
    stream.put('"');
}
auto write_csv_string(std::ostream& stream, std::string_view value) -> void {
    stream.put('"');
    for (const char character : value) {
        if (character == '"')
            stream.put('"');
        stream.put(character);
    }
    stream.put('"');
}
} // namespace

namespace perf_detail {
struct thread_capture {
    struct path_node {
        std::uint32_t        parent{};
        const char*          name{};
        std::source_location location{};
    };
    struct active_scope {
        std::uint64_t id{};
        zone_event    event;
        std::uint32_t recorded_event{};
    };
    using path_key = std::tuple<std::uint32_t, std::string_view, std::string_view, std::uint_least32_t, std::uint_least32_t>;

    std::mutex                        mutex;
    const std::uint32_t               thread_id{this_thread_index()};
    const char*                       name{t_thread_name};
    const char*                       report_name{t_thread_name};
    std::vector<active_scope>         active;
    std::vector<zone_event>           events;
    std::vector<path_node>            nodes;
    std::map<path_key, std::uint32_t> paths;
    std::uint64_t                     next_scope{1};
    std::uint64_t                     session_id{};
    std::uint64_t                     dropped{};
    std::size_t                       capacity{};
    perf_clock::time_point            start{};

    // Caller holds this buffer's mutex. Event ids are 1-based; zero means absent/dropped.
    auto append(zone_event event, std::uint32_t parent_node = 0) -> std::uint32_t {
        if (events.size() >= capacity) {
            ++dropped;
            return 0;
        }
        const path_key key{parent_node, event.name ? event.name : "", event.location.file_name(), event.location.line(), event.location.column()};
        auto           found = paths.find(key);
        if (found == paths.end()) {
            const auto id = static_cast<std::uint32_t>(nodes.size() + 1);
            nodes.push_back({parent_node, event.name, event.location});
            found = paths.emplace(key, id).first;
        }
        event.path_node     = found->second;
        event.clipped_start = event.start < start;
        event.start         = std::max(event.start, start);
        events.push_back(event);
        return static_cast<std::uint32_t>(events.size());
    }

    auto record_active(active_scope& scope, std::uint32_t parent_event) noexcept -> void {
        try {
            auto event             = scope.event;
            event.parent_event     = parent_event;
            const auto parent_node = parent_event ? events[parent_event - 1].path_node : 0;
            scope.recorded_event   = append(event, parent_node);
        } catch (...) {
            ++dropped;
            scope.recorded_event = 0;
        }
    }

    // Adopt every already-active marked scope when a new global capture starts. Only copies of
    // scope data are shared with the controller; no pointer into a live RAII object is exposed.
    auto synchronize(std::uint64_t id) noexcept -> void {
        if (!id || session_id == id)
            return;
        session_id = id;
        start      = capture_start();
        capacity   = g_event_capacity.load(std::memory_order_relaxed);
        dropped    = 0;
        events.clear();
        nodes.clear();
        paths.clear();
        std::uint32_t parent = 0;
        for (auto& scope : active) {
            record_active(scope, parent);
            parent = scope.recorded_event;
        }
    }
};
} // namespace perf_detail

namespace {
struct capture_session {
    std::uint64_t                                             id{};
    perf_clock::time_point                                    start;
    std::filesystem::path                                     base_path;
    std::vector<std::shared_ptr<perf_detail::thread_capture>> threads;
};
struct capture_controller {
    std::mutex                                              mutex;
    std::filesystem::path                                   directory{"perf"};
    std::uint64_t                                           next_id{1};
    std::vector<std::weak_ptr<perf_detail::thread_capture>> registry;
    std::unique_ptr<capture_session>                        session;
    std::shared_ptr<const perf_capture_snapshot>            latest;
};
auto controller() -> capture_controller& {
    static capture_controller instance;
    return instance;
}
auto thread_buffer() -> const std::shared_ptr<perf_detail::thread_capture>& {
    thread_local const auto buffer = [] {
        auto result = std::make_shared<perf_detail::thread_capture>();
        result->active.reserve(32);
        auto&            state = controller();
        std::scoped_lock lock(state.mutex);
        state.registry.push_back(result);
        if (state.session)
            state.session->threads.push_back(result);
        return result;
    }();
    return buffer;
}

struct accumulated_row {
    std::uint32_t                     thread{};
    zone_kind                         kind{};
    perf_execution_kind               execution{};
    std::string                       path;
    std::string                       identity;
    std::unordered_set<std::uint32_t> threads;
    std::source_location              location{};
    std::uint64_t                     calls{};
    std::uint64_t                     clipped{};
    std::int64_t                      self_ns{};
    std::int64_t                      total_ns{};
    std::int64_t                      max_ns{};
    std::unordered_set<std::uint64_t> units;
    bool                              truncated{};
};

auto write_reports(capture_session& session, perf_clock::time_point stop, perf_capture_result& result) -> void {
    result.trace_path         = session.base_path;
    result.trace_path        += ".json";
    result.table_path         = session.base_path;
    result.table_path        += ".csv";
    result.thread_table_path  = session.base_path;
    result.thread_table_path += ".threads.csv";
    if (session.base_path.has_parent_path())
        std::filesystem::create_directories(session.base_path.parent_path());
    std::ofstream trace(result.trace_path, std::ios::binary | std::ios::trunc);
    std::ofstream table(result.table_path, std::ios::binary | std::ios::trunc);
    std::ofstream thread_table(result.thread_table_path, std::ios::binary | std::ios::trunc);
    if (!trace || !table || !thread_table)
        return;
    trace << R"({"traceEvents":[)";
    bool                         first    = true;
    const auto                   separate = [&] { if (!first) trace << ','; first = false; };
    std::vector<accumulated_row> rows;
    std::uint64_t                clipped_count = 0;
    for (const auto& buffer : session.threads) {
        const auto& thread     = *buffer;
        result.dropped_events += thread.dropped;
        for (const int pid : {0, 1, 2}) {
            separate();
            trace << fmt::format(R"({{"ph":"M","name":"thread_name","pid":{},"tid":{},"args":{{"name":)", pid, thread.thread_id);
            write_json_string(trace, fmt::format("{} {}{}", thread.report_name, thread.thread_id, pid == 1 ? " GPU" : pid == 2 ? " task queue"
                                                                                                                               : ""));
            trace << "}}";
        }
        std::vector<std::string> paths(thread.nodes.size());
        std::vector<std::string> identities(thread.nodes.size());
        for (std::size_t i = 0; i < thread.nodes.size(); ++i) {
            const auto& node             = thread.nodes[i];
            paths[i]                     = node.parent ? paths[node.parent - 1] + " / " : "";
            paths[i]                    += node.name ? node.name : "";
            const std::string_view name  = node.name ? node.name : "";
            const std::string_view file  = node.location.file_name();
            identities[i]                = node.parent ? identities[node.parent - 1] : "";
            // Include every ancestor's source site: identical labels on different paths must
            // stay distinct when accumulating across threads. Length prefixes avoid ambiguity.
            identities[i]               += fmt::format("{}:{}:{}:{}:{}:{};", file.size(), file, node.location.line(), node.location.column(), name.size(), name);
        }
        std::vector<std::int64_t> child_ns(thread.events.size(), 0);
        for (const auto& event : thread.events) {
            if (event.start >= stop)
                continue;
            if (event.parent_event)
                child_ns[event.parent_event - 1] += std::max<std::int64_t>(
                    0,
                    std::chrono::duration_cast<std::chrono::nanoseconds>(event.end - event.start).count());
        }
        using row_key = std::tuple<std::uint32_t, zone_kind, perf_execution_kind>;
        std::map<row_key, std::size_t> row_indices;
        for (std::size_t i = 0; i < thread.events.size(); ++i) {
            const auto& event = thread.events[i];
            if (event.start >= stop)
                continue;
            ++result.event_count;
            const bool clipped         = event.clipped_start || event.clipped_end;
            clipped_count             += clipped;
            const auto   duration      = std::chrono::duration_cast<std::chrono::nanoseconds>(event.end - event.start).count();
            const auto   self          = std::max<std::int64_t>(0, duration - child_ns[i]);
            const double timestamp_us  = std::chrono::duration<double, std::micro>(event.start - session.start).count();
            const double duration_us   = static_cast<double>(duration) / 1000.0;
            separate();
            trace << R"({"name":)";
            write_json_string(trace, event.name ? event.name : "");
            const int pid = event.kind == zone_kind::gpu ? 1 : event.kind == zone_kind::task_queue ? 2
                                                                                                   : 0;
            if (event.kind == zone_kind::task_queue) {
                trace << fmt::format(R"(,"cat":"task_queue","ph":"b","id":{},"pid":{},"tid":{},"ts":{:.3f})",
                                     event.attributes.task_id,
                                     pid,
                                     thread.thread_id,
                                     timestamp_us);
            } else {
                trace << fmt::format(R"(,"cat":"{}","ph":"X","pid":{},"tid":{},"ts":{:.3f},"dur":{:.3f})",
                                     kind_name(event.kind),
                                     pid,
                                     thread.thread_id,
                                     timestamp_us,
                                     duration_us);
            }
            trace << R"(,"args":{"file":)";
            write_json_string(trace, event.location.file_name());
            trace << R"(,"function":)";
            write_json_string(trace, event.location.function_name());
            trace << R"(,"path":)";
            write_json_string(trace, paths[event.path_node - 1]);
            trace << fmt::format(
                R"(,"line":{},"column":{},"scope_id":{},"parent_scope_id":{},"self_us":{:.3f},"execution":"{}","unit_id":{},"frame_id":{},"tick_id":{},"origin_kind":"{}","origin_unit_id":{},"clipped_start":{},"clipped_end":{},"truncated":{},"lod":{},"chunk_x":{},"chunk_y":{},"chunk_z":{},"revision":{},"task_id":{},"submit_thread":{},"priority":{}}}}})",
                event.location.line(),
                event.location.column(),
                i + 1,
                event.parent_event,
                static_cast<double>(self) / 1000.0,
                execution_name(event.context.kind),
                event.context.unit_id,
                event.context.frame_id,
                event.context.tick_id,
                execution_name(event.context.origin_kind),
                event.context.origin_unit_id,
                event.clipped_start,
                event.clipped_end,
                thread.dropped != 0,
                event.attributes.lod,
                event.attributes.chunk_x,
                event.attributes.chunk_y,
                event.attributes.chunk_z,
                event.attributes.revision,
                event.attributes.task_id,
                event.attributes.submit_thread,
                event.attributes.priority);
            if (event.kind == zone_kind::task_queue) {
                separate();
                trace << R"({"name":)";
                write_json_string(trace, event.name ? event.name : "");
                trace << fmt::format(R"(,"cat":"task_queue","ph":"e","id":{},"pid":2,"tid":{},"ts":{:.3f}}})",
                                     event.attributes.task_id,
                                     thread.thread_id,
                                     timestamp_us + duration_us);
                // Causality is separate from the synchronous marked stack on either thread.
                separate();
                trace << fmt::format(R"({{"name":"task","cat":"task_flow","ph":"s","id":{},"pid":0,"tid":{},"ts":{:.3f}}})",
                                     event.attributes.task_id,
                                     event.attributes.submit_thread,
                                     timestamp_us);
                separate();
                trace << fmt::format(R"({{"name":"task","cat":"task_flow","ph":"f","bp":"e","id":{},"pid":0,"tid":{},"ts":{:.3f}}})",
                                     event.attributes.task_id,
                                     thread.thread_id,
                                     timestamp_us + duration_us);
            }
            const row_key key{event.path_node, event.kind, event.context.kind};
            auto [found, inserted] = row_indices.try_emplace(key, rows.size());
            if (inserted) {
                accumulated_row row;
                row.thread    = thread.thread_id;
                row.kind      = event.kind;
                row.execution = event.context.kind;
                row.path      = paths[event.path_node - 1];
                row.identity  = identities[event.path_node - 1];
                row.threads.insert(thread.thread_id);
                row.location  = event.location;
                row.truncated = thread.dropped != 0;
                rows.push_back(std::move(row));
            }
            auto& row = rows[found->second];
            ++row.calls;
            row.clipped  += clipped;
            row.self_ns  += self;
            row.total_ns += duration;
            row.max_ns    = std::max(row.max_ns, duration);
            if (event.context.unit_id)
                row.units.insert(event.context.unit_id);
        }
    }
    const auto allocation_failures  = g_allocation_failures.load(std::memory_order_relaxed);
    result.dropped_events          += allocation_failures;
    trace << fmt::format(R"(],"capture":{{"id":{},"duration_us":{:.3f},"thread_count":{},"event_count":{},"dropped_events":{},"allocation_failures":{},"clipped_events":{},"gpu_alignment":"approximate readback alignment"}}}})",
                         session.id,
                         std::chrono::duration<double, std::micro>(stop - session.start).count(),
                         session.threads.size(),
                         result.event_count,
                         result.dropped_events,
                         allocation_failures,
                         clipped_count);
    const auto write_table = [&](std::ostream& output, std::vector<accumulated_row>& values, bool combined) {
        std::sort(values.begin(), values.end(), [](const auto& a, const auto& b) { return a.self_ns > b.self_ns; });
        output << "rank,kind,execution,thread,thread_count,path,file,line,column,calls,clipped_calls,self_ms,inclusive_ms,mean_ms,max_ms,units,self_ms_per_unit,truncated\n";
        for (std::size_t i = 0; i < values.size(); ++i) {
            const auto& row = values[i];
            output << fmt::format("{},{},{},{},{},", i + 1, kind_name(row.kind), execution_name(row.execution), combined ? std::string{"all"} : std::to_string(row.thread), row.threads.size());
            write_csv_string(output, row.path);
            output.put(',');
            write_csv_string(output, row.location.file_name());
            output << fmt::format(",{},{},{},{},{:.6f},{:.6f},{:.6f},{:.6f},{},{:.6f},{}\n",
                                  row.location.line(),
                                  row.location.column(),
                                  row.calls,
                                  row.clipped,
                                  static_cast<double>(row.self_ns) / 1e6,
                                  static_cast<double>(row.total_ns) / 1e6,
                                  static_cast<double>(row.total_ns) / 1e6 / static_cast<double>(row.calls),
                                  static_cast<double>(row.max_ns) / 1e6,
                                  row.units.size(),
                                  row.units.empty() ? 0.0 : static_cast<double>(row.self_ns) / 1e6 / static_cast<double>(row.units.size()),
                                  row.truncated || allocation_failures != 0);
        }
    };
    write_table(thread_table, rows, false);
    std::vector<accumulated_row> combined;
    using combined_key = std::tuple<std::string, zone_kind, perf_execution_kind>;
    std::map<combined_key, std::size_t> indices;
    for (const auto& row : rows) {
        auto [entry, inserted] = indices.try_emplace({row.identity, row.kind, row.execution}, combined.size());
        if (inserted) {
            combined.push_back(row);
        } else {
            auto& target     = combined[entry->second];
            target.calls    += row.calls;
            target.clipped  += row.clipped;
            target.self_ns  += row.self_ns;
            target.total_ns += row.total_ns;
            target.max_ns    = std::max(target.max_ns, row.max_ns);
            target.units.insert(row.units.begin(), row.units.end());
            target.threads.insert(row.threads.begin(), row.threads.end());
            target.truncated |= row.truncated;
        }
    }
    write_table(table, combined, true);
    trace.flush();
    table.flush();
    thread_table.flush();
    result.success = trace.good() && table.good() && thread_table.good();
}
} // namespace

auto next_perf_unit_id() noexcept -> std::uint64_t {
    static std::atomic<std::uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}
auto active_perf_capture_id() noexcept -> std::uint64_t { return g_active_capture.load(std::memory_order_acquire); }

auto set_perf_dump_directory(std::filesystem::path directory) noexcept -> void {
    try {
        auto&            state = controller();
        std::scoped_lock lock(state.mutex);
        state.directory = std::move(directory);
    } catch (...) {
    }
}
auto set_perf_thread_name(const char* name) noexcept -> void {
    t_thread_name = name ? name : "thread";
    try {
        const auto&      buffer = thread_buffer();
        std::scoped_lock lock(buffer->mutex);
        buffer->name = t_thread_name;
    } catch (...) {
    }
}

auto start_perf_capture(perf_capture_options options) noexcept -> bool {
    if (!options.max_events_per_thread || options.max_events_per_thread > std::numeric_limits<std::uint32_t>::max())
        return false;
    std::uint64_t started_id = 0;
    try {
        auto&            state = controller();
        std::scoped_lock lock(state.mutex);
        if (state.session)
            return false;
        auto session        = std::make_unique<capture_session>();
        session->id         = state.next_id++;
        const auto epoch_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        session->base_path  = state.directory / fmt::format("perf_capture_{}_{}_{}", process_run_id(), epoch_ms, session->id);
        std::erase_if(state.registry, [](const auto& entry) { return entry.expired(); });
        for (const auto& entry : state.registry)
            if (auto buffer = entry.lock())
                session->threads.push_back(std::move(buffer));
        // Establish one start boundary while all existing producers are quiescent. Otherwise a
        // scope could exit between publishing the session id and adopting that thread's stack.
        std::vector<std::unique_lock<std::mutex>> producer_locks;
        producer_locks.reserve(session->threads.size());
        for (const auto& buffer : session->threads)
            producer_locks.emplace_back(buffer->mutex);
        session->start = perf_clock::now();
        state.session  = std::move(session);
        started_id     = state.session->id;
        g_event_capacity.store(options.max_events_per_thread, std::memory_order_relaxed);
        g_capture_start_ns.store(clock_ns(state.session->start), std::memory_order_relaxed);
        g_allocation_failures.store(0, std::memory_order_relaxed);
        g_active_capture.store(state.session->id, std::memory_order_release);
        for (const auto& buffer : state.session->threads) {
            buffer->synchronize(state.session->id);
        }
        return true;
    } catch (...) {
        if (started_id) {
            try {
                auto&            state = controller();
                std::scoped_lock lock(state.mutex);
                if (state.session && state.session->id == started_id) {
                    g_active_capture.store(0, std::memory_order_release);
                    state.session.reset();
                }
            } catch (...) {
            }
        }
        return false;
    }
}

auto stop_perf_capture() noexcept -> perf_capture_result {
    perf_capture_result result;
    try {
        auto&            state = controller();
        std::scoped_lock lock(state.mutex);
        if (!state.session)
            return result;
        result.was_running = true;
        result.capture_id  = state.session->id;
        const auto stop    = perf_clock::now();
        g_active_capture.store(0, std::memory_order_release);
        auto session = std::move(state.session);
        for (const auto& buffer : session->threads) {
            std::scoped_lock thread_lock(buffer->mutex);
            buffer->report_name = buffer->name;
            for (auto& event : buffer->events) {
                event.clipped_end = event.end == perf_clock::time_point{} || event.end > stop;
                event.end         = event.clipped_end ? stop : event.end;
                event.end         = std::max(event.start, event.end);
            }
        }
        try {
            write_reports(*session, stop, result);
        } catch (...) {
            result.success = false;
        }
        // Producer storage is reused by the next capture. The UI receives independent copies,
        // including when disk export fails, and never reads a worker's live buffer.
        try {
            auto snapshot             = std::make_shared<perf_capture_snapshot>();
            snapshot->capture_id      = session->id;
            snapshot->start           = session->start;
            snapshot->end             = stop;
            snapshot->reports_written = result.success;
            snapshot->dropped_events  = g_allocation_failures.load(std::memory_order_relaxed);
            for (const auto& buffer : session->threads) {
                snapshot->threads.push_back({buffer->thread_id, buffer->report_name, buffer->dropped, buffer->events});
                snapshot->dropped_events += buffer->dropped;
                for (const auto& event : buffer->events)
                    snapshot->event_count += event.start < stop;
            }
            state.latest = std::move(snapshot);
        } catch (...) {
        }
    } catch (...) {
        result.success = false;
    }
    return result;
}

auto stop_and_log_perf_capture() noexcept -> bool {
    const auto result = stop_perf_capture();
    if (!result.was_running)
        return false;
    if (result.success) {
        try {
            log_info("profiling stopped: {} events, {} dropped; timeline: {}; accumulated table: {}; per-thread table: {}",
                     result.event_count, result.dropped_events, result.trace_path.string(),
                     result.table_path.string(), result.thread_table_path.string());
        } catch (...) {
            log_info("profiling stopped and wrote reports");
        }
    } else {
        log_info("profiling stopped, but writing the capture failed");
    }
    return true;
}

auto latest_perf_capture_snapshot() noexcept -> std::shared_ptr<const perf_capture_snapshot> {
    try {
        auto&            state = controller();
        std::scoped_lock lock(state.mutex);
        return state.latest;
    } catch (...) {
        return {};
    }
}

namespace perf_detail {
auto begin_scope(const char* name, std::source_location location, zone_attributes attributes, zone_kind kind) noexcept -> scope_token {
    try {
        const auto&      buffer = thread_buffer();
        std::scoped_lock lock(buffer->mutex);
        const auto       capture_id = active_perf_capture_id();
        buffer->synchronize(capture_id);
        if (!buffer->active.empty()) {
            const auto& parent = buffer->active.back().event.attributes;
            if (attributes.lod < 0) {
                attributes.lod      = parent.lod;
                attributes.chunk_x  = parent.chunk_x;
                attributes.chunk_y  = parent.chunk_y;
                attributes.chunk_z  = parent.chunk_z;
                attributes.revision = parent.revision;
            }
            if (!attributes.task_id) {
                attributes.task_id       = parent.task_id;
                attributes.submit_thread = parent.submit_thread;
                attributes.priority      = parent.priority;
            }
        }
        zone_event event{.name = name, .kind = kind, .location = location, .context = t_perf_context, .attributes = attributes};
        if (capture_id)
            event.start = perf_clock::now();
        const auto id     = buffer->next_scope++;
        const auto parent = buffer->active.empty() ? 0 : buffer->active.back().recorded_event;
        buffer->active.push_back({id, event, 0});
        if (capture_id)
            buffer->record_active(buffer->active.back(), parent);
        return {buffer, id};
    } catch (...) {
        if (active_perf_capture_id())
            g_allocation_failures.fetch_add(1, std::memory_order_relaxed);
        return {};
    }
}
auto end_scope(const scope_token& token) noexcept -> void {
    if (!token.thread)
        return;
    try {
        auto&            buffer = *token.thread;
        std::scoped_lock lock(buffer.mutex);
        const auto       capture_id = active_perf_capture_id();
        buffer.synchronize(capture_id);
        if (buffer.active.empty() || buffer.active.back().id != token.scope_id)
            return;
        const auto event = buffer.active.back().recorded_event;
        if (capture_id && event)
            buffer.events[event - 1].end = perf_clock::now();
        buffer.active.pop_back();
    } catch (...) {
    }
}
} // namespace perf_detail

auto record_perf_event(zone_event event, std::uint64_t capture_id) noexcept -> void {
    if (!capture_id || capture_id != active_perf_capture_id())
        return;
    try {
        const auto&      buffer = thread_buffer();
        std::scoped_lock lock(buffer->mutex);
        if (capture_id != active_perf_capture_id())
            return;
        buffer->synchronize(capture_id);
        buffer->append(event);
    } catch (...) {
        if (capture_id == active_perf_capture_id())
            g_allocation_failures.fetch_add(1, std::memory_order_relaxed);
    }
}
