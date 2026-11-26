#include "core/thread_pool.hpp"
#include "network/owner_profile.hpp"
#include "network/session.hpp"
#include "test_paths.hpp"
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
            throw std::runtime_error("vessel network check timed out");
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
}
}

auto run_vessel_self_check() -> void {
    game_state server;
    const auto owner = server.register_player(), other = server.register_player();
    uint64_t   sequence{};
    const auto execute = [&](game_command command) {
        require(server.submit_command(owner, {++sequence, std::move(command)}).status == command_status::queued, "vessel intent not queued");
        gameplay_tick(server, dt);
        auto results = server.take_command_results(owner);
        require(results.size() == 1, "vessel result missing");
        return results.front();
    };
    require(!server.has_physics(), "physics initialized without a request");
    require(server.submit_command(owner, {1, spawn_vessel_command{{0, 10, 0}}}).status == command_status::queued, "spawn rejected");
    require(server.vessels().vessels.empty() && !server.has_physics(), "spawn executed outside fixed tick");
    sequence = 1;
    gameplay_tick(server, dt);
    const auto spawned = server.take_command_results(owner);
    require(spawned.size() == 1 && spawned[0].vessel && server.has_physics(), "server did not allocate vessel/body");
    const auto id = spawned[0].vessel;
    require(server.vessels().vessels.size() == 1 && server.vessels().vessels[0].owner == owner, "vessel owner not authoritative");
    require(execute(spawn_vessel_command{}).status == command_status::vessel_limit, "one-player vessel limit not enforced");
    require(server.submit_command(owner, {
                                             sequence + 1,
                                             control_vessel_command{id, 2}
    })
                    .status == command_status::invalid_payload,
            "invalid throttle");
    require(server.submit_command(owner, {
                                             sequence + 1,
                                             control_vessel_command{id, NAN}
    })
                    .status == command_status::invalid_payload,
            "NaN throttle");
    require(server.submit_command(owner, {sequence + 1, spawn_vessel_command{{INFINITY, 0, 0}}}).status == command_status::invalid_payload, "nonfinite spawn");
    const auto engine = [](float x) { return structure_part{
                                          .welded_to = 1,
                                          .kind      = part_kind::main_engine,
                                          .position  = {x, 0, 1.55f}
 }; };
    auto       part   = engine(0);
    server.submit_command(other, {
                                     1,
                                     weld_part_command{id, 1, part}
    });
    gameplay_tick(server, dt);
    require(server.take_command_results(other)[0].status == command_status::not_owner, "foreign weld accepted");
    server.submit_command(other, {
                                     2,
                                     control_vessel_command{id, 1}
    });
    gameplay_tick(server, dt);
    require(server.take_command_results(other)[0].status == command_status::not_owner, "foreign throttle accepted");
    execute(control_vessel_command{id, 1});
    require(server.vessels().vessels[0].linear_velocity == glm::vec3{}, "bare frame generated thrust");
    execute(control_vessel_command{id, 0});
    auto invalid_part        = part;
    invalid_part.position.z += 1;
    require(execute(weld_part_command{id, 1, invalid_part}).status == command_status::invalid_weld, "floating weld accepted");
    invalid_part.position.z = 0;
    require(execute(weld_part_command{id, 1, invalid_part}).status == command_status::invalid_weld, "embedded weld accepted");
    const auto original_origin = server.vessels().vessels.front().position;
    require(execute(weld_part_command{id, 1, part}).status == command_status::applied, "centered engine weld failed");
    require(glm::length(server.vessels().vessels.front().position - original_origin) < 1e-5, "COM shifted the construction origin");
    require(execute(weld_part_command{id, 1, part}).status == command_status::stale_layout, "stale weld accepted");
    require(execute(remove_part_command{id, 2, 1}).status == command_status::part_required, "removed root");
    execute(control_vessel_command{id, 1});
    for (int i = 0; i < 12; ++i)
        gameplay_tick(server, dt);
    const auto straight = server.vessels().vessels.front();
    require(straight.linear_velocity.z < -0.5f && glm::length(straight.angular_velocity) < 1e-4f, "centerline engine did not produce straight flight");
    for (int i = 0; i < 20; ++i)
        gameplay_tick(server, dt);
    auto coasting = server.vessels().vessels.front().linear_velocity;
    gameplay_tick(server, dt);
    require(glm::length(server.vessels().vessels.front().linear_velocity - coasting) < 1e-5f, "expired throttle accelerated vessel");
    require(execute(remove_part_command{id, 2, 2}).status == command_status::applied, "engine removal failed");
    execute(control_vessel_command{id, 1});
    require(glm::length(server.vessels().vessels.front().linear_velocity - coasting) < 1e-5f, "removed engine produced thrust");
    require(execute(weld_part_command{id, 3, engine(.85f)}).status == command_status::applied, "offset weld failed");
    for (int i = 0; i < 8; ++i)
        gameplay_tick(server, dt);
    const auto spinning = server.vessels().vessels.front();
    require(spinning.angular_velocity.y > .05f && spinning.linear_velocity.z < coasting.z, "off-center main thrust failed to turn vessel");
    require(spinning.group->parts.back().id == 4, "reused removed part ID");
    const auto layout = net::encode(net::vessel_layout{id, *spinning.group});
    require(net::encode(net::decode(layout)) == layout, "layout roundtrip failed");
    rejects([&] { net::decode(std::span{layout}.first(layout.size() - 1)); }, "truncated layout accepted");

    const auto snapshot = server.vessels();
    const auto bytes    = net::encode(snapshot);
    require(net::encode(net::decode(bytes)) == bytes, "vessel snapshot failed exact wire roundtrip");
    rejects([&] { net::decode(std::span{bytes}.first(bytes.size() - 1)); }, "truncated vessel snapshot accepted");
    auto invalid = snapshot;
    invalid.vessels.push_back(invalid.vessels.front());
    rejects([&] { net::encode(invalid); }, "duplicate vessel ID accepted");
    invalid                     = snapshot;
    invalid.vessels[0].rotation = {0, 0, 0, 0};
    rejects([&] { net::encode(invalid); }, "invalid rotation accepted");
    invalid                       = snapshot;
    invalid.vessels[0].position.x = INFINITY;
    rejects([&] { net::encode(invalid); }, "nonfinite vessel pose accepted");
    for (const game_command command : {game_command{spawn_vessel_command{{1, 2, 3}}}, game_command{control_vessel_command{id, 0.5f}}, game_command{despawn_vessel_command{id}}})
        require(net::encode(net::decode(net::encode(command_request{7, command}))) == net::encode(command_request{7, command}), "vessel intent failed wire roundtrip");
    game_state replica(0, true);
    rejects([&] { replica.request_physics(); }, "replica created simulation physics");
    rejects([&] { gameplay_tick(replica, dt); }, "replica simulated physics");
    require(replica.apply_server_vessels(snapshot) && !replica.apply_server_vessels(snapshot), "duplicate snapshot rewound replica");
    auto next                   = snapshot;
    next.tick                  += 6;
    next.time                  += 0.1;
    next.vessels[0].position.x += 10;
    require(replica.apply_server_vessels(next), "new snapshot rejected");
    require(std::abs(replica.sample_vessels(snapshot.time + 0.05)[0].position.x - snapshot.vessels[0].position.x - 5) < 1e-5, "server snapshot interpolation failed");
    require(replica.sample_vessels(next.time + 100)[0].position == next.vessels[0].position && !replica.has_physics(), "client extrapolated/simulated vessel");
    rejects([&] { server.apply_server_vessels(next); }, "authority imported a client pose");
    require(execute(despawn_vessel_command{id}).status == command_status::applied && server.vessels().vessels.empty(), "despawn left a live vessel");
    next.tick += 3;
    next.time += 0.05;
    next.vessels.clear();
    require(replica.apply_server_vessels(next) && replica.sample_vessels(snapshot.time).empty(), "old presentation history resurrected a despawned vessel");
    require(execute(despawn_vessel_command{id}).status == command_status::unknown_vessel, "stale vessel handle was reused");
    const auto replacement = execute(spawn_vessel_command{}).vessel;
    require(replacement > id, "server reused vessel ID");
    // Exercise a non-grid orientation and verify thrust is rotated once, in the welded frame.
    const auto hit = pick_structure(*server.vessels().vessels.front().group, {0, 0, 8}, {0, 0, -1}, 20);
    require(hit && hit->part == 1, "missed starter frame");
    const auto angle  = glm::angleAxis(.37f, glm::vec3{0, 1, 0});
    const auto angled = place_on_surface(*hit, part_kind::main_engine, angle, true);
    require(execute(weld_part_command{replacement, 1, angled}).status == command_status::applied, "free-angle weld rejected");
    execute(control_vessel_command{replacement, 1});
    auto velocity = server.vessels().vessels.front().linear_velocity;
    require(glm::dot(glm::normalize(velocity), angle * glm::vec3{0, 0, -1}) > .9999f, "engine orientation lost during thrust");
    server.disconnect_player(owner);
    gameplay_tick(server, dt);
    require(server.vessels().vessels.size() == 1 && server.vessels().vessels.front().linear_velocity == velocity, "disconnect lost the vessel or continued thrust");
    server.close();
    require(!server.has_physics(), "closing authority retained physics");
    rejects([&] { server.request_physics(); }, "closed authority restarted physics");

    // A vessel assembled and driven in the simulation must transfer momentum to another frame.
    {
        game_state contact;
        const auto pilot = contact.register_player(), builder = contact.register_player();
        contact.submit_command(pilot, {1, spawn_vessel_command{{0, 0, 6}}});
        contact.submit_command(builder, {1, spawn_vessel_command{{0, 0, 0}}});
        gameplay_tick(contact, dt);
        const auto moving = contact.take_command_results(pilot).front().vessel;
        const auto target = contact.take_command_results(builder).front().vessel;
        contact.submit_command(pilot, {2, weld_part_command{moving, 1, engine(0)}});
        gameplay_tick(contact, dt);
        require(contact.take_command_results(pilot).front().status == command_status::applied, "collision test weld failed");
        uint64_t sequence = 2;
        for (int tick = 0; tick < 150; ++tick) {
            if (tick % 10 == 0)
                contact.submit_command(pilot, {++sequence, control_vessel_command{moving, 1}});
            gameplay_tick(contact, dt);
        }
        const auto bodies = contact.vessels().vessels;
        const auto& pushed = *std::ranges::find(bodies, target, &vessel_state::id);
        const auto& drive = *std::ranges::find(bodies, moving, &vessel_state::id);
        require(pushed.linear_velocity.z < -.1f && drive.position.z > pushed.position.z + 1.9, "assembled vessels did not collide");
    }
    // Check the underlying dynamic-body CCD setting at a speed that crosses an entire collider in one step.
    {
        physics_world physics;
        physics.initialize();
        JPH::RefConst<JPH::Shape> shape = new JPH::BoxShape(JPH::Vec3(1, 0.5f, 2));
        physics.create_rigid_body(shape, 0, {0, 0, 0}, {1, 0, 0, 0});
        const auto fast = physics.create_rigid_body(shape, 1000.f, {-4, 0, 0}, {1, 0, 0, 0}, {400, 0, 0});
        physics.step(dt);
        require(physics.get_transform(fast).position.x < -1.9f, "fast vessel tunneled through a hull");
    }

    // Spawning at the spectator point must never silently move the new build elsewhere.
    {
        game_state collision;
        auto       a = collision.register_player(), b = collision.register_player();
        collision.submit_command(a, {1, spawn_vessel_command{{100000, 0, 0}}});
        collision.submit_command(b, {1, spawn_vessel_command{{100000, 0, 0}}});
        gameplay_tick(collision, dt);
        require(collision.vessels().vessels.size() == 1 && collision.vessels().vessels.front().position.x == 100000 &&
                    collision.take_command_results(b).front().status == command_status::occupied_space,
                "spawn clearance or spectator origin failed");
    }
    thread_pool workers{size_t{1}, 0, 15};
    {
        net::server_session host(7, {.spectator = true, .piloting = false, .rts = false});
        host.listen(0);
        auto       client  = net::client_session::connect(fmt::format("127.0.0.1:{}", host.port()));
        const auto advance = [&] { host.tick(dt); host.pump(workers); client->pump(workers); };
        until(advance, [&] { return client->ready(); });
        const auto rules = client->state().allowed_control_modes;
        require(rules.spectator && !rules.piloting && !rules.rts, "remote welcome lost the allowed player control modes");
        client->submit(spawn_vessel_command{});
        until(advance, [&] { return !client->state().vessels().vessels.empty(); });
        const auto id = client->state().vessels().vessels.front().id;
        client->submit(control_vessel_command{id, 1});
        until(advance, [&] { return std::ranges::any_of(client->take_results(), [](const auto& r) { return r.status == command_status::piloting_disabled; }); });
        require(glm::length(host.state().vessels().vessels.front().linear_velocity) == 0, "disabled pilot command accelerated vessel");
        auto invalid   = net::encode(net::welcome{1, 7, rules});
        invalid.back() = 8;
        rejects([&] { net::decode(invalid); }, "reserved player control mode flags accepted");
    }
    const auto exercise = [&](bool remote) {
        const auto slot    = test_output_path("playable_saves") / (remote ? "server" : "local");
        const auto profile = net::profile_for_server(slot / "profile", "test-server:1234");
        require(profile == net::profile_for_server(slot / "profile", "test-server:1234"), "player profile did not survive restart");
        std::unique_ptr<net::server_session> host;
        std::unique_ptr<net::client_session> client;
        if (remote) {
            host = std::make_unique<net::server_session>(7);
            host->listen(0);
            client = net::client_session::connect(fmt::format("127.0.0.1:{}", host->port()), profile);
        } else
            client = net::client_session::local(7);
        const auto pump = [&] { if(host)host->pump(workers); client->pump(workers); };
        const auto tick = [&] { if(host)host->tick(dt); else client->tick_local(dt); pump(); };
        until(pump, [&] { return client->ready(); });
        require(!client->state().has_physics(), "session client owns physics");
        client->submit(spawn_vessel_command{
            {0, 10, 0}
        });
        until(tick, [&] { return !client->state().vessels().vessels.empty(); });
        const auto vessel = client->state().vessels().vessels.front();
        require(vessel.owner == client->player(), "replicated spawn lost owner");
        const auto current = vessel.id;
        client->submit(weld_part_command{current, 1, engine(.85f)});
        until(tick, [&] { return client->state().vessels().vessels.front().layout_revision == 2; });
        if (remote) {
            auto observer = net::client_session::connect(fmt::format("127.0.0.1:{}", host->port()));
            until([&] {tick();observer->pump(workers); }, [&] { return observer->ready(); });
            auto baseline = observer->state().vessels().vessels.front();
            require(baseline.group && baseline.group->parts.size() == 2 && baseline.group->parts.back().position.x == .85f, "late join missed welded layout");
        }
        client->set_vessel_control({current, 0});
        client->set_vessel_control({current, 1});
        until(tick, [&] { return client->state().vessels().vessels[0].linear_velocity.z < -0.01f; });
        require(!client->state().has_physics(), "motion snapshot initialized local physics");
        const auto owner = client->player();
        std::optional<vessel_snapshot> checkpoint_pose;
        if (remote) {
            client.reset();
            for (int i = 0; i < 10; ++i) {
                host->pump(workers);
                host->tick(dt);
            }
            require(host->state().vessels().vessels.size() == 1, "disconnect discarded a persistent vessel");
            checkpoint_pose = host->state().vessels();
            host->save_world(slot);
            host.reset();
        } else {
            client->save_local(slot);
            client.reset();
        }
        auto        restored = net::server_session::load_world(slot);
        const auto  before   = restored->state().vessels();
        const auto& saved    = before.vessels.at(0);
        if (checkpoint_pose) {
            const auto& original = checkpoint_pose->vessels.front();
            require(before.tick == checkpoint_pose->tick && before.time == checkpoint_pose->time &&
                        glm::length(saved.position - original.position) < 1e-5 &&
                        std::abs(glm::dot(saved.rotation, original.rotation)) > .999999f &&
                        saved.linear_velocity == original.linear_velocity && saved.angular_velocity == original.angular_velocity,
                    "restoring the Jolt body changed its pose, velocities or simulation clock");
        }
        require(saved.id == current && saved.owner == owner && saved.group->parts.size() == 2 &&
                    saved.group->parts.back().welded_to == 1 && saved.group->parts.back().position.x == .85f &&
                    saved.linear_velocity.z < 0 && saved.angular_velocity.y > 0,
                "save lost vessel layout, ownership or motion");
        if (remote) {
            host = std::move(restored);
            host->listen(0);
            const auto endpoint = fmt::format("127.0.0.1:{}", host->port());
            auto       visitor  = net::client_session::connect(endpoint);
            until([&] { host->pump(workers); visitor->pump(workers); }, [&] { return visitor->ready(); });
            require(visitor->player() != owner, "first connection claimed a saved vessel");
            client = net::client_session::connect(endpoint, profile);
        } else {
            client = net::client_session::local(std::move(restored));
        }
        until(pump, [&] { return client->ready(); });
        const auto baseline = client->state().vessels();
        require(client->player() == owner && baseline.tick == before.tick &&
                    baseline.vessels.at(0).position == saved.position && baseline.vessels.at(0).rotation == saved.rotation,
                "first post-load snapshot or reclaimed pilot seat changed");
        client->set_vessel_control({current, 1});
        until(tick, [&] { return client->state().vessels().vessels.at(0).angular_velocity.y > saved.angular_velocity.y + .01f; });
        client->submit(despawn_vessel_command{current});
        until(tick, [&] { return client->state().vessels().vessels.empty(); });
        if (host) {
            client.reset();
            host->pump(workers);
        }
    };
    exercise(false);
    exercise(true);
    fmt::print("PASS: vessel assembly, centerline and off-center engine thrust, ownership, command timeout, collision and replication\n");
}
