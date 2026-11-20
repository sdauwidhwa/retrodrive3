#include "core/thread_pool.hpp"
#include "network/session.hpp"
#include "test_paths.hpp"
#include <fmt/format.h>

namespace {
void require(bool value, const char* description) {
    if (!value)
        throw std::runtime_error(description);
}
template <class F>
void rejects(F&& function, const char* description) {
    bool rejected = false;
    try {
        function();
    } catch (const std::exception&) {
        rejected = true;
    }
    require(rejected, description);
}
template <class F, class P>
void until(F&& pump, P&& predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};
    while (!predicate()) {
        pump();
        if (std::chrono::steady_clock::now() > deadline)
            throw std::runtime_error("network check timed out");
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
}
}
auto run_network_self_check() -> void {
    using namespace terrain_system;
    const chunk_id id{0, 0, 0, 0};
    auto           surface = std::make_shared<chunk_surface_data>();
    int            counter = 0;
    for (auto& plane : surface->signed_distance.data)
        for (auto& row : plane)
            for (auto& x : row)
                x = static_cast<int16_t>((counter++ % 60000) - 30000);
    for (auto& plane : surface->density.data)
        for (auto& row : plane)
            for (auto& x : row)
                x = static_cast<uint8_t>(counter++);
    authoritative_chunk snapshot{
        id,
        1,
        chunk{chunk_content::surface, surface, 42, 17}
    };
    const auto encoded = net::encode(snapshot);
    const auto decoded = std::get<authoritative_chunk>(net::decode(encoded));
    require(decoded.id == id && decoded.value.m_version == 42 && decoded.value.m_source_revision == 17, "snapshot address/version changed on wire");
    require(net::encode(decoded) == encoded, "snapshot lattice/density failed byte-exact roundtrip");
    require(encoded[0] == 6 && encoded[1] == 0 && encoded[26] == 1, "wire format is not explicit little endian");
    rejects([&] { net::decode(std::span{encoded}.first(encoded.size() - 1)); }, "truncated snapshot accepted");
    auto trailing = encoded;
    trailing.push_back(0);
    rejects([&] { net::decode(trailing); }, "trailing data accepted");
    rejects([] { net::decode(net::packet{255}); }, "unknown protocol kind accepted");
    require(!net::valid_chunk_id({16, 0, 0, 0}) && !net::valid_chunk_id({2, 0, 0, 1}), "invalid chunk address accepted");
    world                      replica(7, true);
    const authoritative_region region{
        1,
        10,
        {-1, -1, -1},
        {1,  1,  1 }
    };
    replica.apply_authoritative_region(region);
    require(!replica.can_generate_locally(id) && !replica.chunk_is_current(id), "replica permits local edited generation");
    rejects([&] { static_cast<void>(replica.get_or_create_chunk(id)); }, "replica calculated an edited chunk");
    rejects([&] { replica.terraform_sphere({0, 0, 0}, 1, terraform_operation::add_solid); }, "replica executed a brush");
    rejects([&] { static_cast<void>(replica.extract_sphere({0, 0, 0}, 1, 2)); }, "replica calculated extraction");
    require(replica.apply_authoritative_chunk(decoded) && replica.chunk_is_current(id), "replica did not accept server snapshot");
    replica.apply_authoritative_region({
        2,
        11,
        {-1, -1, -1},
        {1,  1,  1 }
    });
    require(!replica.chunk_is_current(id) && !replica.apply_authoritative_chunk(decoded), "stale snapshot hid newer edit");
    snapshot.revision        = 2;
    snapshot.value.m_version = 43;
    require(replica.apply_authoritative_chunk(snapshot), "updated snapshot rejected");
    require(replica.try_get_chunk(id)->m_version == 43, "replica replaced server version");
    game_state replica_state(7, true);
    rejects([&] { gameplay_tick(replica_state, 1.0f / 60); }, "replica simulated authority");

    thread_pool workers{size_t{2}, 0, 15};
    {
        // The debug compound may start a client before its server. Preserve the queued hello
        // through failed TCP attempts, then complete exactly one normal session handshake.
        uint16_t port{};
        {
            net::tcp_listener reservation(0);
            port = reservation.port();
        }
        auto       delayed = net::client_session::connect(fmt::format("127.0.0.1:{}", port));
        const auto start   = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds{1200}) {
            delayed->pump(workers);
            require(!delayed->ready(), "client connected before the server started");
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        net::server_session late_server(7);
        late_server.listen(port);
        until([&] {late_server.pump(workers);delayed->pump(workers); }, [&] { return delayed->ready(); });
        require(delayed->player() == 1, "retry duplicated the session handshake/player allocation");
        delayed->submit(terraform_command{
            {1, 1, 1},
            1,
            terraform_operation::add_solid
        });
        until([&] {late_server.pump(workers);delayed->pump(workers); }, [&] { return !delayed->take_receipts().empty(); });
        late_server.tick(1.0f / 60);
        until([&] {late_server.pump(workers);delayed->pump(workers); }, [&] { return delayed->state().terrain_world().edit_revision() == 1; });
        std::vector<command_result> results;
        until([&] { late_server.pump(workers); delayed->pump(workers); }, [&] { results=delayed->take_results(); return !results.empty(); });
        require(results.size() == 1, "retry lost/duplicated the first gameplay command");
    }
    {
        uint16_t port{};
        {
            net::tcp_listener reservation(0);
            port = reservation.port();
        }
        auto missing = net::tcp_channel::connect(fmt::format("127.0.0.1:{}", port), std::chrono::milliseconds{300});
        missing->queue(net::encode(net::ready{}));
        const auto queued    = missing->pending_bytes();
        const auto start     = std::chrono::steady_clock::now();
        bool       timed_out = false;
        until([&] {
            try{missing->pump();}
            catch(const std::runtime_error& error){
                require(std::string_view{error.what()}.find("timed out")!=std::string_view::npos,"connection refusal bypassed retry timeout");
                timed_out=true;
            }
            require(!missing->connected() && missing->pending_bytes()==queued,"failed attempt sent/lost queued output"); }, [&] { return timed_out; });
        require(missing->closed() && std::chrono::steady_clock::now() - start >= std::chrono::milliseconds{200}, "retry timeout was not bounded/closed cleanly");
    }
    {
        // Large snapshots span many recv calls; coalesced small frames must also survive EOF.
        net::tcp_listener                 listener(0);
        auto                              receiver = net::tcp_channel::connect(fmt::format("127.0.0.1:{}", listener.port()));
        std::unique_ptr<net::tcp_channel> sender;
        until([&] {receiver->pump();sender=listener.accept(); }, [&] { return bool(sender); });
        sender->queue(encoded);
        for (int i = 0; i < 300; ++i)
            sender->queue(net::encode(net::ready{}));
        until([&] { sender->pump(); }, [&] { return sender->pending_bytes() == 0; });
        sender.reset();
        std::vector<net::packet> received;
        until([&] {auto next=receiver->pump();for(auto& packet:next)received.push_back(std::move(packet)); }, [&] { return receiver->closed(); });
        require(received.size() == 301 && received[0] == encoded, "TCP fragmentation/coalescing/EOF lost snapshot bytes or frames");
    }
    auto local      = net::client_session::local(7);
    auto local_pump = [&] { local->pump(workers); };
    until(local_pump, [&] { return local->ready(); });
    require(local->state().is_replica() && local->player() != 0, "local game bypassed replica/handshake");
    local->submit(terraform_command{
        {1, 1, 1},
        2,
        terraform_operation::remove_solid
    });
    local_pump();
    local_pump();
    require(local->state().terrain_world().edit_revision() == 0, "command mutated terrain before fixed tick");
    local->tick_local(1.0f / 60);
    local_pump();
    require(local->state().terrain_world().edit_revision() == 1, "server edit metadata missing");
    require(!local->state().terrain_world().try_get_chunk(id), "edit notice replayed brush locally");
    const auto local_results = local->take_results();
    require(local_results.size() == 1 && local_results[0].status == command_status::applied, "local authoritative result missing");
    local->request_chunk(id);
    until(local_pump, [&] { return local->state().terrain_world().chunk_is_current(id); });
    require((local->state().terrain_world().try_get_chunk(id)->m_version >> 63) == 0, "edited data came from local generation");
    const auto interest = local->state().terrain_loading.register_interest();
    local->state().terrain_loading.set_poi(interest, 1, {1, 1, 1});
    update_terrain_loading(local->state(), workers);
    const chunk_id coarse{15, 0, 0, 0};
    until(local_pump, [&] { return local->state().terrain_world().chunk_is_current(coarse); });
    require((local->state().terrain_world().try_get_chunk(coarse)->m_version >> 63) == 0, "loading interest locally generated an edited ancestor");
    static_cast<void>(local->take_receipts());
    local->submit(terraform_command{}); // Rejection must not consume the expected server sequence.
    local->submit(terraform_command{
        {1, 1, 1},
        1,
        terraform_operation::add_solid
    });
    bool rejected_intent = false, accepted_intent = false;
    until([&] {
        local_pump();
        for(const auto& receipt:local->take_receipts()){
            rejected_intent|=receipt.value.status==command_status::invalid_payload;
            accepted_intent|=receipt.value.status==command_status::queued;
        } }, [&] { return accepted_intent; });
    require(rejected_intent && local->state().terrain_world().edit_revision() == 1, "rejected intent broke sequencing or executed early");
    local->tick_local(1.0f / 60);
    local_pump();
    until(local_pump, [&] { return local->state().terrain_world().chunk_is_current(coarse); });
    require(local->state().terrain_world().edit_revision() == 2, "automatic interest refresh lost a subsequent edit");
    local.reset();

    net::server_session server(7);
    server.listen(0);
    const auto endpoint = fmt::format("127.0.0.1:{}", server.port());
    auto       remote   = net::client_session::connect(endpoint);
    auto       pump     = [&] {server.pump(workers);remote->pump(workers); };
    until(pump, [&] { return remote->ready(); });
    const auto first_player = remote->player();
    remote->submit(extract_terrain_command{
        {1, 1, 1},
        2,
        2
    });
    until(pump, [&] { return !remote->take_receipts().empty(); });
    require(server.state().terrain_world().edit_revision() == 0, "TCP ingress bypassed fixed tick");
    server.tick(1.0f / 60);
    until(pump, [&] { return remote->state().terrain_world().edit_revision() == 1; });
    auto results = remote->take_results();
    if (results.empty())
        until(pump, [&] {results=remote->take_results();return !results.empty(); });
    require(results.size() == 1 && results[0].extraction && results[0].player == first_player, "TCP extraction result missing/wrong owner");
    remote->request_chunk(id);
    until(pump, [&] { return remote->state().terrain_world().chunk_is_current(id); });
    const auto authoritative = remote->state().terrain_world().try_get_chunk(id);
    remote->submit(terraform_command{
        {1, 1, 1},
        2,
        terraform_operation::add_solid
    });
    until(pump, [&] { return !remote->take_receipts().empty(); });
    server.tick(1.0f / 60);
    until(pump, [&] { return remote->state().terrain_world().edit_revision() == 2; });
    require(!remote->state().terrain_world().chunk_is_current(id) && remote->state().terrain_world().try_get_chunk(id)->m_version == authoritative->m_version, "notice failed to invalidate/retain prior data");
    remote->request_chunk(id);
    until(pump, [&] { return remote->state().terrain_world().chunk_is_current(id); });
    const auto updated = remote->state().terrain_world().try_get_chunk(id);
    require(updated->m_version != authoritative->m_version, "edited cached chunk did not receive a new server version");
    remote.reset();
    server.pump(workers);
    remote = net::client_session::connect(endpoint);
    until(pump, [&] { return remote->ready(); });
    require(remote->player() > first_player && remote->state().terrain_world().edit_revision() == 2, "reconnect lost edits/reused ID");
    require(!remote->state().terrain_world().can_generate_locally(id), "reconnect allowed local edited generation");
    remote->request_chunk(id);
    until(pump, [&] { return remote->state().terrain_world().chunk_is_current(id); });
    const authoritative_chunk before{id, 2, *updated}, after{id, 2, *remote->state().terrain_world().try_get_chunk(id)};
    require(net::encode(before) == net::encode(after), "reconnect terrain differs from authoritative result");
    remote.reset();
    server.pump(workers);

    // One peer at a time: the requested two-client integration test remains manual.
    auto mismatch = net::tcp_channel::connect(endpoint);
    mismatch->queue(net::encode(net::hello{"different-build", k_chunk_size_in_cells}));
    bool refused = false;
    until([&] {server.pump(workers);for(const auto& bytes:mismatch->pump())if(std::holds_alternative<net::rejected>(net::decode(bytes)))refused=true; }, [&] { return refused; });
    mismatch.reset();
    server.pump(workers);
    const auto directory = test_output_path("network_self_check_save");
    server.save_terrain(directory);
    auto restored = net::server_session::load_terrain(directory, 999);
    require(restored->state().terrain_world().seed() == 7 && restored->state().terrain_world().edit_revision() == 2, "server terrain checkpoint lost seed/edits");
    require(restored->state().terrain_world().edits_snapshot()[0].operation == terraform_operation::remove_solid, "checkpoint changed edit operation");
    std::filesystem::remove(directory / "terrain.bin");
    if (std::filesystem::exists(directory / "terrain.bin.bak"))
        std::filesystem::remove(directory / "terrain.bin.bak");
    std::filesystem::remove(directory);
    fmt::print("PASS: initial connection retry/timeout, bounded terrain codec, replica edit guards/stale revisions, local command path, single-client TCP edits/extraction, reconnect, build rejection, server terrain checkpoint\n");
}
