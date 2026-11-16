#include "core/task_group.hpp"
#include "core/thread_pool.hpp"
#include "gameplay/game_state.hpp"
#include "runtime/build_compatibility.hpp"

#include <fmt/format.h>
#include <future>

namespace {
auto require(bool value, const char* message) -> void {
    if (!value)
        throw std::runtime_error(message);
}
}

auto run_session_self_check() -> void {
    using namespace std::chrono_literals;
    {
        thread_pool              pool{size_t{0}};
        task_group               group;
        auto                     resource = std::make_shared<int>(7);
        const std::weak_ptr<int> released = resource;
        bool                     ran      = false;
        group.submit(pool, [resource, &ran] { ran = true; });
        resource.reset();
        require(!released.expired(), "queued callback lost its capture");
        group.cancel_and_wait();
        require(released.expired() && !ran, "closing group retained/ran a queued callback");
        require(!group.submit(pool, [&] { ran = true; }), "closed group accepted work");
    }
    {
        thread_pool pool{size_t{0}};
        task_group  group;
        group.submit(pool, [] {});
        pool.shutdown();
        group.wait(); // A stopped pool must release its tickets, even without a worker.
        bool rejected = false;
        try {
            pool.submit([] {});
        } catch (const std::logic_error&) {
            rejected = true;
        }
        require(rejected, "stopped pool accepted a callback");
    }
    {
        thread_pool pool{size_t{1}};
        task_group  session, first, second;
        first.attach_to(session);
        second.attach_to(session);
        std::promise<void> started, release;
        auto               gate = release.get_future().share();
        first.submit(pool, [&] { started.set_value(); gate.wait(); });
        started.get_future().wait();
        auto closing = std::async(std::launch::async, [&] { first.cancel_and_wait(); });
        require(closing.wait_for(10ms) == std::future_status::timeout, "close returned before running callback finished");
        std::atomic<bool> second_ran{};
        second.submit(pool, [&] { second_ran = true; });
        release.set_value();
        closing.get();
        second.wait();
        require(second_ran && !second.wz_closed(), "one client stopped a different client's jobs");
        session.cancel_and_wait();
        require(first.wz_closed() && second.wz_closed(), "session close did not close child groups");
    }
    {
        thread_pool pool{size_t{1}};
        task_group  group;
        group.submit(pool, [] { throw std::runtime_error("expected job failure"); });
        bool propagated = false;
        try {
            group.wait();
        } catch (const std::runtime_error&) {
            propagated = true;
        }
        require(propagated, "background failure was not reported to its owner");
    }
    {
        task_group parent, child;
        child.attach_to(parent);
        bool rejected = false;
        try {
            parent.attach_to(child);
        } catch (const std::logic_error&) {
            rejected = true;
        }
        require(rejected, "task-group ownership allowed a cycle");
        parent.cancel_and_wait();
        task_group late;
        late.attach_to(parent);
        require(late.wz_closed(), "closed session admitted a new child group");
    }
    {
        thread_pool pool{size_t{0}};
        task_group  presentation;
        auto        game = std::make_unique<game_state>();
        game->attach_client_jobs(presentation);
        auto                     resource = std::make_shared<int>(1);
        const std::weak_ptr<int> released = resource;
        presentation.submit(pool, [resource, state = game.get()] { static_cast<void>(state->terrain_world().data_revision()); });
        resource.reset();
        game.reset(); // Parent close retires even callbacks belonging to a still-alive client.
        require(presentation.wz_closed() && released.expired(), "game destruction retained a callback into dead state");
    }
    game_state server(0xC0FFEE1234ULL);
    const auto first  = server.register_player();
    const auto second = server.register_player();
    require(first && second > first, "server player IDs were not unique");
    const game_command add = terraform_command{
        .center    = {0, 0, 0},
        .radius    = 1,
        .operation = terrain_system::terraform_operation::add_solid
    };
    const game_command remove = terraform_command{
        .center    = {0, 0, 0},
        .radius    = 1,
        .operation = terrain_system::terraform_operation::remove_solid
    };
    const auto before = server.terrain_world().edit_revision();
    const auto a      = server.submit_command(first, {.sequence = 1, .payload = add});
    const auto b      = server.submit_command(second, {.sequence = 1, .payload = remove});
    require(a.status == command_status::queued && b.status == command_status::queued && b.id > a.id, "server command IDs/order failed");
    require(server.terrain_world().edit_revision() == before && server.tick_number() == 0, "frame ingress mutated the simulation");
    require(server.submit_command(first, {.sequence = 1, .payload = add}).status == command_status::invalid_sequence, "duplicate request was accepted");
    require(server.submit_command(first, {.sequence = 3, .payload = add}).status == command_status::invalid_sequence, "out-of-order request was accepted");
    require(server.submit_command(99999, {.sequence = 1, .payload = add}).status == command_status::unknown_player, "client invented a player identity");
    const game_command invalid = terraform_command{
        .center    = {0, 0, 0},
        .radius    = std::numeric_limits<double>::quiet_NaN(),
        .operation = terrain_system::terraform_operation::add_solid
    };
    require(server.submit_command(first, {.sequence = 2, .payload = invalid}).status == command_status::invalid_payload, "invalid terrain brush was accepted");
    require(server.submit_command(first, {.sequence = 2, .payload = terraform_command{}}).status == command_status::invalid_payload, "default-initialized command was accepted");
    require(server.submit_command(first, {
                                             .sequence = 2,
                                             .payload  = terraform_command{.center = {1e100, 0, 0}, .radius = 1}
    })
                    .status == command_status::invalid_payload,
            "out-of-domain coordinate was accepted");
    gameplay_tick(server, 1.0f / 60.0f);
    auto first_results  = server.take_command_results(first);
    auto second_results = server.take_command_results(second);
    require(server.tick_number() == 1 && server.terrain_world().edit_revision() == before + 2, "commands did not apply on the fixed tick");
    require(first_results.size() == 1 && second_results.size() == 1 && first_results[0].tick == 1 && second_results[0].tick == 1 && first_results[0].edit < second_results[0].edit, "authoritative result IDs/ticks/order failed");
    const auto pending = server.submit_command(first, {.sequence = 2, .payload = add});
    require(pending.status == command_status::queued, "invalid request consumed the expected sequence");
    server.disconnect_player(first);
    gameplay_tick(server, 1.0f / 60.0f);
    require(server.terrain_world().edit_revision() == before + 2, "disconnected player's pending command executed");
    bool rejected_build = false;
    try {
        static_cast<void>(server.register_player({"other", build_identity::chunk_cells}));
    } catch (const std::invalid_argument&) {
        rejected_build = true;
    }
    require(rejected_build, "server allocated an identity before build compatibility validation");
    require(server.register_player() == second + 1, "reconnect reused an ID or mismatched peer consumed one");
    const auto extraction = server.submit_command(second, {
                                                              .sequence = 2,
                                                              .payload  = extract_terrain_command{.center = {0, 0, 0}, .radius = 1, .samples_per_axis = 4}
    });
    require(extraction.status == command_status::queued, "extraction command rejected");
    gameplay_tick(server, 1.0f / 60.0f);
    const auto extracted = server.take_command_results(second);
    require(extracted.size() == 1 && extracted[0].extraction && extracted[0].tick == 3, "extraction bypassed authoritative tick/results");
    const auto concurrent    = server.register_player();
    auto       one           = std::async(std::launch::async, [&] { return server.submit_command(concurrent, {.sequence = 1, .payload = add}); });
    auto       two           = std::async(std::launch::async, [&] { return server.submit_command(concurrent, {.sequence = 1, .payload = add}); });
    const auto first_status  = one.get().status;
    const auto second_status = two.get().status;
    require((first_status == command_status::queued) != (second_status == command_status::queued), "concurrent duplicate requests both executed");
    gameplay_tick(server, 1.0f / 60.0f);
    require(server.take_command_results(concurrent).size() == 1, "concurrent ingress duplicated an edit");
    server.close();
    require(server.submit_command(second, {.sequence = 2, .payload = add}).status == command_status::session_closed, "closed game accepted commands");
    gameplay_tick(server, 1.0f / 60.0f);
    require(server.tick_number() == 4, "closed game continued simulating");
    require(check_peer_build(local_peer_build()) == peer_compatibility::compatible, "local build rejected itself");
    require(check_peer_build({"other", build_identity::chunk_cells}) == peer_compatibility::build_mismatch, "different build was accepted");
    require(check_peer_build({build_identity::id, build_identity::chunk_cells == 32 ? 16u : 32u}) == peer_compatibility::chunk_size_mismatch, "different chunk layout was accepted");
    fmt::print("PASS: authoritative command ticks/IDs, disconnects, task-group lifetimes/cancellation, pool shutdown, and build compatibility\n");
}
