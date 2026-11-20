#include "core/thread_pool.hpp"
#include "network/session.hpp"
#include <fmt/format.h>

namespace {
constexpr float dt = 1.0f / 60;
void            require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
template <class F>
void rejects(F&& function, const char* message) {
    bool rejected = false;
    try {
        function();
    } catch (const std::exception&) {
        rejected = true;
    }
    require(rejected, message);
}
template <class F, class P>
void until(F&& pump, P&& predicate) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    while (!predicate()) {
        pump();
        if (std::chrono::steady_clock::now() >= end)
            throw std::runtime_error("ship network check timed out");
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
}
}

auto run_ship_self_check() -> void {
    game_state server;
    const auto owner = server.register_player(), other = server.register_player();
    uint64_t   sequence{};
    const auto execute = [&](game_command command) {
        require(server.submit_command(owner, {++sequence, std::move(command)}).status == command_status::queued, "ship intent not queued");
        gameplay_tick(server, dt);
        auto results = server.take_command_results(owner);
        require(results.size() == 1, "ship result missing");
        return results.front();
    };
    require(!server.has_physics(), "physics initialized without a request");
    require(server.submit_command(owner, {1, spawn_ship_command{{0, 10, 0}}}).status == command_status::queued, "spawn rejected");
    require(server.ships().ships.empty() && !server.has_physics(), "spawn executed outside fixed tick");
    sequence = 1;
    gameplay_tick(server, dt);
    const auto spawned = server.take_command_results(owner);
    require(spawned.size() == 1 && spawned[0].ship && server.has_physics(), "server did not allocate ship/body");
    const auto id = spawned[0].ship;
    require(server.ships().ships.size() == 1 && server.ships().ships[0].owner == owner, "ship owner not authoritative");
    require(execute(spawn_ship_command{}).status == command_status::ship_limit, "one-player ship limit not enforced");
    require(server.submit_command(owner, {
                                             sequence + 1,
                                             control_ship_command{id, {2, 0, 0}}
    })
                    .status == command_status::invalid_payload,
            "out-of-range thrust accepted");
    require(server.submit_command(owner, {
                                             sequence + 1,
                                             control_ship_command{id, {NAN, 0, 0}}
    })
                    .status == command_status::invalid_payload,
            "NaN thrust accepted");
    require(server.submit_command(owner, {sequence + 1, spawn_ship_command{{INFINITY, 0, 0}}}).status == command_status::invalid_payload, "nonfinite spawn accepted");
    require(server.submit_command(other, {
                                             1,
                                             control_ship_command{id, {1, 0, 0}}
    })
                    .status == command_status::queued,
            "foreign command not ingressed");
    gameplay_tick(server, dt);
    require(server.take_command_results(other)[0].status == command_status::not_owner, "other player controlled ship");
    execute(control_ship_command{
        id,
        {1, 0, 0}
    });
    for (int i = 0; i < 11; ++i)
        gameplay_tick(server, dt);
    auto moving = server.ships().ships[0];
    require(std::abs(moving.linear_velocity.x - 2.0f) < 0.01f && moving.position.x > 0.1, "force/mass integration failed");
    for (int i = 0; i < 30; ++i)
        gameplay_tick(server, dt);
    const auto stopped_input_velocity = server.ships().ships[0].linear_velocity;
    for (int i = 0; i < 10; ++i)
        gameplay_tick(server, dt);
    require(glm::length(server.ships().ships[0].linear_velocity - stopped_input_velocity) < 0.001f, "stale input kept accelerating ship");
    execute(control_ship_command{
        id,
        {},
        {0, 1, 0}
    });
    require(server.ships().ships[0].angular_velocity.y > 0.01f, "torque did not rotate ship");
    require(server.terrain_world().edit_revision() == 0 && server.regions_since(0).empty(), "ship command edited terrain");

    const auto snapshot = server.ships();
    const auto bytes    = net::encode(snapshot);
    require(net::encode(net::decode(bytes)) == bytes, "ship snapshot failed exact wire roundtrip");
    rejects([&] { net::decode(std::span{bytes}.first(bytes.size() - 1)); }, "truncated ship snapshot accepted");
    auto invalid = snapshot;
    invalid.ships.push_back(invalid.ships.front());
    rejects([&] { net::encode(invalid); }, "duplicate ship ID accepted");
    invalid                   = snapshot;
    invalid.ships[0].rotation = {0, 0, 0, 0};
    rejects([&] { net::encode(invalid); }, "invalid rotation accepted");
    invalid                     = snapshot;
    invalid.ships[0].position.x = INFINITY;
    rejects([&] { net::encode(invalid); }, "nonfinite ship pose accepted");
    for (const game_command command : {game_command{spawn_ship_command{{1, 2, 3}}}, game_command{control_ship_command{id, {0.5f, 0, -1}, {1, 0, 0}}}, game_command{despawn_ship_command{id}}})
        require(net::encode(net::decode(net::encode(command_request{7, command}))) == net::encode(command_request{7, command}), "ship intent failed wire roundtrip");
    game_state replica(0, true);
    rejects([&] { replica.request_physics(); }, "replica created simulation physics");
    rejects([&] { gameplay_tick(replica, dt); }, "replica simulated physics");
    require(replica.apply_server_ships(snapshot) && !replica.apply_server_ships(snapshot), "duplicate snapshot rewound replica");
    auto next                 = snapshot;
    next.tick                += 6;
    next.time                += 0.1;
    next.ships[0].position.x += 10;
    require(replica.apply_server_ships(next), "new snapshot rejected");
    require(std::abs(replica.sample_ships(snapshot.time + 0.05)[0].position.x - snapshot.ships[0].position.x - 5) < 1e-5, "server snapshot interpolation failed");
    require(replica.sample_ships(next.time + 100)[0].position == next.ships[0].position && !replica.has_physics(), "client extrapolated/simulated ship");
    rejects([&] { server.apply_server_ships(next); }, "authority imported a client pose");
    require(execute(despawn_ship_command{id}).status == command_status::applied && server.ships().ships.empty(), "despawn left a live ship");
    next.tick += 3;
    next.time += 0.05;
    next.ships.clear();
    require(replica.apply_server_ships(next) && replica.sample_ships(snapshot.time).empty(), "old presentation history resurrected a despawned ship");
    require(execute(despawn_ship_command{id}).status == command_status::unknown_ship, "stale ship handle was reused");
    const auto replacement = execute(spawn_ship_command{}).ship;
    require(replacement > id, "server reused ship ID");
    server.disconnect_player(owner);
    gameplay_tick(server, dt);
    require(server.ships().ships.empty(), "disconnect left a simulated ship");
    server.close();
    require(!server.has_physics(), "closing authority retained physics");
    rejects([&] { server.request_physics(); }, "closed authority restarted physics");

    // Continuous collision prevents a fast ship crossing an entire hull in one fixed step.
    {
        physics_world physics;
        physics.initialize();
        JPH::RefConst<JPH::Shape> shape = new JPH::BoxShape(JPH::Vec3(1, 0.5f, 2));
        physics.create_rigid_body(shape, 0, {0, 0, 0}, {1, 0, 0, 0});
        const auto fast = physics.create_rigid_body(shape, k_ship_mass, {-4, 0, 0}, {1, 0, 0, 0}, {400, 0, 0});
        physics.step(dt);
        require(physics.get_transform(fast).position.x < -1.9f, "fast ship tunneled through a hull");
    }

    // Two bodies in one authority: collision, without any client or renderer.
    {
        game_state collision;
        const auto a = collision.register_player(), b = collision.register_player();
        collision.submit_command(a, {1, spawn_ship_command{{-3, 0, 0}}});
        collision.submit_command(b, {1, spawn_ship_command{{-3, 0, 0}}});
        gameplay_tick(collision, dt);
        require(glm::length(collision.ships().ships[1].position - collision.ships().ships[0].position) > 5.9, "identical spawn requests overlapped hulls");
        const auto first = collision.take_command_results(a)[0].ship, second = collision.take_command_results(b)[0].ship;
        uint64_t   seq = 1;
        for (int tick = 0; tick < 120; ++tick) {
            if (tick % 6 == 0) {
                ++seq;
                collision.submit_command(a, {
                                                seq,
                                                control_ship_command{first, {1, 0, 0}}
                });
                collision.submit_command(b, {
                                                seq,
                                                control_ship_command{second, {-1, 0, 0}}
                });
            }
            gameplay_tick(collision, dt);
        }
        const auto bodies = collision.ships().ships;
        require(bodies[1].position.x - bodies[0].position.x > 1.9 && bodies[0].position.x > -2, "ship bodies crossed or failed to collide");
    }

    thread_pool workers{size_t{1}, 0, 15};
    const auto  exercise = [&](bool remote) {
        std::unique_ptr<net::server_session> host;
        std::unique_ptr<net::client_session> client;
        if (remote) {
            host = std::make_unique<net::server_session>(7);
            host->listen(0);
            client = net::client_session::connect(fmt::format("127.0.0.1:{}", host->port()));
        } else
            client = net::client_session::local(7);
        const auto pump = [&] { if(host)host->pump(workers); client->pump(workers); };
        const auto tick = [&] { if(host)host->tick(dt); else client->tick_local(dt); pump(); };
        until(pump, [&] { return client->ready(); });
        require(!client->state().has_physics(), "session client owns physics");
        client->submit(spawn_ship_command{
            {0, 10, 0}
        });
        until(tick, [&] { return !client->state().ships().ships.empty(); });
        const auto ship = client->state().ships().ships.front();
        require(ship.owner == client->player(), "replicated spawn lost owner");
        if (remote) {
            // Reconnect/late join sequentially: no two-client automated test is needed.
            client.reset();
            host->pump(workers);
            client = net::client_session::connect(fmt::format("127.0.0.1:{}", host->port()));
            until(pump, [&] { return client->ready(); });
            require(client->player() != ship.owner, "reconnect reused player ID");
            require(!client->state().ships().ships.empty(), "late join missed authoritative ship baseline");
            until(tick, [&] { return client->state().ships().ships.empty(); });
            client->submit(spawn_ship_command{
                {0, 10, 0}
            });
            until(tick, [&] { return !client->state().ships().ships.empty(); });
        }
        const auto current = client->state().ships().ships[0].id;
        client->set_ship_control({
            current,
            {0, 0, 1}
        });
        client->set_ship_control({
            current,
            {0, 0, -1}
        });
        until(tick, [&] { return client->state().ships().ships[0].linear_velocity.z < -0.01f; });
        require(!client->state().has_physics(), "motion snapshot initialized local physics");
        client->submit(despawn_ship_command{current});
        until(tick, [&] { return client->state().ships().ships.empty(); });
        if (host) {
            // A disconnected observer's ship remains authoritative until the next server tick.
            client.reset();
            host->pump(workers);
        }
    };
    exercise(false);
    exercise(true);
    fmt::print("PASS: server ship IDs/ownership, fixed-tick forces/torques, timeout, collision, interpolation, codec, local/TCP replication and despawn\n");
}
